/* a7r4_de_fs.c — 双重曝光 SD 卡访问层（FSYS/PrFILE/pf2，盘符路径）。
 *
 * 实测（A7R4 FW1.20）：SD 卡不出现在 /mnt，只能通过 libInfraFsys.so 的
 * FSYS 接口访问；a7r3_shutter_sfx.c 已用同一套接口从 SD 读 wav 成功：
 *   Fsys_GetMountDrives()  → 已挂载盘符 bitmask
 *   fsys_GetDrvFromPath("X:\\", &drv) / fsys_GetDeviceMutexId(drv+0xe1c)
 *   fsys_SetContext(*(void**)(drv+0x250))
 *   PrFILE_fsfirst/fsnext(drv, "L:\\DCIM\\*", 0x80, find_info[2112])
 *   pf2_fopen/pf2_fread/pf2_fwrite/pf2_fclose/pf2_rename/pf2_remove
 * 其中 drv+0x0a 是 PrFILE 盘符（如 'E'），与 bitmask 盘符（如 'B'）不同，
 * 和快门音效模块一样两者都要试。
 */
#include "a7r4_de_fs.h"
#include "a7r3_sys.h"
#include "a7r4_de_sync.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* A7R4 FW1.20 libInfraFsys.so 函数偏移（与 a7r3_shutter_sfx.c 相同的已验证值） */
#define FSYS_GET_DRV_FROM_PATH   0x1712dUL
#define FSYS_GET_DEV_MUTEX_ID    0x1704dUL
#define FSYS_UNLOCK_DEVICE       0x268c9UL
#define FSYS_SET_CONTEXT         0x26a15UL
#define FSYS_GET_MOUNT_DRIVES    0x18771UL
#define FSYS_PRFILE_FSFIRST      0x21949UL
#define FSYS_PRFILE_FSNEXT       0x21b3dUL
#define FSYS_PF2_FOPEN           0x2ea95UL
#define FSYS_PF2_FREAD           0x2eb41UL
#define FSYS_PF2_FSEEK           0x2eb59UL
#define FSYS_PF2_FWRITE          0x2ec85UL
#define FSYS_PF2_FCLOSE          0x2e909UL
#define FSYS_PF2_FSYNC           0x2ec65UL
#define FSYS_PF2_RENAME          0x2f035UL
#define FSYS_PF2_REMOVE          0x2efe9UL

typedef int (*fsys_get_drv_fn)(const char *path, void **out_drv);
typedef int (*fsys_get_mutex_fn)(void *mutex_obj);
typedef void (*fsys_unlock_dev_fn)(int mutex_id);
typedef void (*fsys_set_ctx_fn)(void *ctx);
typedef unsigned (*fsys_get_mount_drives_fn)(void);
typedef int (*prfile_fsfirst_fn)(void *drv, const char *pattern, uint8_t attr, void *find_info);
typedef int (*prfile_fsnext_fn)(void *drv, void *find_info);
typedef void *(*pf2_fopen_fn)(const char *path, const char *mode);
typedef uint32_t (*pf2_fread_fn)(void *buf, uint32_t sz, uint32_t cnt, void *fp);
typedef int (*pf2_fseek_fn)(void *fp, long long off, int whence);
typedef uint32_t (*pf2_fwrite_fn)(const void *buf, uint32_t sz, uint32_t cnt, void *fp);
typedef int (*pf2_fclose_fn)(void *fp);
typedef int (*pf2_fsync_fn)(void *fp);
typedef int (*pf2_rename_fn)(const char *from, const char *to);
typedef int (*pf2_remove_fn)(const char *path);

/* 多线程合成时，解码/编码线程与主线程进度日志会并发访问 FSYS。
 * PrFILE2/FSYS 设备上下文不是可重入的，所有对外入口用同一把互斥锁串行化；
 * 内部 fs_acq/fs_rel 仍保留原设备引用计数逻辑。 */
static unsigned char g_fs_mu[A7R_DE_MUTEX_BYTES] __attribute__((aligned(8)));
static int g_fs_mu_state;   /* 0=未初始化 1=可用 -1=不可用 */
static void fs_mutex_init(void)
{
    if (g_fs_mu_state)
        return;
    if (pthread_mutex_init && pthread_mutex_lock && pthread_mutex_unlock &&
        pthread_mutex_init(g_fs_mu, NULL) == 0)
        g_fs_mu_state = 1;
    else
        g_fs_mu_state = -1;
}
static void fs_take_lock(void)
{
    fs_mutex_init();
    if (g_fs_mu_state == 1)
        (void)pthread_mutex_lock(g_fs_mu);
}
static void fs_drop_lock(void)
{
    if (g_fs_mu_state == 1)
        (void)pthread_mutex_unlock(g_fs_mu);
}

static unsigned long g_fsys_base;
static fsys_get_drv_fn        p_getdrv;
static fsys_get_mutex_fn      p_getmutex;
static fsys_unlock_dev_fn     p_unlock;
static fsys_set_ctx_fn        p_setctx;
static fsys_get_mount_drives_fn p_mount;
static prfile_fsfirst_fn      p_fsfirst;
static prfile_fsnext_fn       p_fsnext;
static pf2_fopen_fn           p_fopen;
static pf2_fread_fn           p_fread;
static pf2_fseek_fn           p_fseek;
static pf2_fwrite_fn          p_fwrite;
static pf2_fclose_fn          p_fclose;
static pf2_fsync_fn           p_fsync;
static pf2_rename_fn          p_rename;
static pf2_remove_fn          p_remove;

int  a7r4_de_fs_dirs;
int  a7r4_de_fs_jpg;
int  a7r4_de_fs_oth;
char a7r4_de_fs_sample[32];
int  a7r4_de_fs_raw;
int  a7r4_de_fs_rawnew;
char a7r4_de_fs_rawsample[32];

static char g_phys_drive;      /* bitmask 盘符，如 'B' */
static char g_pf_letter;       /* PrFILE 盘符，如 'E' */
static void *g_ctx;            /* drv+0x250 */
static int   g_mutex = -1;
static int   g_ref;            /* 设备锁引用计数 */

static uint8_t fi_dcim[2112] __attribute__((aligned(8)));
static uint8_t fi_file[2112] __attribute__((aligned(8)));

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void fs_log_kv(const char *tag, const char *name)
{
    char buf[120];
    int n = 0;
    if (tag) { while (*tag && n < 48) buf[n++] = *tag++; }
    if (name) { int k = 0; while (name[k] && n < 118) buf[n++] = name[k++]; }
    buf[n++] = '\n';
    buf[n] = 0;
    a7r3_log_str(buf);
}

static void fs_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!cap)
        return;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void fs_cat(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    while (dst[i] && i + 1 < cap) i++;
    while (*src && i + 1 < cap) dst[i++] = *src++;
    dst[i] = '\0';
}

static int fs_str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int a7r4_de_fs_init(void)
{
    unsigned long b;
    if (g_fsys_base)
        return 0;
    b = a7r3_mod_base("/libInfraFsys.so");
    if (!b) {
        a7r3_log_str("A7R4_DE_FS_NOBASE\n");
        return -1;
    }
    g_fsys_base = b;
    p_getdrv  = (fsys_get_drv_fn)(uintptr_t)(b + FSYS_GET_DRV_FROM_PATH);
    p_getmutex = (fsys_get_mutex_fn)(uintptr_t)(b + FSYS_GET_DEV_MUTEX_ID);
    p_unlock  = (fsys_unlock_dev_fn)(uintptr_t)(b + FSYS_UNLOCK_DEVICE);
    p_setctx  = (fsys_set_ctx_fn)(uintptr_t)(b + FSYS_SET_CONTEXT);
    p_mount   = (fsys_get_mount_drives_fn)(uintptr_t)(b + FSYS_GET_MOUNT_DRIVES);
    p_fsfirst = (prfile_fsfirst_fn)(uintptr_t)(b + FSYS_PRFILE_FSFIRST);
    p_fsnext  = (prfile_fsnext_fn)(uintptr_t)(b + FSYS_PRFILE_FSNEXT);
    p_fopen   = (pf2_fopen_fn)(uintptr_t)(b + FSYS_PF2_FOPEN);
    p_fread   = (pf2_fread_fn)(uintptr_t)(b + FSYS_PF2_FREAD);
    p_fseek   = (pf2_fseek_fn)(uintptr_t)(b + FSYS_PF2_FSEEK);
    p_fwrite  = (pf2_fwrite_fn)(uintptr_t)(b + FSYS_PF2_FWRITE);
    p_fclose  = (pf2_fclose_fn)(uintptr_t)(b + FSYS_PF2_FCLOSE);
    p_fsync   = (pf2_fsync_fn)(uintptr_t)(b + FSYS_PF2_FSYNC);
    p_rename  = (pf2_rename_fn)(uintptr_t)(b + FSYS_PF2_RENAME);
    p_remove  = (pf2_remove_fn)(uintptr_t)(b + FSYS_PF2_REMOVE);
    a7r3_log_hex("A7R4_DE_FS_BASE=", b);
    return 0;
}

void a7r4_de_fs_get_letters(char *phys, char *pf)
{
    if (phys) *phys = g_phys_drive ? g_phys_drive : '?';
    if (pf) *pf = g_pf_letter ? g_pf_letter : '?';
}

/* ---------------- 目录枚举 ---------------- */

#define DE_MAX_BASE_DIRS 16
typedef struct {
    char dir[48];
    int mx;
    int mx_raw;
} de_base_dir_t;
static de_base_dir_t g_base_dirs[DE_MAX_BASE_DIRS];
static int g_base_cnt;

static int de_parse_dsc_ext(const char *n, char e0, char e1, char e2)
{
    int num = 0, digits = 0;
    if (!n)
        return -1;
    if ((n[0] != 'D' && n[0] != 'd') || (n[1] != 'S' && n[1] != 's') ||
        (n[2] != 'C' && n[2] != 'c'))
        return -1;
    n += 3;
    while (*n >= '0' && *n <= '9' && digits < 8) {
        num = num * 10 + (*n - '0');
        digits++;
        n++;
    }
    if (digits < 4)
        return -1;
    if (*n != '.')
        return -1;
    n++;
    if ((n[0] != e0 && n[0] != e0 + 32) ||
        (n[1] != e1 && n[1] != e1 + 32) ||
        (n[2] != e2 && n[2] != e2 + 32) || n[3] != '\0')
        return -1;
    return num;
}

static int de_parse_dsc(const char *n)
{
    return de_parse_dsc_ext(n, 'J', 'P', 'G');
}

static int de_parse_arw(const char *n)
{
    return de_parse_dsc_ext(n, 'A', 'R', 'W');
}

static int de_is_dsc_any(const char *n)
{
    if (!n)
        return 0;
    return (n[0] == 'D' || n[0] == 'd') && (n[1] == 'S' || n[1] == 's') &&
           (n[2] == 'C' || n[2] == 'c');
}

static de_base_dir_t *base_find(const char *dir)
{
    int i;
    for (i = 0; i < g_base_cnt; i++) {
        if (fs_str_eq(g_base_dirs[i].dir, dir))
            return &g_base_dirs[i];
    }
    return NULL;
}

static int base_lookup(const char *dir)
{
    de_base_dir_t *b = base_find(dir);
    return b ? b->mx : -1;
}

static int base_lookup_raw(const char *dir)
{
    de_base_dir_t *b = base_find(dir);
    return b ? b->mx_raw : -1;
}

static void base_store(const char *dir, int mx_jpg, int mx_raw)
{
    de_base_dir_t *b = base_find(dir);
    if (b) {
        if (mx_jpg > b->mx)
            b->mx = mx_jpg;
        if (mx_raw > b->mx_raw)
            b->mx_raw = mx_raw;
        return;
    }
    if (g_base_cnt >= DE_MAX_BASE_DIRS)
        return;
    fs_copy(g_base_dirs[g_base_cnt].dir, sizeof(g_base_dirs[0].dir), dir);
    g_base_dirs[g_base_cnt].mx = mx_jpg;
    g_base_dirs[g_base_cnt].mx_raw = mx_raw;
    g_base_cnt++;
}

static void insert_cand(a7r4_de_ent_t *arr, int *cnt, int cap,
                        int num, const char *path, unsigned int size)
{
    int i, pos;
    if (num <= 0)
        return;
    if (*cnt >= cap && num <= arr[0].num)
        return;
    if (*cnt >= cap) {
        for (i = 1; i < cap; i++)
            arr[i - 1] = arr[i];
        (*cnt)--;
    }
    pos = *cnt;
    while (pos > 0 && arr[pos - 1].num > num) {
        arr[pos] = arr[pos - 1];
        pos--;
    }
    arr[pos].num = num;
    arr[pos].size = size;
    fs_copy(arr[pos].path, A7R4_DE_FS_PATH_MAX, path);
    (*cnt)++;
}

static void reset_drv_stat(void *drv)
{
    if (a7r3_pm_writable((uint8_t *)drv + 0x254, 1u))
        ((uint8_t *)drv)[0x254] = 0u;
}

static void scan_one_dir(void *drv, const char *dirp, int build_base,
                         a7r4_de_ent_t *out, int cap, int *out_cnt, int *out_max)
{
    char pat[80];
    int rc;
    int dir_mx = 0;
    int dir_raw_mx = 0;
    int guard = 0;
    size_t dl = 0;
    const char *bn = dirp;

    while (dirp[dl])
        dl++;
    if (dl + 12 >= sizeof(pat))
        return;
    /* 基线按目录名（如 100MSDCF）索引，忽略盘符：USB 重插后 PrFILE 盘符
     * 会从 E: 变成 F:，按完整路径索引会导致基线对不上 */
    {
        size_t bi = 0;
        while (dirp[bi]) {
            if (dirp[bi] == '\\')
                bn = dirp + bi + 1;
            bi++;
        }
    }

    /* ---- 第一遍：DSC*.JPG（候选照片） ---- */
    fs_copy(pat, sizeof(pat), dirp);
    fs_cat(pat, sizeof(pat), "\\DSC*.JPG");
    reset_drv_stat(drv);
    memset(fi_file, 0, sizeof(fi_file));
    rc = p_fsfirst(drv, pat, 0x80u, fi_file);
    if (rc != 0) {
        /* 通配可能大小写敏感/不支持，退回列全部再自己过滤 */
        fs_copy(pat, sizeof(pat), dirp);
        fs_cat(pat, sizeof(pat), "\\*");
        reset_drv_stat(drv);
        memset(fi_file, 0, sizeof(fi_file));
        rc = p_fsfirst(drv, pat, 0x80u, fi_file);
    }
    while (rc == 0 && guard < 4096) {
        const char *fn = *(const char *const *)fi_file;
        uint8_t attr = fi_file[0x26];
        uint32_t fsz = rd_le32(fi_file + 0x08);
        guard++;
        if (fn && a7r3_pm_readable(fn, 1u) && fn[0] != '.' && fn[0] &&
            !(attr & 0x10u)) {
            int num = de_parse_dsc(fn);
            if (num > 0) {
                a7r4_de_fs_jpg++;
                if (num > dir_mx)
                    dir_mx = num;
                if (!build_base && out && out_cnt) {
                    int b = base_lookup(bn);
                    if (b < 0 || num > b) {
                        char full[A7R4_DE_FS_PATH_MAX];
                        fs_copy(full, sizeof(full), dirp);
                        fs_cat(full, sizeof(full), "\\");
                        fs_cat(full, sizeof(full), fn);
                        insert_cand(out, out_cnt, cap, num, full, (unsigned int)fsz);
                    }
                }
            } else if (de_is_dsc_any(fn)) {
                if (!a7r4_de_fs_sample[0]) {
                    size_t k = 0;
                    while (fn[k] && k + 1 < sizeof(a7r4_de_fs_sample)) {
                        a7r4_de_fs_sample[k] = fn[k];
                        k++;
                    }
                    a7r4_de_fs_sample[k] = '\0';
                }
                a7r4_de_fs_oth++;
            }
        }
        rc = p_fsnext(drv, fi_file);
    }

    /* ---- 第二遍：DSC*.ARW（检测是否在拍 RAW，只有 RAW 时无法合成 JPEG） ---- */
    fs_copy(pat, sizeof(pat), dirp);
    fs_cat(pat, sizeof(pat), "\\DSC*.ARW");
    reset_drv_stat(drv);
    memset(fi_file, 0, sizeof(fi_file));
    rc = p_fsfirst(drv, pat, 0x80u, fi_file);
    if (rc != 0) {
        fs_copy(pat, sizeof(pat), dirp);
        fs_cat(pat, sizeof(pat), "\\DSC*.arw");
        reset_drv_stat(drv);
        memset(fi_file, 0, sizeof(fi_file));
        rc = p_fsfirst(drv, pat, 0x80u, fi_file);
    }
    guard = 0;
    while (rc == 0 && guard < 4096) {
        const char *fn = *(const char *const *)fi_file;
        uint8_t attr = fi_file[0x26];
        guard++;
        if (fn && a7r3_pm_readable(fn, 1u) && fn[0] != '.' && fn[0] &&
            !(attr & 0x10u)) {
            int num = de_parse_arw(fn);
            if (num > 0) {
                a7r4_de_fs_raw++;
                if (num > dir_raw_mx)
                    dir_raw_mx = num;
                if (!build_base) {
                    int br = base_lookup_raw(bn);
                    if (br < 0 || num > br) {
                        a7r4_de_fs_rawnew++;
                        if (!a7r4_de_fs_rawsample[0]) {
                            size_t k = 0;
                            while (fn[k] && k + 1 < sizeof(a7r4_de_fs_rawsample)) {
                                a7r4_de_fs_rawsample[k] = fn[k];
                                k++;
                            }
                            a7r4_de_fs_rawsample[k] = '\0';
                        }
                    }
                }
            }
        }
        rc = p_fsnext(drv, fi_file);
    }

    a7r4_de_fs_dirs++;
    if (build_base) {
        base_store(bn, dir_mx, dir_raw_mx);
        if (out_max && dir_mx > *out_max)
            *out_max = dir_mx;
        fs_log_kv("A7R4_DE_DIRNM=", dirp);
        a7r3_log_hex("A7R4_DE_DIRMX=",
                     ((unsigned long)dir_mx << 16) | ((unsigned long)dir_raw_mx & 0xffffu));
    }
}

static int fs_scan_impl(int build_base, a7r4_de_ent_t *out, int cap,
                        int *out_cnt, int *out_max)
{
    unsigned drives;
    int i;
    int found = 0;

    if (out_cnt) *out_cnt = 0;
    if (out_max) *out_max = 0;
    if (build_base)
        g_base_cnt = 0;
    a7r4_de_fs_dirs = 0;
    a7r4_de_fs_jpg = 0;
    a7r4_de_fs_oth = 0;
    a7r4_de_fs_sample[0] = '\0';
    a7r4_de_fs_raw = 0;
    a7r4_de_fs_rawnew = 0;
    a7r4_de_fs_rawsample[0] = '\0';
    if (!g_fsys_base && a7r4_de_fs_init() != 0)
        return -1;
    if (!p_mount || !p_getdrv || !p_fsfirst || !p_fsnext)
        return -1;

    drives = p_mount();
    if (build_base) {
        a7r3_log_hex("A7R4_DE_DRVS=", (unsigned long)drives);
    }
    if (drives == 0u)
        return -1;

    for (i = 0; i < 26 && !found; i++) {
        char drv_ch;
        void *drv = NULL;
        int mutex = 0;
        uint8_t fstype = 0;
        char trials[3];
        int nt = 0, ti;

        if (!(drives & (1u << (unsigned)i)))
            continue;
        drv_ch = (char)('A' + i);
        {
            char root[4];
            int rc;
            root[0] = drv_ch; root[1] = ':'; root[2] = '\\'; root[3] = '\0';
            rc = p_getdrv(root, &drv);
            if (rc != 0 || !drv)
                continue;
        }
        mutex = p_getmutex((uint8_t *)drv + 0xe1c);
        /* 与文件读取保持一致：切到该盘的 FSYS context 再枚举
         * （之前一次 setctx 之后不切回会导致后续 fsfirst 全部失败） */
        if (p_setctx && a7r3_pm_readable((uint8_t *)drv + 0x250, 4u)) {
            void *cctx = *(void **)((uint8_t *)drv + 0x250);
            if (cctx)
                p_setctx(cctx);
        }
        fstype = *((const uint8_t *)drv + 0xde8);
        {
            const char *dev = (const char *)drv + 0xe1c;
            if (a7r3_pm_readable(dev, 11u) && a7r3_bytes_eq(dev, "/dev/nflash", 11u)) {
                p_unlock(mutex);
                continue;
            }
            if (build_base && a7r3_pm_readable(dev, 2u))
                fs_log_kv("A7R4_DE_DEV=", dev);
        }
        if (build_base) {
            a7r3_log_hex("A7R4_DE_SC_DRV=",
                         ((unsigned long)(uint8_t)drv_ch << 16) | (unsigned long)fstype);
        }
        if (fstype == 0x10u) {
            a7r3_log_str("A7R4_DE_NTFS_SKIP\n");
            p_unlock(mutex);
            continue;
        }

        /* PrFILE 盘符优先取 drv+0x0a，再试下一个，最后试物理盘符 */
        {
            char pfm = ((const char *)drv)[0x0a];
            if (pfm < 'A' || pfm > 'Z')
                pfm = drv_ch;
            trials[nt++] = pfm;
            if (pfm >= 'A' && pfm < 'Z' && (char)(pfm + 1) != drv_ch)
                trials[nt++] = (char)(pfm + 1);
            if (drv_ch != pfm) {
                int dup = 0;
                for (ti = 0; ti < nt; ti++)
                    if (trials[ti] == drv_ch) dup = 1;
                if (!dup && nt < 3)
                    trials[nt++] = drv_ch;
            }
        }

        for (ti = 0; ti < nt && !found; ti++) {
            char L = trials[ti];
            char pat[24];
            int rc, nent = 0;
            char sub[16][24];
            int nsub = 0;

            pat[0] = L; pat[1] = ':'; pat[2] = '\\';
            pat[3] = 'D'; pat[4] = 'C'; pat[5] = 'I'; pat[6] = 'M';
            pat[7] = '\\'; pat[8] = '*'; pat[9] = '\0';
            reset_drv_stat(drv);
            memset(fi_dcim, 0, sizeof(fi_dcim));
            rc = p_fsfirst(drv, pat, 0x80u, fi_dcim);
            if (build_base) {
                fs_log_kv("A7R4_DE_PAT=", pat);
                a7r3_log_hex("A7R4_DE_PRC=", (unsigned long)rc & 0xffffu);
            }
            if (rc != 0)
                continue;
            found = 1;
            g_phys_drive = drv_ch;
            g_pf_letter = L;
            if (a7r3_pm_readable((uint8_t *)drv + 0x250, 4u))
                g_ctx = *(void **)((uint8_t *)drv + 0x250);

            /* 先把 DCIM 下的子目录名全部收集完，再逐个扫描（避免嵌套迭代互相覆盖） */
            while (rc == 0 && nent < 64) {
                const char *fn = *(const char *const *)fi_dcim;
                uint8_t attr = fi_dcim[0x26];
                nent++;
                if (fn && a7r3_pm_readable(fn, 1u) && fn[0] && fn[0] != '.' &&
                    (attr & 0x10u) && nsub < 16) {
                    int k = 0;
                    while (fn[k] && k < 23) {
                        sub[nsub][k] = fn[k];
                        k++;
                    }
                    sub[nsub][k] = '\0';
                    nsub++;
                }
                rc = p_fsnext(drv, fi_dcim);
            }
            {
                int si;
                int newest = -1, best = -1;
                /* 找编号最大的 DCIM 子目录（相机新照片只会写这里） */
                for (si = 0; si < nsub; si++) {
                    int v = 0, k = 0;
                    while (sub[si][k] >= '0' && sub[si][k] <= '9' && k < 8) {
                        v = v * 10 + (sub[si][k] - '0');
                        k++;
                    }
                    if (newest < 0 || v > best) { newest = si; best = v; }
                }
                for (si = 0; si < nsub; si++) {
                    char dirp[48];
                    int need;
                    dirp[0] = L; dirp[1] = ':'; dirp[2] = '\\';
                    dirp[3] = 'D'; dirp[4] = 'C'; dirp[5] = 'I'; dirp[6] = 'M';
                    dirp[7] = '\\'; dirp[8] = '\0';
                    fs_cat(dirp, sizeof(dirp), sub[si]);
                    /* 建基线时扫全部目录；轮询时只扫最新目录 + 还没建过基线的新目录，
                     * 避免每轮把上千个旧文件全枚举一遍、长时间抓着 SD 设备锁 */
                    need = build_base || (si == newest) || (base_find(dirp) == NULL);
                    if (need)
                        scan_one_dir(drv, dirp, build_base, out, cap, out_cnt, out_max);
                }
            }
            if (build_base) {
                a7r3_log_hex("A7R4_DE_DIRS=",
                             ((unsigned long)g_base_cnt << 16) |
                             (unsigned long)(out_max ? *out_max : 0));
                a7r3_log_hex("A7R4_DE_JPGCNT=", (unsigned long)a7r4_de_fs_jpg);
                a7r3_log_hex("A7R4_DE_RAWCNT=", (unsigned long)a7r4_de_fs_raw);
                a7r3_log_str("A7R4_DE_ROOT=");
                a7r3_log_str(pat);
                a7r3_log_str("\n");
            }
        }
        p_unlock(mutex);
    }
    if (!found) {
        g_phys_drive = 0;
        g_pf_letter = 0;
        return -1;
    }
    return 0;
}

/* ---------------- 设备锁 / 文件句柄（流式，低内存） ----------------
 * 相机总内存仅 ~125MB（可用只有几 MB + page cache）。之前把整份 61MP JPEG
 * （20~35MB）读进内存块缓冲，合成时同时缓冲两张输入 + 一张输出直接把内存
 * 吃光，系统当场卡死。现改为流式：PrFILE2 句柄保持打开，只在真正
 * fread/fwrite 的瞬间拿 SD 设备锁，操作完立刻释放；读无额外缓冲（调用方
 * 自带 16KB 缓冲），写带 64KB 内存缓冲。整个合成峰值内存降到 ~2MB。
 */
#define DE_FS_MAX_FD 8
#define DE_FS_WR_BUF (1024 * 1024)

typedef struct {
    int used;
    int wr;
    void *fp;
    long total;
    unsigned char *wbuf;
    long wn;
    char path[A7R4_DE_FS_PATH_MAX];
} de_fs_fd_t;
static de_fs_fd_t g_fds[DE_FS_MAX_FD];
unsigned long a7r4_de_fs_rd_calls, a7r4_de_fs_rd_bytes;
unsigned long a7r4_de_fs_wr_calls, a7r4_de_fs_wr_bytes;
unsigned long a7r4_de_fs_locks;

/* 相机 USB 重插后 PrFILE 盘符会变（E:→F:）；路径里的盘符统一改成当前有效盘符 */
static const char *fix_drive_letter(const char *path, char *buf, size_t cap)
{
    char L = g_pf_letter ? g_pf_letter : g_phys_drive;
    size_t i = 0;
    if (!path || !buf || cap < 4)
        return path;
    while (path[i] && i + 1 < cap) {
        buf[i] = path[i];
        i++;
    }
    buf[i] = '\0';
    if (i > 1 && buf[1] == ':' && L >= 'A' && L <= 'Z')
        buf[0] = L;
    return buf;
}

static void fd_reset_buf(de_fs_fd_t *f)
{
    if (f->wbuf) {
        free(f->wbuf);
        f->wbuf = NULL;
    }
    f->fp = NULL;
    f->wn = 0;
    f->total = 0;
    f->wr = 0;
    f->path[0] = 0;
    f->used = 0;
}

static int fs_acq(void)
{
    char root[4];
    void *drv = NULL;
    int mutex;
    void *ctx;

    if (!g_fsys_base && a7r4_de_fs_init() != 0)
        return -1;
    if (g_ref > 0) {
        g_ref++;
        return 0;
    }
    if (!g_phys_drive || !p_getdrv || !p_setctx)
        return -1;
    root[0] = g_phys_drive; root[1] = ':'; root[2] = '\\'; root[3] = '\0';
    if (p_getdrv(root, &drv) != 0 || !drv)
        return -1;
    mutex = p_getmutex((uint8_t *)drv + 0xe1c);
    ctx = a7r3_pm_readable((uint8_t *)drv + 0x250, 4u)
              ? *(void **)((uint8_t *)drv + 0x250) : NULL;
    if (!ctx) {
        p_unlock(mutex);
        return -1;
    }
    p_setctx(ctx);
    g_ctx = ctx;
    g_mutex = mutex;
    g_ref = 1;
    a7r4_de_fs_locks++;
    return 0;
}

static void fs_rel(void)
{
    if (g_ref <= 0)
        return;
    g_ref--;
    if (g_ref == 0 && g_mutex >= 0) {
        p_unlock(g_mutex);
        g_mutex = -1;
    }
}

static int fd_alloc(void)
{
    int i;
    for (i = 0; i < DE_FS_MAX_FD; i++) {
        if (!g_fds[i].used) {
            memset(&g_fds[i], 0, sizeof(g_fds[i]));
            g_fds[i].used = 1;
            return i;
        }
    }
    return -1;
}

static int fs_open_rd_impl(const char *path)
{
    int slot;
    void *fp;
    char fxp[A7R4_DE_FS_PATH_MAX];

    if (!path || !*path || !p_fopen)
        return -1;
    path = fix_drive_letter(path, fxp, sizeof(fxp));
    slot = fd_alloc();
    if (slot < 0)
        return -1;
    if (fs_acq() != 0) {
        fd_reset_buf(&g_fds[slot]);
        return -1;
    }
    fp = p_fopen(path, "r");
    fs_rel();
    if (!fp) {
        a7r3_log_hex("A7R4_DE_OPENRD_FAIL=", (unsigned long)(uint8_t)path[0]);
        fd_reset_buf(&g_fds[slot]);
        return -1;
    }
    g_fds[slot].fp = fp;
    g_fds[slot].wr = 0;
    g_fds[slot].total = 0;
    return slot;
}

static int fs_open_wr_impl(const char *path)
{
    static const char *const modes[] = { "w", "wb", "w+", "wb+" };
    static int wmode_logged;
    int slot;
    void *fp = NULL;
    unsigned mi;
    char fxp[A7R4_DE_FS_PATH_MAX];

    if (!path || !*path || !p_fopen)
        return -1;
    path = fix_drive_letter(path, fxp, sizeof(fxp));
    slot = fd_alloc();
    if (slot < 0)
        return -1;
    g_fds[slot].wr = 1;
    g_fds[slot].wbuf = (unsigned char *)malloc(DE_FS_WR_BUF);
    if (!g_fds[slot].wbuf) {
        fd_reset_buf(&g_fds[slot]);
        return -1;
    }
    if (fs_acq() != 0) {
        fd_reset_buf(&g_fds[slot]);
        return -1;
    }
    for (mi = 0; mi < sizeof(modes) / sizeof(modes[0]); mi++) {
        fp = p_fopen(path, modes[mi]);
        if (fp)
            break;
    }
    fs_rel();
    if (!fp) {
        a7r3_log_hex("A7R4_DE_OPENWR_FAIL=", (unsigned long)(uint8_t)path[0]);
        fd_reset_buf(&g_fds[slot]);
        return -1;
    }
    if (!wmode_logged) {
        wmode_logged = 1;
        fs_log_kv("A7R4_DE_WMODE=", modes[mi]);
    }
    g_fds[slot].fp = fp;
    return slot;
}

static long fs_read_impl(int fd, void *buf, long n)
{
    de_fs_fd_t *f;
    uint32_t got;
    if (fd < 0 || fd >= DE_FS_MAX_FD || !g_fds[fd].used || g_fds[fd].wr)
        return -1;
    if (n <= 0)
        return 0;
    f = &g_fds[fd];
    if (!f->fp)
        return 0;
    if (fs_acq() != 0)
        return -1;
    got = p_fread(buf, 1u, (uint32_t)n, f->fp);
    fs_rel();
    if (got > 0) {
        f->total += (long)got;
        a7r4_de_fs_rd_calls++;
        a7r4_de_fs_rd_bytes += (unsigned long)got;
    }
    return (long)got;
}

static int wr_flush(de_fs_fd_t *f)
{
    long off = 0;
    if (f->wn <= 0)
        return 0;
    if (!f->fp)
        return -1;
    if (fs_acq() != 0)
        return -1;
    while (off < f->wn) {
        uint32_t put = p_fwrite(f->wbuf + off, 1u, (uint32_t)(f->wn - off), f->fp);
        if (put == 0) {
            a7r3_log_hex("A7R4_DE_WRITE_SHORT=", (unsigned long)f->total);
            fs_rel();
            return -1;
        }
        off += (long)put;
    }
    fs_rel();
    a7r4_de_fs_wr_calls++;
    a7r4_de_fs_wr_bytes += (unsigned long)f->wn;
    f->total += f->wn;
    f->wn = 0;
    return 0;
}

static long fs_write_impl(int fd, const void *buf, long n)
{
    de_fs_fd_t *f;
    const unsigned char *p = (const unsigned char *)buf;
    long left = n;
    if (fd < 0 || fd >= DE_FS_MAX_FD || !g_fds[fd].used || !g_fds[fd].wr)
        return -1;
    if (n <= 0)
        return 0;
    f = &g_fds[fd];
    while (left > 0) {
        long room = DE_FS_WR_BUF - f->wn;
        long take = (left < room) ? left : room;
        memcpy(f->wbuf + f->wn, p, (size_t)take);
        f->wn += take;
        p += take;
        left -= take;
        if (f->wn >= DE_FS_WR_BUF) {
            if (wr_flush(f) != 0) {
                a7r3_log_hex("A7R4_DE_WR_FAIL=", (unsigned long)f->total);
                return -1;
            }
        }
    }
    return n;
}

static int fs_close_impl(int fd)
{
    de_fs_fd_t *f;
    int rc = 0;
    if (fd < 0 || fd >= DE_FS_MAX_FD || !g_fds[fd].used)
        return -1;
    f = &g_fds[fd];
    if (f->wr) {
        if (wr_flush(f) != 0)
            rc = -1;
    }
    if (f->fp) {
        if (fs_acq() == 0) {
            if (f->wr && rc == 0 && p_fsync)
                (void)p_fsync(f->fp);
            if (p_fclose(f->fp) != 0)
                rc = -1;
            fs_rel();
        } else {
            rc = -1;
        }
        if (f->wr)
            a7r3_log_hex("A7R4_DE_WR_SIZE=", (unsigned long)f->total);
    }
    fd_reset_buf(f);
    return rc;
}

static int fs_rename_impl(const char *from, const char *to)
{
    int rc;
    char fx1[A7R4_DE_FS_PATH_MAX];
    char fx2[A7R4_DE_FS_PATH_MAX];
    if (!from || !to || !p_rename)
        return -1;
    from = fix_drive_letter(from, fx1, sizeof(fx1));
    to = fix_drive_letter(to, fx2, sizeof(fx2));
    if (fs_acq() != 0)
        return -1;
    rc = p_rename(from, to);
    a7r3_log_hex("A7R4_DE_RN_RAW=", (unsigned long)rc);
    fs_rel();
    return (rc == 0) ? 0 : -1;
}

static int fs_remove_impl(const char *path)
{
    int rc;
    char fx[A7R4_DE_FS_PATH_MAX];
    if (!path || !p_remove)
        return -1;
    path = fix_drive_letter(path, fx, sizeof(fx));
    if (fs_acq() != 0)
        return -1;
    rc = p_remove(path);
    a7r3_log_hex("A7R4_DE_RM_RAW=", (unsigned long)rc);
    fs_rel();
    return (rc == 0) ? 0 : -1;
}

/* ---------------- 持久化事件日志（排查卡死用） ----------------
 * /tmp_bt 是内存文件系统，相机卡死重启后日志就没了。这里把关键事件
 * 同时镜像到相机内部 /mnt/A7DE.TXT（重启后还在，可用 USB service shell
 * cat 出来）和 SD 卡根目录 <L>:\A7DE.TXT（拔卡可在电脑上直接看）。
 * 只在关键事件调用，不会频繁占设备锁。
 */
static char g_jrn_buf[8192];
static int  g_jrn_len;
static int  g_jrn_mnt_ok = -1;   /* -1 未知 0 不可写 1 可写 */

static void jrn_append(const char *s)
{
    while (*s && g_jrn_len < (int)sizeof(g_jrn_buf) - 1)
        g_jrn_buf[g_jrn_len++] = *s++;
    g_jrn_buf[g_jrn_len] = '\0';
}

static void jrn_flush_mnt(void)
{
    int fd;
    if (g_jrn_mnt_ok == 0)
        return;
    fd = a7r3_open("/mnt/A7DE.TXT", A7R3_O_WRONLY | A7R3_O_CREAT | A7R3_O_TRUNC, 0666);
    if (fd < 0) {
        if (g_jrn_mnt_ok < 0) {
            g_jrn_mnt_ok = 0;
            a7r3_log_str("A7R4_DE_JRN_MNT=0\n");
        }
        return;
    }
    if (g_jrn_mnt_ok < 0) {
        g_jrn_mnt_ok = 1;
        a7r3_log_str("A7R4_DE_JRN_MNT=1\n");
    }
    (void)a7r3_write(fd, g_jrn_buf, (size_t)g_jrn_len);
    a7r3_close(fd);
}

static void jrn_flush_sd(void)
{
    char path[24];
    char L = g_pf_letter ? g_pf_letter : g_phys_drive;
    void *fp = NULL;
    static const char *const modes[] = { "w", "wb", "w+" };
    unsigned mi;
    if (!L || !p_fopen || g_jrn_len <= 0)
        return;
    if (fs_acq() != 0)
        return;
    path[0] = L; path[1] = ':'; path[2] = '\\';
    fs_copy(path + 3, sizeof(path) - 3, "A7DE.TXT");
    for (mi = 0; mi < sizeof(modes) / sizeof(modes[0]); mi++) {
        fp = p_fopen(path, modes[mi]);
        if (fp)
            break;
    }
    if (fp) {
        (void)p_fwrite(g_jrn_buf, 1u, (uint32_t)g_jrn_len, fp);
        if (p_fsync)
            (void)p_fsync(fp);
        (void)p_fclose(fp);
    }
    fs_rel();
}

static void fs_jrn_begin_impl(void)
{
    g_jrn_len = 0;
    g_jrn_buf[0] = '\0';
    jrn_append("A7R4_DE_JRN_BEGIN\n");
    jrn_flush_mnt();
    jrn_flush_sd();
}

static void fs_jrn_impl(const char *s)
{
    if (!s || !*s)
        return;
    a7r3_log_str(s);
    jrn_append(s);
    if (g_jrn_len > (int)sizeof(g_jrn_buf) - 200) {
        /* 缓冲快满：先落盘但保留已有内容（下一阶段会重开日志） */
    }
    jrn_flush_mnt();
    jrn_flush_sd();
}

/* ---------------- 加锁的对外入口（多线程安全） ---------------- */

int a7r4_de_fs_scan(int build_base, a7r4_de_ent_t *out, int cap,
                    int *out_cnt, int *out_max)
{
    int rc;
    fs_take_lock();
    rc = fs_scan_impl(build_base, out, cap, out_cnt, out_max);
    fs_drop_lock();
    return rc;
}

int a7r4_de_fs_open_rd(const char *path)
{
    int rc;
    fs_take_lock();
    rc = fs_open_rd_impl(path);
    fs_drop_lock();
    return rc;
}

int a7r4_de_fs_open_wr(const char *path)
{
    int rc;
    fs_take_lock();
    rc = fs_open_wr_impl(path);
    fs_drop_lock();
    return rc;
}

long a7r4_de_fs_read(int fd, void *buf, long n)
{
    long rc;
    fs_take_lock();
    rc = fs_read_impl(fd, buf, n);
    fs_drop_lock();
    return rc;
}

long a7r4_de_fs_seek(int fd, long off)
{
    de_fs_fd_t *f;
    int rc = -1;
    if (fd < 0 || fd >= DE_FS_MAX_FD || !g_fds[fd].used || g_fds[fd].wr)
        return -1;
    f = &g_fds[fd];
    if (!f->fp || !p_fseek)
        return -1;
    if (fs_acq() != 0)
        return -1;
    rc = p_fseek(f->fp, (long long)off, 0);
    fs_rel();
    if (rc == 0)
        f->total = off;
    return rc ? -1 : 0;
}

long a7r4_de_fs_write(int fd, const void *buf, long n)
{
    long rc;
    fs_take_lock();
    rc = fs_write_impl(fd, buf, n);
    fs_drop_lock();
    return rc;
}

long a7r4_de_fs_written(int fd)
{
    long rc;
    fs_take_lock();
    if (fd < 0 || fd >= DE_FS_MAX_FD || !g_fds[fd].used || !g_fds[fd].wr)
        rc = -1;
    else
        rc = g_fds[fd].total + g_fds[fd].wn;
    fs_drop_lock();
    return rc;
}

int a7r4_de_fs_close(int fd)
{
    int rc;
    fs_take_lock();
    rc = fs_close_impl(fd);
    fs_drop_lock();
    return rc;
}

int a7r4_de_fs_rename(const char *from, const char *to)
{
    int rc;
    fs_take_lock();
    rc = fs_rename_impl(from, to);
    fs_drop_lock();
    return rc;
}

int a7r4_de_fs_remove(const char *path)
{
    int rc;
    fs_take_lock();
    rc = fs_remove_impl(path);
    fs_drop_lock();
    return rc;
}

void a7r4_de_fs_jrn_begin(void)
{
    fs_take_lock();
    fs_jrn_begin_impl();
    fs_drop_lock();
}

void a7r4_de_fs_jrn(const char *s)
{
    fs_take_lock();
    fs_jrn_impl(s);
    fs_drop_lock();
}
