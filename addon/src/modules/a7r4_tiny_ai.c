/*
 * Ported & adapted from BlackMaple1203/A7R4-Enhanced (a7r4_tiny_ai.c)
 * Upgraded with public libInfraFsys.so Fsys_* primary SD scanner/reader (FAT32+exFAT)
 * and Wi-Fi QR overlay coexistence guard.
 */
#include "a7r4_tiny_ai.h"
#include "a7r4_tiny_ai_builtin.h"
#include "a7r4_fb.h"
#include "a7r4_pbctx.h"
#include "a7r3_menu_touch.h"
#include "a7r3_sys.h"

/*
 * A7R4 FW 1.20 纯内存自训练轻量 AI 目标检测与自动追焦模块 (v3 小目标多核版)
 *
 * 1. 实时画面抓取（零内核模块、只读 /dev/mem）：
 *    /proc/udm/dmm_units 中 type=0x00030700、size=0x000cb700 的 4 个环形缓冲为
 *    索尼 ISP 硬件实时取景金字塔：
 *      - offset 0x000000: 640x426 UYVY（完整高分 3:2 画面，用于 v3 与 SAHI 局部裁剪）
 *      - offset 0x096000: 320x213 UYVY（硬件 1/2 缩放，兼容 v1/v2 模型）
 * 2. v3 多核推理内核：
 *    - ARMv7 edsp SMLAD 指令加速 PW1X1 / CONV3X3（单循环 4 次 INT8 MAC）
 *    - 3 核并行工作池（主推理线程 + 2 个持久化 helper 线程，纯 SYS_futex + DSB 零锁同步，
 *      无额外 libc 符号，预留 1+ 颗 Cortex-A5 核心保障原厂 UI 与 AF 流畅）
 *    - 新增 OP_SPD2X 无损空间转通道下采样 + OP_UPSAMPLE2X FPN 上采样融合（Add/Concat），
 *      支持 stride-4 高分辨率检测头（如 144x96 -> 36x24 = 864 格，远距小目标精度大幅提升）
 * 3. SAHI 双尺度远距小目标追踪：
 *    - 全图与 640x426 原生高清 2x/2.5x 局部裁剪智能协同，弱信号立即局部放大确认，
 *      检出小目标后自动开启 ROI 2x 高清锁定追焦并映射回 640x480 OSD 坐标。
 */

#define LV_UNIT_TYPE        0x00030700UL
#define LV_L0_W             640u
#define LV_L0_H             426u
#define LV_L0_STRIDE        (LV_L0_W * 2u) /* 1280 B/row */
#define LV_L1_OFFSET        0x00096000UL
#define LV_L1_W             320u
#define LV_L1_H             213u
#define LV_L1_STRIDE        (LV_L1_W * 2u) /* 640 B/row */
#define LV_L1_BYTES         (LV_L1_W * LV_L1_H * 2u) /* 136320 B */
#define LV_UNIT_MAP_BYTES   (LV_L1_OFFSET + LV_L1_BYTES) /* 751104 B <= 0x0cb700 */
#define LV_MAX_SLOTS        4u

/* 已反汇编校验的 A7R4 v1.20 viewUnified2.so 实时追踪接口（Thumb） */
#define VU2_FN_GET_OBJ_TRK  0x005788f9UL /* CmnViewModelWrpCamTracking::getObjectTrackingStatus() */
#define VU2_FN_DO_TRK_ON    0x00578a23UL /* CmnViewModelWrpCamTracking::doTrackingOn(int osd_x, int osd_y) */

/* 已校验的 A7R4 v1.20 SD 卡扫描接口（同 a7r4_shutter_sfx.c / a7r4_lut.c） */
#define FSYS_GET_DRV_FROM_PATH 0x0001712dUL
#define FSYS_GET_DEV_MUTEX_ID  0x0001704dUL
#define FSYS_UNLOCK_DEVICE     0x000268c9UL
#define FSYS_GET_MOUNT_DRIVES  0x00018771UL
#define FSYS_SET_CONTEXT       0x00026a15UL
#define FSYS_PRFILE_FSFIRST    0x00021949UL
#define FSYS_PRFILE_FSNEXT     0x00021b3dUL
#define FSYS_PF2_FOPEN         0x0002ea95UL
#define FSYS_PF2_FREAD         0x0002eb41UL
#define FSYS_PF2_FCLOSE        0x0002e909UL

#define MC_TNTFS_OPENDIR       0x0001a2c1UL
#define MC_TNTFS_CLOSEDIR      0x0001a3c5UL
#define MC_TNTFS_READDIR       0x0001a481UL
#define MC_TNTFS_FOPEN         0x0001aa99UL
#define MC_TNTFS_FCLOSE        0x0001abc1UL
#define MC_TNTFS_FREAD         0x0001ac7dUL

#define ACT_BUF_CAP         131072u /* 128 KB: 支持 144x96x32@s2 / 160x112x24@s2 / 36x24x128@s4 */
#define SKIP_BUF_CAP        65536u  /* 64 KB: 残差跳连缓冲 */
#define FPN_BUF_CAP         65536u  /* 64 KB: 高分辨率 stride-4 FPN 旁路缓冲 */
#define AI_MAX_GRID_CELLS   1120u   /* 最大热力图网格 40x28 = 1120 格 */
#define AI_MT_MAX_THREADS   4u
#define AI_MT_DEFAULT_TH    3u      /* 默认 3 核并行，预留 1 核给索尼原厂 UI/AF */
#define TRK_COOLDOWN_MS     650u    /* 自动触发原生实时追焦的最小冷却间隔 */
#define TRK_STREAK_NEED     2       /* 连续检测到目标 2 帧（或高置信首帧）即触发原生追焦 */
#define OSD_HIDE_MISSES     3       /* 连续 3 帧未检出才隐藏 OSD 框，防闪烁 */
#define SAHI_WEAK_THRESH    22      /* 全图弱信号阈值（%）：达到即触发局部 2x 高清复核 */

extern int pthread_create(unsigned long *tid, const void *attr,
                          void *(*fn)(void *), void *arg)
    __attribute__((weak));

extern int a7r4_fbr_is_running(void) __attribute__((weak));

typedef int      (*ai_fsys_get_drv_fn)(const char *path, void **out_drv);
typedef int      (*ai_fsys_get_mutex_fn)(void *dev_name);
typedef int      (*ai_fsys_unlock_dev_fn)(int mutex_id);
typedef unsigned (*ai_fsys_mount_drives_fn)(void);
typedef void     (*ai_fsys_set_ctx_fn)(void *ctx);
typedef int      (*ai_prfile_fsfirst_fn)(void *drv, const char *pat, unsigned attr, void *info);
typedef int      (*ai_prfile_fsnext_fn)(void *drv, void *info);
typedef void    *(*ai_pf2_fopen_fn)(const char *path, const char *mode);
typedef uint32_t (*ai_pf2_fread_fn)(void *buf, uint32_t sz, uint32_t cnt, void *fp);
typedef int      (*ai_pf2_fclose_fn)(void *fp);
typedef void    *(*ai_tntfs_opendir_fn)(const char *path);
typedef void    *(*ai_tntfs_readdir_fn)(void *dir);
typedef int      (*ai_tntfs_closedir_fn)(void *dir);
typedef void    *(*ai_tntfs_fopen_fn)(const char *path, const char *mode);
typedef int      (*ai_tntfs_fread_fn)(void *fp, void *buf, int len);
typedef int      (*ai_tntfs_fclose_fn)(void *fp);

extern void *dlsym(void *handle, const char *symbol);

typedef uint32_t (*ai_pub_fs_mounts_fn)(void);
typedef int      (*ai_pub_fs_first_fn)(const char *pattern, uint32_t attr_mask, void *find_info);
typedef int      (*ai_pub_fs_next_fn)(void *find_info);
typedef int      (*ai_pub_fs_open_fn)(const char *path, int *out_fh, uint32_t mode);
typedef int      (*ai_pub_fs_read_fn)(int fh, void *buf, uint32_t size);
typedef int      (*ai_pub_fs_close_fn)(int fh);

struct ai_sd_entry {
    char    name[32];
    char    path[80];
    char    spath[80];
    char    log_drive;
    uint8_t is_tntfs;
    uint8_t is_fsys;
};

struct lv_slot {
    unsigned long pa;
    void         *map_base;
    unsigned long map_len;
    const volatile uint8_t *l0_ptr; /* 640x426 UYVY */
    const volatile uint8_t *l1_ptr; /* 320x213 UYVY */
    uint32_t      last_sig;
};

struct ai_mt_job {
    int            op;
    const int8_t  *in;
    int8_t        *out;
    const int8_t  *wt;
    const int32_t *bias;
    const int32_t *mult;
    const int8_t  *skip;
    unsigned       h;
    unsigned       w;
    unsigned       ic;
    unsigned       oc;
    unsigned       stride;
    unsigned       total_units;
    int            relu;
};

struct ai_mt_slot {
    volatile unsigned done;
    volatile unsigned alive;
    uint32_t          pad[6]; /* 32-byte cacheline isolation on Cortex-A5 */
};

/* exp(-d / 16.0) * 1024 for d = 0..127 (整数 softmax 查找表，零浮点依赖) */
static const uint16_t g_exp_lut[128] = {
    1024, 962, 904, 849, 797, 749, 704, 661, 621, 583, 548, 515, 484, 454, 427, 401,
     377, 354, 332, 312, 293, 276, 259, 243, 228, 215, 202, 189, 178, 167, 157, 148,
     139, 130, 122, 115, 108, 101,  95,  89,  84,  79,  74,  70,  65,  61,  58,  54,
      51,  48,  45,  42,  40,  37,  35,  33,  31,  29,  27,  26,  24,  23,  21,  20,
      19,  18,  17,  16,  15,  14,  13,  12,  11,  11,  10,   9,   9,   8,   8,   7,
       7,   6,   6,   6,   5,   5,   5,   4,   4,   4,   4,   3,   3,   3,   3,   3,
       3,   2,   2,   2,   2,   2,   2,   2,   2,   1,   1,   1,   1,   1,   1,   1,
       1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1
};

/* 用户配置与运行状态 */
static volatile int      g_ai_installed;
static volatile int      g_ai_stop;
static volatile int      g_ai_thread_running;
static volatile int      g_ai_mode       = A7R4_AI_MODE_OFF;
static volatile int      g_ai_target_cls = 0; /* 0 = 全部前景类别 */
static volatile int      g_ai_sens       = A7R4_AI_SENS_MID;
static volatile int      g_ai_sahi_mode  = A7R4_AI_SAHI_AUTO;
static volatile int      g_ai_sel_model  = 0; /* 0 = 内置模型 */
static volatile unsigned g_ai_reload_seq;
static volatile unsigned g_ai_rescan_seq;
static volatile unsigned g_ai_rescan_done;

/* 实时检测诊断 */
static volatile unsigned g_ai_last_ms;
static volatile int      g_ai_last_cls;
static volatile int      g_ai_last_conf;
static volatile unsigned g_ai_frames;
static volatile int      g_ai_trk_locked;

/* 主输入线程追焦 RPC */
static volatile int      g_trk_req;
static volatile int      g_trk_done;
static volatile int      g_trk_fire;
static volatile int      g_trk_x;
static volatile int      g_trk_y;
static volatile int      g_trk_status;
static volatile int      g_trk_fired;

/* 实时取景 DMA 映射 */
static int            g_lv_mem_fd = -1;
static struct lv_slot g_lv_slots[LV_MAX_SLOTS];
static unsigned       g_lv_cnt;
static char           g_dmm_buf[16384];

/* 模型权重与激活乒乓缓冲（静态纯内存 .bss，不占 .so 体积） */
static uint8_t  g_model_buf[A7AI_MODEL_BUF_CAP] __attribute__((aligned(4)));
static int      g_model_ready;
static struct a7ai_header     g_cur_hdr;
static struct a7ai_layer_desc g_cur_layers[A7AI_MAX_LAYERS];
static const uint8_t         *g_cur_payload;

static int8_t   g_act_a[ACT_BUF_CAP]    __attribute__((aligned(16)));
static int8_t   g_act_b[ACT_BUF_CAP]    __attribute__((aligned(16)));
static int8_t   g_act_skip[SKIP_BUF_CAP] __attribute__((aligned(16)));
static int8_t   g_act_fpn[FPN_BUF_CAP]   __attribute__((aligned(16)));
static uint8_t  g_probs[AI_MAX_GRID_CELLS * A7AI_MAX_CLASSES];
static uint8_t  g_find_info[2112]       __attribute__((aligned(16)));

/* 多核工作池状态（零 RMW 原子操作，纯 DSB + SYS_futex） */
static struct ai_mt_job  g_mt_job;
static struct ai_mt_slot g_mt_slots[AI_MT_MAX_THREADS];
static volatile unsigned g_mt_epoch;
static volatile unsigned g_mt_active_workers;
static volatile unsigned g_mt_want_threads = AI_MT_DEFAULT_TH;
static volatile unsigned g_mt_sleeping_mask;
static volatile unsigned g_mt_main_waiting;
static volatile int      g_mt_quit;
static int               g_mt_inited;

/* SD 卡模型列表 */
static struct ai_sd_entry g_sd_models[A7AI_MAX_SD_MODELS];
static volatile int       g_sd_count;
static char               g_builtin_label[36];

/* FSYS 函数指针 */
static ai_fsys_get_drv_fn      g_fsys_get_drv;
static ai_fsys_get_mutex_fn    g_fsys_get_mutex;
static ai_fsys_unlock_dev_fn   g_fsys_unlock_dev;
static ai_fsys_mount_drives_fn g_fsys_mount_drives;
static ai_fsys_set_ctx_fn      g_fsys_set_ctx;
static ai_prfile_fsfirst_fn    g_prfile_fsfirst;
static ai_prfile_fsnext_fn     g_prfile_fsnext;
static ai_pf2_fopen_fn         g_pf2_fopen;
static ai_pf2_fread_fn         g_pf2_fread;
static ai_pf2_fclose_fn        g_pf2_fclose;
static ai_tntfs_opendir_fn     g_tntfs_opendir;
static ai_tntfs_readdir_fn     g_tntfs_readdir;
static ai_tntfs_closedir_fn    g_tntfs_closedir;
static ai_tntfs_fopen_fn       g_tntfs_fopen;
static ai_tntfs_fread_fn       g_tntfs_fread;
static ai_tntfs_fclose_fn      g_tntfs_fclose;

static ai_pub_fs_mounts_fn     g_pub_fs_mounts;
static ai_pub_fs_first_fn      g_pub_fs_first;
static ai_pub_fs_next_fn       g_pub_fs_next;
static ai_pub_fs_open_fn       g_pub_fs_open;
static ai_pub_fs_read_fn       g_pub_fs_read;
static ai_pub_fs_close_fn      g_pub_fs_close;

static void ai_resolve_pub_fsys(void)
{
    if (!g_pub_fs_mounts) g_pub_fs_mounts = (ai_pub_fs_mounts_fn)dlsym(NULL, "Fsys_GetMountDrives");
    if (!g_pub_fs_first)  g_pub_fs_first  = (ai_pub_fs_first_fn)dlsym(NULL, "Fsys_FindFirst");
    if (!g_pub_fs_next)   g_pub_fs_next   = (ai_pub_fs_next_fn)dlsym(NULL, "Fsys_FindNext");
    if (!g_pub_fs_open)   g_pub_fs_open   = (ai_pub_fs_open_fn)dlsym(NULL, "Fsys_Open");
    if (!g_pub_fs_read)   g_pub_fs_read   = (ai_pub_fs_read_fn)dlsym(NULL, "Fsys_Read");
    if (!g_pub_fs_close)  g_pub_fs_close  = (ai_pub_fs_close_fn)dlsym(NULL, "Fsys_Close");
}

/* ---------- 基础工具函数（无 libc / 无 libgcc 除法依赖） ---------- */

static void ai_mem_zero(void *dst, unsigned n)
{
    uint8_t *p = (uint8_t *)dst;
    unsigned i = 0u;
    if ((((uintptr_t)p) & 3u) == 0u) {
        uint32_t *w = (uint32_t *)dst;
        unsigned nw = n >> 2;
        for (i = 0u; i < nw; i++)
            w[i] = 0u;
        i = nw << 2;
    }
    for (; i < n; i++)
        p[i] = 0u;
}

static void ai_mem_copy(void *dst, const void *src, unsigned n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    unsigned i = 0u;
    if (((((uintptr_t)d) | ((uintptr_t)s)) & 3u) == 0u) {
        uint32_t *dw = (uint32_t *)dst;
        const uint32_t *sw = (const uint32_t *)src;
        unsigned nw = n >> 2;
        for (i = 0u; i < nw; i++)
            dw[i] = sw[i];
        i = nw << 2;
    }
    for (; i < n; i++)
        d[i] = s[i];
}

static unsigned ai_udiv32(unsigned num, unsigned den)
{
    unsigned q = 0u, r = 0u;
    int i;
    if (den == 0u)
        return 0u;
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> (unsigned)i) & 1u);
        if (r >= den) {
            r -= den;
            q |= (1u << (unsigned)i);
        }
    }
    return q;
}

static void ai_str_copy(char *dst, const char *src, unsigned cap)
{
    unsigned i = 0u;
    if (!cap)
        return;
    while (src && src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static char ai_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int ai_str_contains_ci(const char *s, const char *sub)
{
    unsigned i;
    if (!s || !sub || !sub[0])
        return 0;
    while (*s) {
        for (i = 0u; sub[i]; i++) {
            if (!s[i] || ai_lower(s[i]) != ai_lower(sub[i]))
                break;
        }
        if (!sub[i])
            return 1;
        s++;
    }
    return 0;
}

static int ai_ends_with_a7ai(const char *s)
{
    static const char ext[6] = ".a7ai";
    unsigned n = 0u, i;
    if (!s)
        return 0;
    while (s[n])
        n++;
    if (n < 5u)
        return 0;
    for (i = 0u; i < 5u; i++) {
        if (ai_lower(s[n - 5u + i]) != ext[i])
            return 0;
    }
    return 1;
}

static uint32_t ai_crc32(const uint8_t *data, unsigned len)
{
    uint32_t crc = 0xffffffffu;
    unsigned i;
    for (i = 0u; i < len; i++) {
        unsigned b;
        crc ^= (uint32_t)data[i];
        for (b = 0u; b < 8u; b++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

/* 根据类别名称自动匹配 OSD 徽章颜色与字母（兼容飞机专精单类与多类模型） */
static int ai_class_badge_id(int cls)
{
    const char *nm;
    if (g_model_ready && cls >= 1 && cls < (int)g_cur_hdr.num_classes) {
        nm = g_cur_hdr.class_names[cls];
        /* UTF-8: 飞机 = \xe9\xa3\x9e\xe6\x9c\xba, 鸟 = \xe9\xb8\x9f, 车 = \xe8\xbd\xa6 */
        if (ai_str_contains_ci(nm, "\xe9\xa3\x9e") ||
            ai_str_contains_ci(nm, "plane") ||
            ai_str_contains_ci(nm, "air"))
            return 3; /* 'P' 品红 */
        if (ai_str_contains_ci(nm, "\xe9\xb8\x9f") ||
            ai_str_contains_ci(nm, "bird"))
            return 1; /* 'B' 青色 */
        if (ai_str_contains_ci(nm, "\xe8\xbd\xa6") ||
            ai_str_contains_ci(nm, "car") ||
            ai_str_contains_ci(nm, "veh"))
            return 2; /* 'C' 黄色 */
    }
    return cls;
}

/* ---------- .a7ai v1/v2/v3 模型解析与校验 ---------- */

static int ai_parse_model(const uint8_t *raw, unsigned len)
{
    struct a7ai_header hdr;
    unsigned hdr_sz = (unsigned)sizeof(struct a7ai_header);
    unsigned desc_sz;
    unsigned payload_off;
    unsigned payload_len;
    uint32_t crc;
    unsigned i;
    unsigned cur_w, cur_h, cur_c;
    unsigned skip_w = 0u, skip_h = 0u, skip_c = 0u;
    unsigned fpn_w = 0u, fpn_h = 0u, fpn_c = 0u;

    if (!raw || len < hdr_sz + sizeof(struct a7ai_layer_desc) || len > A7AI_MODEL_BUF_CAP)
        return -1;
    ai_mem_copy(&hdr, raw, hdr_sz);
    if (hdr.magic != A7AI_MAGIC || hdr.version < 1u || hdr.version > A7AI_VERSION)
        return -2;
    if (hdr.total_bytes != len)
        return -3;
    if (hdr.in_w < 64u || hdr.in_w > 160u || (hdr.in_w & 7u) != 0u ||
        hdr.in_h < 48u || hdr.in_h > 112u || (hdr.in_h & 7u) != 0u ||
        hdr.in_c != 3u)
        return -4;
    if ((unsigned)hdr.in_w * (unsigned)hdr.in_h * 3u > ACT_BUF_CAP)
        return -4;
    if (hdr.num_classes < 2u || hdr.num_classes > A7AI_MAX_CLASSES)
        return -5;
    if (hdr.num_layers == 0u || hdr.num_layers > A7AI_MAX_LAYERS)
        return -6;

    desc_sz = (unsigned)hdr.num_layers * (unsigned)sizeof(struct a7ai_layer_desc);
    if (hdr_sz + desc_sz > len)
        return -7;

    crc = ai_crc32(raw + hdr_sz, len - hdr_sz);
    if (crc != hdr.crc32)
        return -8;

    payload_off = hdr_sz + desc_sz;
    payload_len = len - payload_off;
    cur_w = hdr.in_w;
    cur_h = hdr.in_h;
    cur_c = hdr.in_c;

    for (i = 0u; i < hdr.num_layers; i++) {
        struct a7ai_layer_desc d;
        unsigned w_bytes = 0u, b_bytes = 0u, m_bytes = 0u, ow, oh;
        ai_mem_copy(&d, raw + hdr_sz + i * sizeof(struct a7ai_layer_desc), sizeof(d));
        if (d.in_c != cur_c || d.out_c == 0u || d.out_c > 128u)
            return -10;

        if (d.op == A7AI_OP_CONV3X3 || d.op == A7AI_OP_DW3X3 || d.op == A7AI_OP_PW1X1) {
            if (d.stride != 1u && d.stride != 2u)
                return -11;
            if (d.op == A7AI_OP_CONV3X3) {
                w_bytes = (unsigned)d.out_c * 9u * (unsigned)d.in_c;
            } else if (d.op == A7AI_OP_DW3X3) {
                if (d.out_c != d.in_c)
                    return -12;
                w_bytes = (unsigned)d.out_c * 9u;
            } else {
                if (d.stride != 1u)
                    return -13;
                w_bytes = (unsigned)d.out_c * (unsigned)d.in_c;
            }
            b_bytes = (unsigned)d.out_c * 4u;
            m_bytes = (unsigned)d.out_c * 4u;
            if (d.w_off + w_bytes > payload_len ||
                d.b_off + b_bytes > payload_len ||
                d.m_off + m_bytes > payload_len)
                return -15;
            if ((d.b_off & 3u) != 0u || (d.m_off & 3u) != 0u)
                return -16;
            ow = (d.stride == 2u) ? ((cur_w + 1u) >> 1) : cur_w;
            oh = (d.stride == 2u) ? ((cur_h + 1u) >> 1) : cur_h;
            if ((d.ext_flags & A7AI_LF_ADD_SKIP) &&
                (ow != skip_w || oh != skip_h || d.out_c != skip_c))
                return -19;
            if ((d.ext_flags & A7AI_LF_ADD_FPN) &&
                (ow != fpn_w || oh != fpn_h || d.out_c != fpn_c))
                return -20;
        } else if (d.op == A7AI_OP_SPD2X) {
            if ((cur_w & 1u) != 0u || (cur_h & 1u) != 0u ||
                d.stride != 2u || d.out_c != d.in_c * 4u)
                return -21;
            ow = cur_w >> 1;
            oh = cur_h >> 1;
        } else if (d.op == A7AI_OP_UPSAMPLE2X) {
            if (d.stride != 1u)
                return -22;
            ow = cur_w << 1;
            oh = cur_h << 1;
            if (d.ext_flags & A7AI_LF_CAT_FPN) {
                if (fpn_c == 0u || ow != fpn_w || oh != fpn_h ||
                    (unsigned)d.out_c != cur_c + fpn_c)
                    return -23;
            } else if (d.ext_flags & A7AI_LF_ADD_FPN) {
                if (fpn_c == 0u || ow != fpn_w || oh != fpn_h ||
                    d.out_c != cur_c || d.out_c != fpn_c)
                    return -24;
            } else {
                if (d.out_c != cur_c)
                    return -25;
            }
        } else {
            return -14;
        }

        if (ow * oh * (unsigned)d.out_c > ACT_BUF_CAP)
            return -17;
        if (d.ext_flags & A7AI_LF_SAVE_SKIP) {
            if (ow * oh * (unsigned)d.out_c > SKIP_BUF_CAP)
                return -19;
            skip_w = ow; skip_h = oh; skip_c = d.out_c;
        }
        if (d.ext_flags & A7AI_LF_SAVE_FPN) {
            if (ow * oh * (unsigned)d.out_c > FPN_BUF_CAP)
                return -20;
            fpn_w = ow; fpn_h = oh; fpn_c = d.out_c;
        }

        ai_mem_copy(&g_cur_layers[i], &d, sizeof(d));
        cur_w = ow;
        cur_h = oh;
        cur_c = d.out_c;
    }

    if (cur_c != hdr.num_classes || cur_w == 0u || cur_h == 0u ||
        cur_w * cur_h > AI_MAX_GRID_CELLS)
        return -18;

    /* 拷贝到安全内部静态缓冲 */
    if (raw != g_model_buf)
        ai_mem_copy(g_model_buf, raw, len);
    hdr.model_name[23] = '\0';
    for (i = 0u; i < A7AI_MAX_CLASSES; i++)
        hdr.class_names[i][15] = '\0';
    ai_mem_copy(&g_cur_hdr, &hdr, sizeof(hdr));
    g_cur_payload = g_model_buf + payload_off;
    if (g_ai_target_cls >= (int)hdr.num_classes)
        g_ai_target_cls = 0;
    a7r3_dsb();
    g_model_ready = 1;
    a7r3_dsb();
    return 0;
}

/* ---------- 实时取景 DMA (type=0x00030700) 只读映射 ---------- */

static int ai_hex_n(const char *s, int len, unsigned long *out)
{
    unsigned long v = 0UL;
    int i;
    if (len <= 0 || len > 8)
        return 0;
    for (i = 0; i < len; i++) {
        char c = s[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    *out = v;
    return 1;
}

static void ai_lv_unmap_all(void)
{
    unsigned i;
    for (i = 0u; i < g_lv_cnt; i++) {
        if (g_lv_slots[i].map_base) {
            a7r3_munmap(g_lv_slots[i].map_base, (size_t)g_lv_slots[i].map_len);
            g_lv_slots[i].map_base = NULL;
            g_lv_slots[i].l0_ptr   = NULL;
            g_lv_slots[i].l1_ptr   = NULL;
        }
    }
    g_lv_cnt = 0u;
    if (g_lv_mem_fd >= 0) {
        a7r3_close(g_lv_mem_fd);
        g_lv_mem_fd = -1;
    }
}

static int ai_lv_discover_and_map(void)
{
    int fd, n = 0, pos = 0;
    unsigned long pas[LV_MAX_SLOTS];
    unsigned npa = 0u, i;

    if (g_lv_cnt > 0u)
        return 0;

    fd = a7r3_open("/proc/udm/dmm_units", A7R3_O_RDONLY, 0);
    if (fd < 0)
        return -1;
    while (n < (int)sizeof(g_dmm_buf) - 1) {
        long r = a7r3_read(fd, g_dmm_buf + n, (size_t)((int)sizeof(g_dmm_buf) - 1 - n));
        if (r <= 0)
            break;
        n += (int)r;
    }
    a7r3_close(fd);
    g_dmm_buf[n] = '\0';

    while (pos < n && npa < LV_MAX_SLOTS) {
        int e = pos, p, t = 0;
        int ts[10], tl[10];
        unsigned long type = 0UL, addr = 0UL, size = 0UL;
        while (e < n && g_dmm_buf[e] != '\n')
            e++;
        p = pos;
        while (p < e && t < 10) {
            int s;
            while (p < e && (g_dmm_buf[p] == ' ' || g_dmm_buf[p] == '\t' || g_dmm_buf[p] == '\r'))
                p++;
            if (p >= e)
                break;
            s = p;
            while (p < e && g_dmm_buf[p] != ' ' && g_dmm_buf[p] != '\t' && g_dmm_buf[p] != '\r')
                p++;
            ts[t] = s;
            tl[t] = p - s;
            t++;
        }
        if (t >= 10 &&
            ai_hex_n(g_dmm_buf + ts[1], tl[1], &type) &&
            ai_hex_n(g_dmm_buf + ts[8], tl[8], &addr) &&
            ai_hex_n(g_dmm_buf + ts[9], tl[9], &size)) {
            if (type == LV_UNIT_TYPE &&
                size >= LV_UNIT_MAP_BYTES &&
                addr >= 0x0a000000UL && addr < 0x3fc00000UL) {
                unsigned k;
                int dup = 0;
                for (k = 0u; k < npa; k++) {
                    if (pas[k] == addr)
                        dup = 1;
                }
                if (!dup)
                    pas[npa++] = addr;
            }
        }
        pos = e + 1;
    }

    if (npa == 0u)
        return -2;

    if (g_lv_mem_fd < 0) {
        g_lv_mem_fd = a7r3_open("/dev/mem", A7R3_O_RDONLY | A7R3_O_SYNC, 0);
        if (g_lv_mem_fd < 0)
            return -3;
    }

    for (i = 0u; i < npa; i++) {
        unsigned long pa0  = pas[i];
        unsigned long base = pa0 & ~0xfffUL;
        unsigned long off  = pa0 - base;
        unsigned long mlen = (off + LV_UNIT_MAP_BYTES + 0xfffUL) & ~0xfffUL;
        void *m = a7r3_mmap2(NULL, (size_t)mlen, A7R3_PROT_READ,
                             A7R3_MAP_SHARED, g_lv_mem_fd, base >> 12);
        if (!m || (unsigned long)(uintptr_t)m >= 0xfffff000UL)
            continue;
        g_lv_slots[g_lv_cnt].pa       = pa0;
        g_lv_slots[g_lv_cnt].map_base = m;
        g_lv_slots[g_lv_cnt].map_len  = mlen;
        g_lv_slots[g_lv_cnt].l0_ptr   = (const volatile uint8_t *)m + off;
        g_lv_slots[g_lv_cnt].l1_ptr   = (const volatile uint8_t *)m + off + LV_L1_OFFSET;
        g_lv_slots[g_lv_cnt].last_sig = 0u;
        g_lv_cnt++;
    }

    a7r3_log_hex("A7R4_AI_LV_SLOTS=", (unsigned long)g_lv_cnt);
    if (g_lv_cnt > 0u)
        a7r3_log_hex("A7R4_AI_LV_PA0=", g_lv_slots[0].pa);
    return (g_lv_cnt > 0u) ? 0 : -4;
}

static uint32_t ai_slot_sig(const volatile uint8_t *p)
{
    uint32_t h = 2166136261u;
    unsigned i;
    for (i = 0u; i < 16u; i++) {
        unsigned off = (i * 8192u) & 0x1fffcu;
        if (off + 4u <= LV_L1_BYTES) {
            uint32_t w = *(const volatile uint32_t *)(const volatile void *)(p + off);
            h = (h ^ ((w >> 8) & 0xffu)) * 16777619u;
            h = (h ^ ((w >> 24) & 0xffu)) * 16777619u;
        }
    }
    return h;
}

/*
 * 极速实时画面采样器（32-bit 整字读取消除 /dev/mem 字节读瓶颈）：
 * - 全图模式直接采样硬件 1/2 缩放的 L1 (320x213) 缓冲（4x 更小带宽、天然抗锯齿）
 * - SAHI 裁剪模式直接按 32-bit UYVY 整字读取 L0 (640x426) 局部区域（4x 更少非缓存读）
 */
static int ai_capture_crop(int8_t *dst_nhwc,
                           unsigned cx0, unsigned cy0, unsigned cw, unsigned ch,
                           int *out_changed)
{
    static unsigned last_pick = 0u;
    uint16_t sy_lut[112];
    uint16_t sx_lut[160];
    unsigned i, pick = last_pick;
    int changed = 0;
    const volatile uint8_t *src;
    unsigned src_stride, src_w, src_h;
    int8_t *out = dst_nhwc;
    unsigned oy, ox;
    unsigned in_w = g_cur_hdr.in_w;
    unsigned in_h = g_cur_hdr.in_h;
    int use_l1, avg2;

    if (out_changed)
        *out_changed = 0;
    if (g_lv_cnt == 0u || in_w > 160u || in_h > 112u)
        return -1;

    for (i = 0u; i < g_lv_cnt; i++) {
        unsigned idx = last_pick + 1u + i;
        while (idx >= g_lv_cnt)
            idx -= g_lv_cnt;
        {
            uint32_t s = ai_slot_sig(g_lv_slots[idx].l1_ptr);
            if (s != g_lv_slots[idx].last_sig) {
                g_lv_slots[idx].last_sig = s;
                pick = idx;
                changed = 1;
            }
        }
    }
    if (out_changed)
        *out_changed = changed;
    if (!changed) {
        pick = last_pick + 1u;
        if (pick >= g_lv_cnt)
            pick = 0u;
    }
    last_pick = pick;

    if (cw == 0u || ch == 0u || cx0 + cw > LV_L0_W || cy0 + ch > LV_L0_H) {
        cx0 = 0u; cy0 = 0u; cw = LV_L0_W; ch = LV_L0_H;
    }

    use_l1 = (cx0 == 0u && cy0 == 0u && cw == LV_L0_W && ch == LV_L0_H);
    if (use_l1) {
        src = g_lv_slots[pick].l1_ptr;
        src_stride = LV_L1_STRIDE;
        src_w = LV_L1_W;
        src_h = LV_L1_H;
        cx0 = 0u; cy0 = 0u; cw = LV_L1_W; ch = LV_L1_H;
    } else {
        src = g_lv_slots[pick].l0_ptr;
        src_stride = LV_L0_STRIDE;
        src_w = LV_L0_W;
        src_h = LV_L0_H;
    }

    for (oy = 0u; oy < in_h; oy++) {
        unsigned sy = cy0 + ai_udiv32((oy * 2u + 1u) * ch, in_h * 2u);
        if (sy >= src_h) sy = src_h - 1u;
        sy_lut[oy] = (uint16_t)sy;
    }
    for (ox = 0u; ox < in_w; ox++) {
        unsigned sx = cx0 + ai_udiv32((ox * 2u + 1u) * cw, in_w * 2u);
        if (sx >= src_w) sx = src_w - 1u;
        sx_lut[ox] = (uint16_t)sx;
    }

    avg2 = (cw >= (in_w << 1)) ? 1 : 0;
    if (avg2) {
        for (oy = 0u; oy < in_h; oy++) {
            const volatile uint32_t *row32 =
                (const volatile uint32_t *)(const volatile void *)(src + (unsigned)sy_lut[oy] * src_stride);
            unsigned prev_idx = 0xffffffffu;
            uint32_t w = 0u;
            for (ox = 0u; ox < in_w; ox++) {
                unsigned idx = (unsigned)sx_lut[ox] >> 1;
                int u, y, v;
                if (idx != prev_idx) {
                    w = row32[idx];
                    prev_idx = idx;
                }
                u = (int)(w & 0xffu);
                y = ((int)((w >> 8) & 0xffu) + (int)((w >> 24) & 0xffu)) >> 1;
                v = (int)((w >> 16) & 0xffu);
                out[0] = (int8_t)(y - 128);
                out[1] = (int8_t)(u - 128);
                out[2] = (int8_t)(v - 128);
                out += 3;
            }
        }
    } else {
        for (oy = 0u; oy < in_h; oy++) {
            const volatile uint32_t *row32 =
                (const volatile uint32_t *)(const volatile void *)(src + (unsigned)sy_lut[oy] * src_stride);
            unsigned prev_idx = 0xffffffffu;
            uint32_t w = 0u;
            for (ox = 0u; ox < in_w; ox++) {
                unsigned px = (unsigned)sx_lut[ox];
                unsigned idx = px >> 1;
                int u, y, v;
                if (idx != prev_idx) {
                    w = row32[idx];
                    prev_idx = idx;
                }
                u = (int)(w & 0xffu);
                y = (int)((px & 1u) ? ((w >> 24) & 0xffu) : ((w >> 8) & 0xffu));
                v = (int)((w >> 16) & 0xffu);
                out[0] = (int8_t)(y - 128);
                out[1] = (int8_t)(u - 128);
                out[2] = (int8_t)(v - 128);
                out += 3;
            }
        }
    }
    return 0;
}

/* ---------- 极速定点 INT8 推理内核（ARMv7 SMLAD + 3 核并行池） ---------- */

static inline int8_t ai_requant(int32_t acc, int32_t mult, int relu)
{
    int64_t prod = (int64_t)acc * (int64_t)mult;
    int32_t q = (int32_t)((prod + (1LL << 23)) >> 24);
    if (relu) {
        if (q < 0) q = 0;
        else if (q > 127) q = 127;
    } else {
        if (q < -127) q = -127;
        else if (q > 127) q = 127;
    }
    return (int8_t)q;
}

static void ai_run_conv3x3_rows(const int8_t *in, int8_t *out,
                                unsigned h, unsigned w, unsigned ic,
                                unsigned oc, unsigned stride, int relu,
                                const int8_t *wt, const int32_t *bias, const int32_t *mult,
                                unsigned y_start, unsigned y_end)
{
    unsigned ow = (stride == 2u) ? ((w + 1u) >> 1) : w;
    unsigned oy, ox, o;
#ifdef __arm__
    int use_smlad = (((uintptr_t)in & 3u) == 0u && ((uintptr_t)wt & 3u) == 0u &&
                     ic >= 4u && (ic & 3u) == 0u);
#endif

    for (oy = y_start; oy < y_end; oy++) {
        int iy0 = (int)(oy * stride) - 1;
        for (ox = 0u; ox < ow; ox++) {
            int ix0 = (int)(ox * stride) - 1;
            int8_t *op = out + (oy * ow + ox) * oc;
            for (o = 0u; o < oc; o++) {
                int32_t acc = bias[o];
                const int8_t *wo = wt + o * (9u * ic);
                int ky, kx;
                for (ky = 0; ky < 3; ky++) {
                    int iy = iy0 + ky;
                    if (iy < 0 || iy >= (int)h)
                        continue;
                    for (kx = 0; kx < 3; kx++) {
                        int ix = ix0 + kx;
                        if (ix < 0 || ix >= (int)w)
                            continue;
                        {
                            const int8_t *ip = in + ((unsigned)iy * w + (unsigned)ix) * ic;
                            const int8_t *wk = wo + ((unsigned)ky * 3u + (unsigned)kx) * ic;
                            if (ic == 3u) {
                                acc += (int32_t)ip[0] * (int32_t)wk[0] +
                                       (int32_t)ip[1] * (int32_t)wk[1] +
                                       (int32_t)ip[2] * (int32_t)wk[2];
                            } else {
                                unsigned c = 0u;
#ifdef __arm__
                                if (use_smlad) {
                                    const uint32_t *ip4 = (const uint32_t *)(const void *)ip;
                                    const uint32_t *wk4 = (const uint32_t *)(const void *)wk;
                                    unsigned n4 = ic >> 2;
                                    unsigned k;
                                    for (k = 0u; k < n4; k++) {
                                        uint32_t a = ip4[k], b = wk4[k];
                                        uint32_t ae, be, ao, bo;
                                        __asm__ volatile(
                                            ".arch armv7-a\n\t"
                                            "sxtb16 %1, %5\n\t"
                                            "sxtb16 %2, %6\n\t"
                                            "smlad  %0, %1, %2, %0\n\t"
                                            "sxtb16 %3, %5, ror #8\n\t"
                                            "sxtb16 %4, %6, ror #8\n\t"
                                            "smlad  %0, %3, %4, %0\n\t"
                                            : "+r"(acc), "=&r"(ae), "=&r"(be), "=&r"(ao), "=&r"(bo)
                                            : "r"(a), "r"(b)
                                        );
                                    }
                                    c = ic;
                                }
#endif
                                for (; c < ic; c++)
                                    acc += (int32_t)ip[c] * (int32_t)wk[c];
                            }
                        }
                    }
                }
                op[o] = ai_requant(acc, mult[o], relu);
            }
        }
    }
}

static void ai_run_dw3x3_rows(const int8_t *in, int8_t *out,
                              unsigned h, unsigned w, unsigned ch,
                              unsigned stride, int relu,
                              const int8_t *wt, const int32_t *bias, const int32_t *mult,
                              unsigned y_start, unsigned y_end)
{
    unsigned ow = (stride == 2u) ? ((w + 1u) >> 1) : w;
    unsigned oy, ox, c, kidx;
    int32_t acc[128];
    int8_t  wk[9][128];

    /* 将 [ch][9] 转为 L1 连续 [9][ch]，消除内层 c*9 步长寻址 */
    for (c = 0u; c < ch; c++) {
        const int8_t *wc = wt + c * 9u;
        wk[0][c] = wc[0]; wk[1][c] = wc[1]; wk[2][c] = wc[2];
        wk[3][c] = wc[3]; wk[4][c] = wc[4]; wk[5][c] = wc[5];
        wk[6][c] = wc[6]; wk[7][c] = wc[7]; wk[8][c] = wc[8];
    }

    for (oy = y_start; oy < y_end; oy++) {
        int iy0 = (int)(oy * stride) - 1;
        for (ox = 0u; ox < ow; ox++) {
            int ix0 = (int)(ox * stride) - 1;
            int8_t *op = out + (oy * ow + ox) * ch;
            int ky, kx;
            for (c = 0u; c < ch; c++)
                acc[c] = bias[c];
            for (ky = 0; ky < 3; ky++) {
                int iy = iy0 + ky;
                if (iy < 0 || iy >= (int)h)
                    continue;
                for (kx = 0; kx < 3; kx++) {
                    int ix = ix0 + kx;
                    const int8_t *ip;
                    const int8_t *wp;
                    if (ix < 0 || ix >= (int)w)
                        continue;
                    kidx = (unsigned)ky * 3u + (unsigned)kx;
                    ip = in + ((unsigned)iy * w + (unsigned)ix) * ch;
                    wp = wk[kidx];
                    c = 0u;
                    for (; c + 4u <= ch; c += 4u) {
                        acc[c]     += (int32_t)ip[c]     * (int32_t)wp[c];
                        acc[c + 1] += (int32_t)ip[c + 1] * (int32_t)wp[c + 1];
                        acc[c + 2] += (int32_t)ip[c + 2] * (int32_t)wp[c + 2];
                        acc[c + 3] += (int32_t)ip[c + 3] * (int32_t)wp[c + 3];
                    }
                    for (; c < ch; c++)
                        acc[c] += (int32_t)ip[c] * (int32_t)wp[c];
                }
            }
            for (c = 0u; c < ch; c++)
                op[c] = ai_requant(acc[c], mult[c], relu);
        }
    }
}

static inline int8_t ai_requant_skip(int32_t acc, int32_t mult, int relu, int8_t sp_val)
{
    int32_t v = (int32_t)ai_requant(acc, mult, 0) + (int32_t)sp_val;
    if (relu) {
        if (v < 0) v = 0;
        else if (v > 127) v = 127;
    } else {
        if (v < -127) v = -127;
        else if (v > 127) v = 127;
    }
    return (int8_t)v;
}

static void ai_run_pw1x1_range(const int8_t *in, int8_t *out,
                               unsigned p_start, unsigned p_end,
                               unsigned ic, unsigned oc, int relu,
                               const int8_t *wt, const int32_t *bias, const int32_t *mult,
                               const int8_t *skip_in)
{
    unsigned p, o, c;
#ifdef __arm__
    int use_smlad = (((uintptr_t)in & 3u) == 0u && ((uintptr_t)wt & 3u) == 0u && (ic & 3u) == 0u);
    if (use_smlad) {
        unsigned n4 = ic >> 2;
        /* 4 像素分块软件流水 SMLAD 微内核：去掉 volatile + 提前预取 4 像素消除 Cortex-A5 load-use 停顿 */
        for (p = p_start; p + 4u <= p_end; p += 4u) {
            const uint32_t *ip0 = (const uint32_t *)(const void *)(in + p * ic);
            const uint32_t *ip1 = (const uint32_t *)(const void *)(in + (p + 1u) * ic);
            const uint32_t *ip2 = (const uint32_t *)(const void *)(in + (p + 2u) * ic);
            const uint32_t *ip3 = (const uint32_t *)(const void *)(in + (p + 3u) * ic);
            int8_t *op0 = out + p * oc;
            int8_t *op1 = op0 + oc;
            int8_t *op2 = op1 + oc;
            int8_t *op3 = op2 + oc;
            const int8_t *sp0 = skip_in ? (skip_in + p * oc) : NULL;
            for (o = 0u; o < oc; o++) {
                int32_t acc0 = bias[o];
                int32_t acc1 = acc0;
                int32_t acc2 = acc0;
                int32_t acc3 = acc0;
                const uint32_t *wo4 = (const uint32_t *)(const void *)(wt + o * ic);
                unsigned k;
                for (k = 0u; k < n4; k++) {
                    uint32_t wv = wo4[k];
                    uint32_t a0 = ip0[k];
                    uint32_t a1 = ip1[k];
                    uint32_t a2 = ip2[k];
                    uint32_t a3 = ip3[k];
                    uint32_t we, wo;
                    uint32_t ae0, ao0, ae1, ao1;
                    __asm__(
                        ".arch armv7-a\n\t"
                        "sxtb16 %0, %2\n\t"
                        "sxtb16 %1, %2, ror #8\n\t"
                        : "=&r"(we), "=&r"(wo)
                        : "r"(wv)
                    );
                    __asm__(
                        ".arch armv7-a\n\t"
                        "sxtb16 %2, %6\n\t"
                        "sxtb16 %3, %7\n\t"
                        "sxtb16 %4, %6, ror #8\n\t"
                        "sxtb16 %5, %7, ror #8\n\t"
                        "smlad  %0, %2, %8, %0\n\t"
                        "smlad  %1, %3, %8, %1\n\t"
                        "smlad  %0, %4, %9, %0\n\t"
                        "smlad  %1, %5, %9, %1\n\t"
                        : "+r"(acc0), "+r"(acc1),
                          "=&r"(ae0), "=&r"(ae1), "=&r"(ao0), "=&r"(ao1)
                        : "r"(a0), "r"(a1), "r"(we), "r"(wo)
                    );
                    __asm__(
                        ".arch armv7-a\n\t"
                        "sxtb16 %2, %6\n\t"
                        "sxtb16 %3, %7\n\t"
                        "sxtb16 %4, %6, ror #8\n\t"
                        "sxtb16 %5, %7, ror #8\n\t"
                        "smlad  %0, %2, %8, %0\n\t"
                        "smlad  %1, %3, %8, %1\n\t"
                        "smlad  %0, %4, %9, %0\n\t"
                        "smlad  %1, %5, %9, %1\n\t"
                        : "+r"(acc2), "+r"(acc3),
                          "=&r"(ae0), "=&r"(ae1), "=&r"(ao0), "=&r"(ao1)
                        : "r"(a2), "r"(a3), "r"(we), "r"(wo)
                    );
                }
                if (sp0) {
                    int32_t m = mult[o];
                    op0[o] = ai_requant_skip(acc0, m, relu, sp0[o]);
                    op1[o] = ai_requant_skip(acc1, m, relu, sp0[oc + o]);
                    op2[o] = ai_requant_skip(acc2, m, relu, sp0[(oc << 1) + o]);
                    op3[o] = ai_requant_skip(acc3, m, relu, sp0[oc * 3u + o]);
                } else {
                    int32_t m = mult[o];
                    op0[o] = ai_requant(acc0, m, relu);
                    op1[o] = ai_requant(acc1, m, relu);
                    op2[o] = ai_requant(acc2, m, relu);
                    op3[o] = ai_requant(acc3, m, relu);
                }
            }
        }
        /* 尾数像素 (0..3) */
        for (; p < p_end; p++) {
            const uint32_t *ip4 = (const uint32_t *)(const void *)(in + p * ic);
            int8_t *op = out + p * oc;
            const int8_t *sp = skip_in ? (skip_in + p * oc) : NULL;
            for (o = 0u; o < oc; o++) {
                int32_t acc = bias[o];
                const uint32_t *wo4 = (const uint32_t *)(const void *)(wt + o * ic);
                unsigned k;
                for (k = 0u; k < n4; k++) {
                    uint32_t a = ip4[k], b = wo4[k];
                    uint32_t ae, be, ao, bo;
                    __asm__ volatile(
                        ".arch armv7-a\n\t"
                        "sxtb16 %1, %5\n\t"
                        "sxtb16 %2, %6\n\t"
                        "smlad  %0, %1, %2, %0\n\t"
                        "sxtb16 %3, %5, ror #8\n\t"
                        "sxtb16 %4, %6, ror #8\n\t"
                        "smlad  %0, %3, %4, %0\n\t"
                        : "+r"(acc), "=&r"(ae), "=&r"(be), "=&r"(ao), "=&r"(bo)
                        : "r"(a), "r"(b)
                    );
                }
                op[o] = sp ? ai_requant_skip(acc, mult[o], relu, sp[o])
                           : ai_requant(acc, mult[o], relu);
            }
        }
        return;
    }
#endif
    for (p = p_start; p < p_end; p++) {
        const int8_t *ip = in + p * ic;
        int8_t *op = out + p * oc;
        const int8_t *sp = skip_in ? (skip_in + p * oc) : NULL;
        for (o = 0u; o < oc; o++) {
            int32_t acc = bias[o];
            const int8_t *wo = wt + o * ic;
            c = 0u;
            for (; c + 4u <= ic; c += 4u) {
                acc += (int32_t)ip[c]     * (int32_t)wo[c]     +
                       (int32_t)ip[c + 1] * (int32_t)wo[c + 1] +
                       (int32_t)ip[c + 2] * (int32_t)wo[c + 2] +
                       (int32_t)ip[c + 3] * (int32_t)wo[c + 3];
            }
            for (; c < ic; c++)
                acc += (int32_t)ip[c] * (int32_t)wo[c];
            op[o] = sp ? ai_requant_skip(acc, mult[o], relu, sp[o])
                       : ai_requant(acc, mult[o], relu);
        }
    }
}

static void ai_run_spd2x(const int8_t *in, int8_t *out,
                         unsigned h, unsigned w, unsigned ic)
{
    unsigned oh = h >> 1;
    unsigned ow = w >> 1;
    unsigned oc = ic << 2;
    unsigned oy, ox, c;

    for (oy = 0u; oy < oh; oy++) {
        const int8_t *r0 = in + ((oy << 1) * w) * ic;
        const int8_t *r1 = r0 + w * ic;
        int8_t *op = out + (oy * ow) * oc;
        for (ox = 0u; ox < ow; ox++) {
            const int8_t *p00 = r0 + (ox << 1) * ic;
            const int8_t *p01 = p00 + ic;
            const int8_t *p10 = r1 + (ox << 1) * ic;
            const int8_t *p11 = p10 + ic;
            for (c = 0u; c < ic; c++) op[c]             = p00[c];
            for (c = 0u; c < ic; c++) op[ic + c]        = p01[c];
            for (c = 0u; c < ic; c++) op[(ic << 1) + c] = p10[c];
            for (c = 0u; c < ic; c++) op[ic * 3u + c]   = p11[c];
            op += oc;
        }
    }
}

static void ai_run_upsample2x(const int8_t *in, int8_t *out,
                              unsigned h, unsigned w, unsigned ic,
                              unsigned ext_flags, int relu,
                              const int8_t *fpn, unsigned fpn_c)
{
    unsigned oh = h << 1;
    unsigned ow = w << 1;
    unsigned oy, ox, c;

    if ((ext_flags & A7AI_LF_CAT_FPN) && fpn && fpn_c > 0u) {
        unsigned oc = ic + fpn_c;
        for (oy = 0u; oy < oh; oy++) {
            const int8_t *srow = in + ((oy >> 1) * w) * ic;
            const int8_t *frow = fpn + (oy * ow) * fpn_c;
            int8_t *drow = out + (oy * ow) * oc;
            for (ox = 0u; ox < ow; ox++) {
                const int8_t *sp = srow + (ox >> 1) * ic;
                const int8_t *fp = frow + ox * fpn_c;
                int8_t *dp = drow + ox * oc;
                for (c = 0u; c < ic; c++) dp[c] = sp[c];
                for (c = 0u; c < fpn_c; c++) dp[ic + c] = fp[c];
            }
        }
    } else if ((ext_flags & A7AI_LF_ADD_FPN) && fpn && fpn_c == ic) {
        for (oy = 0u; oy < oh; oy++) {
            const int8_t *srow = in + ((oy >> 1) * w) * ic;
            const int8_t *frow = fpn + (oy * ow) * ic;
            int8_t *drow = out + (oy * ow) * ic;
            for (ox = 0u; ox < ow; ox++) {
                const int8_t *sp = srow + (ox >> 1) * ic;
                const int8_t *fp = frow + ox * ic;
                int8_t *dp = drow + ox * ic;
                for (c = 0u; c < ic; c++) {
                    int32_t v = (int32_t)sp[c] + (int32_t)fp[c];
                    if (relu) {
                        if (v < 0) v = 0;
                        else if (v > 127) v = 127;
                    } else {
                        if (v < -127) v = -127;
                        else if (v > 127) v = 127;
                    }
                    dp[c] = (int8_t)v;
                }
            }
        }
    } else {
        for (oy = 0u; oy < oh; oy++) {
            const int8_t *srow = in + ((oy >> 1) * w) * ic;
            int8_t *drow = out + (oy * ow) * ic;
            for (ox = 0u; ox < ow; ox++) {
                const int8_t *sp = srow + (ox >> 1) * ic;
                int8_t *dp = drow + ox * ic;
                for (c = 0u; c < ic; c++) dp[c] = sp[c];
            }
        }
    }
}

/* ---------- 多核工作池（纯 DSB + SYS_futex，零额外符号） ---------- */

static void ai_mt_exec_range(unsigned u0, unsigned u1)
{
    if (u0 >= u1)
        return;
    if (g_mt_job.op == A7AI_OP_CONV3X3) {
        ai_run_conv3x3_rows(g_mt_job.in, g_mt_job.out,
                            g_mt_job.h, g_mt_job.w, g_mt_job.ic, g_mt_job.oc,
                            g_mt_job.stride, g_mt_job.relu,
                            g_mt_job.wt, g_mt_job.bias, g_mt_job.mult,
                            u0, u1);
    } else if (g_mt_job.op == A7AI_OP_DW3X3) {
        ai_run_dw3x3_rows(g_mt_job.in, g_mt_job.out,
                          g_mt_job.h, g_mt_job.w, g_mt_job.ic,
                          g_mt_job.stride, g_mt_job.relu,
                          g_mt_job.wt, g_mt_job.bias, g_mt_job.mult,
                          u0, u1);
    } else if (g_mt_job.op == A7AI_OP_PW1X1) {
        ai_run_pw1x1_range(g_mt_job.in, g_mt_job.out,
                           u0, u1, g_mt_job.ic, g_mt_job.oc, g_mt_job.relu,
                           g_mt_job.wt, g_mt_job.bias, g_mt_job.mult,
                           g_mt_job.skip);
    }
}

static void ai_mt_exec_slice(unsigned tid)
{
    unsigned nt = g_mt_active_workers + 1u;
    unsigned tot = g_mt_job.total_units;
    unsigned base = ai_udiv32(tot, nt);
    unsigned rem  = tot - base * nt;
    unsigned u0   = tid * base + ((tid < rem) ? tid : rem);
    unsigned u1   = u0 + base + ((tid < rem) ? 1u : 0u);
    ai_mt_exec_range(u0, u1);
}

static void *ai_mt_helper_fn(void *arg)
{
    unsigned tid = (unsigned)(uintptr_t)arg;
    unsigned bit = 1u << tid;
    unsigned seen_epoch = 0u;

    g_mt_slots[tid].done = 0u;
    g_mt_slots[tid].alive = 1u;
    a7r3_dsb();

    for (;;) {
        unsigned cur = g_mt_epoch;
        if (cur == seen_epoch) {
            unsigned spin;
            if (g_mt_quit)
                break;
            /* 层间短自旋消除全部帧内 futex 系统调用；帧间空闲时自动睡眠零功耗 */
            for (spin = 0u; spin < 12000u; spin++) {
                cur = g_mt_epoch;
                if (cur != seen_epoch || g_mt_quit)
                    break;
            }
            if (cur == seen_epoch) {
                if (g_mt_quit)
                    break;
                __atomic_fetch_or(&g_mt_sleeping_mask, bit, __ATOMIC_SEQ_CST);
                cur = g_mt_epoch;
                if (cur == seen_epoch && !g_mt_quit)
                    a7r3_futex_wait(&g_mt_epoch, seen_epoch, 200u);
                __atomic_fetch_and(&g_mt_sleeping_mask, ~bit, __ATOMIC_SEQ_CST);
                continue;
            }
        }
        a7r3_dsb();
        seen_epoch = cur;
        if (g_mt_quit)
            break;
        ai_mt_exec_slice(tid);
        a7r3_dsb();
        g_mt_slots[tid].done = seen_epoch;
        a7r3_dsb();
        if (g_mt_main_waiting)
            a7r3_futex_wake_all(&g_mt_slots[tid].done);
    }

    g_mt_slots[tid].alive = 0u;
    a7r3_dsb();
    return NULL;
}

static void ai_mt_ensure_started(void)
{
    unsigned want, nw, i;
    int (*volatile pcreate)(unsigned long *, const void *,
                            void *(*)(void *), void *) = pthread_create;
    if (g_mt_inited)
        return;
    g_mt_inited = 1;
    want = g_mt_want_threads;
    if (want < 1u) want = 1u;
    if (want > AI_MT_MAX_THREADS) want = AI_MT_MAX_THREADS;
    nw = want - 1u;
    if (nw == 0u || !pcreate) {
        g_mt_active_workers = 0u;
        return;
    }

    g_mt_quit = 0;
    g_mt_epoch = 0u;
    for (i = 0u; i < AI_MT_MAX_THREADS; i++) {
        g_mt_slots[i].done = 0u;
        g_mt_slots[i].alive = 0u;
    }
    a7r3_dsb();

    {
        unsigned spawned = 0u;
        for (i = 1u; i <= nw; i++) {
            unsigned long tid = 0UL;
            if (pcreate(&tid, NULL, ai_mt_helper_fn, (void *)(uintptr_t)i) == 0)
                spawned++;
            else
                break;
        }
        /* 等待工作线程就绪（通常 < 1 ms） */
        if (spawned > 0u) {
            unsigned wait_i;
            for (wait_i = 0u; wait_i < 50u; wait_i++) {
                unsigned ready = 0u;
                a7r3_dsb();
                for (i = 1u; i <= spawned; i++) {
                    if (g_mt_slots[i].alive)
                        ready++;
                }
                if (ready == spawned)
                    break;
                a7r3_nanosleep_ms(1u);
            }
        }
        g_mt_active_workers = spawned;
        a7r3_dsb();
        a7r3_log_hex("A7R4_AI_MT_TH=", (unsigned long)(spawned + 1u));
    }
}

static void ai_mt_shutdown(void)
{
    unsigned i, spin;
    if (!g_mt_inited)
        return;
    if (g_mt_active_workers > 0u) {
        g_mt_quit = 1;
        a7r3_dsb();
        g_mt_epoch = g_mt_epoch + 1u;
        a7r3_dsb();
        a7r3_futex_wake_all(&g_mt_epoch);
        for (spin = 0u; spin < 100u; spin++) {
            unsigned alive = 0u;
            a7r3_dsb();
            for (i = 1u; i <= g_mt_active_workers; i++) {
                if (g_mt_slots[i].alive)
                    alive++;
            }
            if (alive == 0u)
                break;
            a7r3_nanosleep_ms(5u);
        }
    }
    g_mt_active_workers = 0u;
    g_mt_inited = 0;
    a7r3_dsb();
}

static void ai_mt_dispatch(unsigned total_units)
{
    unsigned nw = g_mt_active_workers;
    unsigned next_epoch, tid;

    /* 单线程或极小计算层（如末层小网格）直接内联执行，零同步开销 */
    if (nw == 0u || total_units < (nw + 1u) * 2u) {
        ai_mt_exec_range(0u, total_units);
        return;
    }

    g_mt_job.total_units = total_units;
    a7r3_dsb();
    next_epoch = g_mt_epoch + 1u;
    g_mt_epoch = next_epoch;
    a7r3_dsb();
    if (g_mt_sleeping_mask != 0u)
        a7r3_futex_wake_all(&g_mt_epoch);

    /* 主线程并行执行第 0 分片 */
    ai_mt_exec_slice(0u);

    /* 汇合所有工作线程 */
    for (tid = 1u; tid <= nw; tid++) {
        while (g_mt_slots[tid].done != next_epoch) {
            unsigned spin;
            unsigned cur = g_mt_slots[tid].done;
            if (cur == next_epoch)
                break;
            for (spin = 0u; spin < 12000u; spin++) {
                cur = g_mt_slots[tid].done;
                if (cur == next_epoch)
                    break;
            }
            if (cur != next_epoch) {
                g_mt_main_waiting = 1u;
                a7r3_dsb();
                cur = g_mt_slots[tid].done;
                if (cur != next_epoch)
                    a7r3_futex_wait(&g_mt_slots[tid].done, cur, 50u);
                g_mt_main_waiting = 0u;
                a7r3_dsb();
            }
        }
    }
    a7r3_dsb();
}

/* 执行完整 v1/v2/v3 推理：输入在 g_act_a，输出热力图指针与网格尺寸通过参数返回 */
static const int8_t *ai_infer_network(unsigned *out_gw, unsigned *out_gh)
{
    const int8_t *cur_in  = g_act_a;
    int8_t       *cur_out = g_act_b;
    unsigned h = g_cur_hdr.in_h;
    unsigned w = g_cur_hdr.in_w;
    unsigned fpn_c = 0u;
    unsigned i;

    ai_mt_ensure_started();

    for (i = 0u; i < g_cur_hdr.num_layers; i++) {
        const struct a7ai_layer_desc *d = &g_cur_layers[i];
        const int8_t  *wt   = (const int8_t *)(g_cur_payload + d->w_off);
        const int32_t *bias = (const int32_t *)(const void *)(g_cur_payload + d->b_off);
        const int32_t *mult = (const int32_t *)(const void *)(g_cur_payload + d->m_off);
        const int8_t  *skip = (d->ext_flags & A7AI_LF_ADD_FPN) ? g_act_fpn :
                              ((d->ext_flags & A7AI_LF_ADD_SKIP) ? g_act_skip : NULL);

        if (d->op == A7AI_OP_CONV3X3) {
            unsigned oh = (d->stride == 2u) ? ((h + 1u) >> 1) : h;
            unsigned ow = (d->stride == 2u) ? ((w + 1u) >> 1) : w;
            g_mt_job.op = A7AI_OP_CONV3X3;
            g_mt_job.in = cur_in; g_mt_job.out = cur_out;
            g_mt_job.h = h; g_mt_job.w = w; g_mt_job.ic = d->in_c; g_mt_job.oc = d->out_c;
            g_mt_job.stride = d->stride; g_mt_job.relu = d->relu;
            g_mt_job.wt = wt; g_mt_job.bias = bias; g_mt_job.mult = mult; g_mt_job.skip = NULL;
            ai_mt_dispatch(oh);
            h = oh; w = ow;
        } else if (d->op == A7AI_OP_DW3X3) {
            unsigned oh = (d->stride == 2u) ? ((h + 1u) >> 1) : h;
            unsigned ow = (d->stride == 2u) ? ((w + 1u) >> 1) : w;
            g_mt_job.op = A7AI_OP_DW3X3;
            g_mt_job.in = cur_in; g_mt_job.out = cur_out;
            g_mt_job.h = h; g_mt_job.w = w; g_mt_job.ic = d->in_c; g_mt_job.oc = d->out_c;
            g_mt_job.stride = d->stride; g_mt_job.relu = d->relu;
            g_mt_job.wt = wt; g_mt_job.bias = bias; g_mt_job.mult = mult; g_mt_job.skip = NULL;
            ai_mt_dispatch(oh);
            h = oh; w = ow;
        } else if (d->op == A7AI_OP_PW1X1) {
            g_mt_job.op = A7AI_OP_PW1X1;
            g_mt_job.in = cur_in; g_mt_job.out = cur_out;
            g_mt_job.h = h; g_mt_job.w = w; g_mt_job.ic = d->in_c; g_mt_job.oc = d->out_c;
            g_mt_job.stride = 1u; g_mt_job.relu = d->relu;
            g_mt_job.wt = wt; g_mt_job.bias = bias; g_mt_job.mult = mult; g_mt_job.skip = skip;
            ai_mt_dispatch(h * w);
        } else if (d->op == A7AI_OP_SPD2X) {
            ai_run_spd2x(cur_in, cur_out, h, w, d->in_c);
            h >>= 1;
            w >>= 1;
        } else if (d->op == A7AI_OP_UPSAMPLE2X) {
            ai_run_upsample2x(cur_in, cur_out, h, w, d->in_c,
                              d->ext_flags, d->relu, g_act_fpn, fpn_c);
            h <<= 1;
            w <<= 1;
        }

        if (d->ext_flags & A7AI_LF_SAVE_SKIP) {
            unsigned nbytes = h * w * (unsigned)d->out_c;
            if (nbytes <= SKIP_BUF_CAP)
                ai_mem_copy(g_act_skip, cur_out, nbytes);
        }
        if (d->ext_flags & A7AI_LF_SAVE_FPN) {
            unsigned nbytes = h * w * (unsigned)d->out_c;
            if (nbytes <= FPN_BUF_CAP) {
                ai_mem_copy(g_act_fpn, cur_out, nbytes);
                fpn_c = d->out_c;
            }
        }
        {
            const int8_t *tmp = cur_in;
            cur_in = cur_out;
            cur_out = (int8_t *)(uintptr_t)tmp;
        }
    }

    *out_gw = w;
    *out_gh = h;
    return cur_in;
}

/* ---------- 空间热力图后处理（支持高分 stride-4 与 SAHI 裁剪坐标反算） ---------- */

static int ai_sens_thresh(int sens)
{
    if (sens == A7R4_AI_SENS_LOW)
        return 72;
    if (sens == A7R4_AI_SENS_HIGH)
        return 38;
    return 54;
}

static int ai_decode_heatmap(const int8_t *logits, unsigned gw, unsigned gh,
                             unsigned nc, int want_cls, int thresh_pct,
                             unsigned crop_x0, unsigned crop_y0,
                             unsigned crop_w, unsigned crop_h,
                             int *out_cls, int *out_conf,
                             int *out_cx, int *out_cy, int *out_hw, int *out_hh,
                             int *out_weak_conf, int *out_weak_lx, int *out_weak_ly)
{
    unsigned gy, gx, c;
    int best_p = 0, best_c = 0;
    unsigned best_x = 0u, best_y = 0u;

    if (out_weak_conf) *out_weak_conf = 0;
    if (gw * gh > AI_MAX_GRID_CELLS || nc > A7AI_MAX_CLASSES)
        return 0;

    for (gy = 0u; gy < gh; gy++) {
        for (gx = 0u; gx < gw; gx++) {
            unsigned base = (gy * gw + gx) * nc;
            int bg_l = logits[base];
            int max_fg = -128;
            int max_l = bg_l;
            unsigned sum = 0u, inv_sum;
            uint16_t ev[A7AI_MAX_CLASSES];
            for (c = 1u; c < nc; c++) {
                int lv = (int)logits[base + c];
                if (lv > max_fg) max_fg = lv;
                if (lv > max_l)  max_l  = lv;
            }
            /* 快速剪枝：当背景置信度领先最高前景 >24 (即前景概率必 <18% < SAHI弱阈值) 直接跳过 */
            if (max_fg + 24 < bg_l) {
                g_probs[base] = 100u;
                for (c = 1u; c < nc; c++)
                    g_probs[base + c] = 0u;
                continue;
            }
            for (c = 0u; c < nc; c++) {
                int diff = max_l - (int)logits[base + c];
                ev[c] = (diff >= 0 && diff < 128) ? g_exp_lut[diff] : 0u;
                sum += ev[c];
            }
            if (sum == 0u)
                sum = 1u;
            inv_sum = ai_udiv32(6553600u, sum);
            for (c = 0u; c < nc; c++) {
                unsigned pct = ((unsigned)ev[c] * inv_sum + 32768u) >> 16;
                if (pct > 100u) pct = 100u;
                g_probs[base + c] = (uint8_t)pct;
                if (c >= 1u && (want_cls == 0 || (int)c == want_cls)) {
                    if ((int)pct > best_p) {
                        best_p = (int)pct;
                        best_c = (int)c;
                        best_x = gx;
                        best_y = gy;
                    }
                }
            }
        }
    }

    if (best_c > 0 && out_weak_conf && out_weak_lx && out_weak_ly) {
        *out_weak_conf = best_p;
        *out_weak_lx = (int)crop_x0 + (int)ai_udiv32((best_x * 2u + 1u) * crop_w, gw * 2u);
        *out_weak_ly = (int)crop_y0 + (int)ai_udiv32((best_y * 2u + 1u) * crop_h, gh * 2u);
    }

    if (best_p < thresh_pct || best_c <= 0)
        return 0;

    /* 聚合峰值周围邻域内的同类激活格（stride-4 高分网格用 7x7，stride-8 用 5x5） */
    {
        unsigned wsum = 0u, sx = 0u, sy = 0u;
        int min_x = (int)best_x, max_x = (int)best_x;
        int min_y = (int)best_y, max_y = (int)best_y;
        int sub_th = (thresh_pct * 21) >> 5;
        int rad = (gw >= 24u) ? 3 : 2;
        int dy, dx;
        for (dy = -rad; dy <= rad; dy++) {
            int y = (int)best_y + dy;
            if (y < 0 || y >= (int)gh) continue;
            for (dx = -rad; dx <= rad; dx++) {
                int x = (int)best_x + dx;
                unsigned p;
                if (x < 0 || x >= (int)gw) continue;
                p = g_probs[((unsigned)y * gw + (unsigned)x) * nc + (unsigned)best_c];
                if ((int)p >= sub_th) {
                    wsum += p;
                    sx += p * (unsigned)(x * 2 + 1);
                    sy += p * (unsigned)(y * 2 + 1);
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                }
            }
        }
        if (wsum == 0u) {
            wsum = 1u;
            sx = best_x * 2u + 1u;
            sy = best_y * 2u + 1u;
        }
        /* 反算到 640x480 OSD 坐标系（3:2 取景位于 x=0..639, y=27..453） */
        *out_cx = (int)crop_x0 + (int)ai_udiv32(sx * crop_w, wsum * gw * 2u);
        *out_cy = 27 + (int)crop_y0 + (int)ai_udiv32(sy * crop_h, wsum * gh * 2u);
        *out_hw = (int)ai_udiv32((unsigned)(max_x - min_x + 1) * crop_w, gw * 2u) + 8;
        *out_hh = (int)ai_udiv32((unsigned)(max_y - min_y + 1) * crop_h, gh * 2u) + 8;
        if (*out_hw < 22) *out_hw = 22;
        if (*out_hw > 160) *out_hw = 160;
        if (*out_hh < 18) *out_hh = 18;
        if (*out_hh > 120) *out_hh = 120;
        *out_cls  = best_c;
        *out_conf = best_p;
    }
    return 1;
}

/* ---------- SD 卡 /AI_MODELS/ 扫描与读取 ---------- */

static void ai_init_fsys(void)
{
    unsigned long fsys = a7r3_mod_base("/libInfraFsys.so");
    unsigned long mc   = a7r3_mod_base("/libInfraMediaCommon.so");
    if (!fsys)
        return;
    g_fsys_get_drv      = (ai_fsys_get_drv_fn)(uintptr_t)(fsys + FSYS_GET_DRV_FROM_PATH);
    g_fsys_get_mutex    = (ai_fsys_get_mutex_fn)(uintptr_t)(fsys + FSYS_GET_DEV_MUTEX_ID);
    g_fsys_unlock_dev   = (ai_fsys_unlock_dev_fn)(uintptr_t)(fsys + FSYS_UNLOCK_DEVICE);
    g_fsys_mount_drives = (ai_fsys_mount_drives_fn)(uintptr_t)(fsys + FSYS_GET_MOUNT_DRIVES);
    g_fsys_set_ctx      = (ai_fsys_set_ctx_fn)(uintptr_t)(fsys + FSYS_SET_CONTEXT);
    g_prfile_fsfirst    = (ai_prfile_fsfirst_fn)(uintptr_t)(fsys + FSYS_PRFILE_FSFIRST);
    g_prfile_fsnext     = (ai_prfile_fsnext_fn)(uintptr_t)(fsys + FSYS_PRFILE_FSNEXT);
    g_pf2_fopen         = (ai_pf2_fopen_fn)(uintptr_t)(fsys + FSYS_PF2_FOPEN);
    g_pf2_fread         = (ai_pf2_fread_fn)(uintptr_t)(fsys + FSYS_PF2_FREAD);
    g_pf2_fclose        = (ai_pf2_fclose_fn)(uintptr_t)(fsys + FSYS_PF2_FCLOSE);
    if (mc) {
        g_tntfs_opendir  = (ai_tntfs_opendir_fn)(uintptr_t)(mc + MC_TNTFS_OPENDIR);
        g_tntfs_readdir  = (ai_tntfs_readdir_fn)(uintptr_t)(mc + MC_TNTFS_READDIR);
        g_tntfs_closedir = (ai_tntfs_closedir_fn)(uintptr_t)(mc + MC_TNTFS_CLOSEDIR);
        g_tntfs_fopen    = (ai_tntfs_fopen_fn)(uintptr_t)(mc + MC_TNTFS_FOPEN);
        g_tntfs_fread    = (ai_tntfs_fread_fn)(uintptr_t)(mc + MC_TNTFS_FREAD);
        g_tntfs_fclose   = (ai_tntfs_fclose_fn)(uintptr_t)(mc + MC_TNTFS_FCLOSE);
    }
}

static int ai_acquire_drive(char drive, void **out_drv, int *out_mutex, uint8_t *out_fstype)
{
    char root[4];
    void *drv = NULL;
    if (!g_fsys_get_drv || !g_fsys_get_mutex || !g_fsys_unlock_dev)
        return -1;
    root[0] = drive; root[1] = ':'; root[2] = '\\'; root[3] = '\0';
    if (g_fsys_get_drv(root, &drv) != 0 || !drv)
        return -1;
    *out_drv    = drv;
    *out_mutex  = g_fsys_get_mutex((uint8_t *)drv + 0xe1c);
    *out_fstype = *((const uint8_t *)drv + 0xde8);
    return 0;
}

static void ai_add_sd_entry(char pf_drive, char log_drive, const char *fname, const char *sname, int is_tntfs, int *io_cnt)
{
    struct ai_sd_entry *e;
    unsigned k;
    if (*io_cnt >= A7AI_MAX_SD_MODELS)
        return;
    e = &g_sd_models[*io_cnt];
    ai_mem_zero(e, sizeof(*e));
    e->path[0] = pf_drive; e->path[1] = ':'; e->path[2] = '\\';
    ai_str_copy(e->path + 3, "AI_MODELS\\", sizeof(e->path) - 3u);
    k = 0u;
    while (e->path[k]) k++;
    ai_str_copy(e->path + k, fname, sizeof(e->path) - k);
    ai_str_copy(e->name, fname, sizeof(e->name));
    if (sname && sname[0] && sname[0] != '.') {
        e->spath[0] = pf_drive; e->spath[1] = ':'; e->spath[2] = '\\';
        ai_str_copy(e->spath + 3, "AI_MODELS\\", sizeof(e->spath) - 3u);
        k = 0u;
        while (e->spath[k]) k++;
        ai_str_copy(e->spath + k, sname, sizeof(e->spath) - k);
    }
    e->log_drive = log_drive;
    e->is_tntfs  = (uint8_t)(is_tntfs ? 1 : 0);
    (*io_cnt)++;
}

static int ai_str_cmp_ci(const char *a, const char *b)
{
    unsigned i = 0u;
    while (a[i] && b[i]) {
        char ca = (a[i] >= 'A' && a[i] <= 'Z') ? (char)(a[i] + 32) : a[i];
        char cb = (b[i] >= 'A' && b[i] <= 'Z') ? (char)(b[i] + 32) : b[i];
        if (ca != cb)
            return (int)(unsigned char)ca - (int)(unsigned char)cb;
        i++;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

static void ai_sort_sd_entries(int cnt)
{
    int i, j;
    for (i = 0; i < cnt; i++) {
        for (j = i + 1; j < cnt; j++) {
            if (ai_str_cmp_ci(g_sd_models[j].name, g_sd_models[i].name) < 0) {
                struct ai_sd_entry tmp = g_sd_models[i];
                g_sd_models[i] = g_sd_models[j];
                g_sd_models[j] = tmp;
            }
        }
    }
}

static void ai_add_fsys_entry(char drive, const char *subdir, const char *fname, int *io_cnt)
{
    struct ai_sd_entry *e;
    int i;
    unsigned k = 0u;
    if (*io_cnt >= A7AI_MAX_SD_MODELS)
        return;
    for (i = 0; i < *io_cnt; i++) {
        if (ai_str_cmp_ci(g_sd_models[i].name, fname) == 0)
            return;
    }
    e = &g_sd_models[*io_cnt];
    ai_mem_zero(e, sizeof(*e));
    e->path[k++] = drive;
    e->path[k++] = ':';
    e->path[k++] = '/';
    ai_str_copy(e->path + k, subdir, sizeof(e->path) - k);
    while (e->path[k]) k++;
    if (k + 2u < (unsigned)sizeof(e->path))
        e->path[k++] = '/';
    ai_str_copy(e->path + k, fname, sizeof(e->path) - k);
    ai_str_copy(e->name, fname, sizeof(e->name));
    e->log_drive = drive;
    e->is_tntfs  = 0u;
    e->is_fsys   = 1u;
    (*io_cnt)++;
}

static void ai_scan_drive_pub_fsys(char drive, int *io_cnt)
{
    static const char *const subdirs[2] = { "AI_MODELS", "ai_models" };
    static const char *const globs[2]   = { "*.*", "*" };
    int sc, gi;
    char pat[48];

    for (sc = 0; sc < 2 && *io_cnt < A7AI_MAX_SD_MODELS; sc++) {
        int matched = 0;
        for (gi = 0; gi < 2 && *io_cnt < A7AI_MAX_SD_MODELS; gi++) {
            unsigned p = 0u;
            int rc;
            pat[p++] = drive; pat[p++] = ':'; pat[p++] = '/';
            ai_str_copy(pat + p, subdirs[sc], sizeof(pat) - p);
            while (pat[p]) p++;
            pat[p++] = '/';
            ai_str_copy(pat + p, globs[gi], sizeof(pat) - p);
            ai_mem_zero(g_find_info, sizeof(g_find_info));
            rc = g_pub_fs_first(pat, 0x80u, g_find_info);
            if (rc != 0)
                continue;
            do {
                const char *fname = *(const char *const *)g_find_info;
                uint8_t fat_attr = g_find_info[38u];
                if (fname && a7r3_pm_readable(fname, 1u) &&
                    !(fat_attr & 0x18u) && fname[0] != '\0' && fname[0] != '.' &&
                    !(fname[0] == '.' && fname[1] == '_') &&
                    ai_ends_with_a7ai(fname)) {
                    ai_add_fsys_entry(drive, subdirs[sc], fname, io_cnt);
                    matched++;
                }
            } while (*io_cnt < A7AI_MAX_SD_MODELS && g_pub_fs_next(g_find_info) == 0);
            if (matched > 0)
                break;
        }
        if (matched > 0)
            break;
    }
}

static void ai_scan_sd_models(void)
{
    unsigned drives;
    int i, cnt = 0;

    /* 1. Primary path: public libInfraFsys.so Fsys_* API (FAT32 + exFAT, Slot 1 B: then Slot 2 A:) */
    ai_resolve_pub_fsys();
    if (g_pub_fs_first && g_pub_fs_next) {
        static const int prio[2] = { 1, 0 }; /* B: = Slot 1, A: = Slot 2 */
        int pi;
        drives = g_pub_fs_mounts ? (unsigned)g_pub_fs_mounts() : 0u;
        if (drives == 0u)
            drives = 0x3u;
        for (pi = 0; pi < 2 && cnt < A7AI_MAX_SD_MODELS; pi++) {
            int idx = prio[pi];
            if (drives & (1u << (unsigned)idx))
                ai_scan_drive_pub_fsys((char)('A' + idx), &cnt);
        }
        for (i = 2; i < 26 && cnt < A7AI_MAX_SD_MODELS; i++) {
            if (drives & (1u << (unsigned)i))
                ai_scan_drive_pub_fsys((char)('A' + i), &cnt);
        }
        if (cnt > 0) {
            ai_sort_sd_entries(cnt);
            g_sd_count = cnt;
            if (g_ai_sel_model >= A7AI_BUILTIN_CNT + cnt)
                g_ai_sel_model = 0;
            a7r3_dsb();
            a7r3_log_hex("A7R4_AI_SD_CNT=", (unsigned long)cnt);
            return;
        }
    }

    if (!g_fsys_mount_drives)
        ai_init_fsys();
    if (!g_fsys_mount_drives || !g_prfile_fsfirst || !g_prfile_fsnext) {
        g_sd_count = 0;
        return;
    }

    drives = g_fsys_mount_drives();
    for (i = 0; i < 26 && cnt < A7AI_MAX_SD_MODELS; i++) {
        void *drv = NULL;
        int mutex_id = 0;
        uint8_t fs_type = 0u;
        char drive = (char)('A' + i);
        if (!(drives & (1u << (unsigned)i)))
            continue;
        if (ai_acquire_drive(drive, &drv, &mutex_id, &fs_type) != 0)
            continue;
        if (!a7r3_pm_readable(drv, 0xec0u) ||
            !a7r3_bytes_eq((const char *)drv + 0xe1c, "/dev/mmc", 8u)) {
            g_fsys_unlock_dev(mutex_id);
            continue;
        }
        if (fs_type != 0x10u) {
            char pf_main = *((const char *)drv + 0x0a);
            char trial[3];
            int ti, ntrials = 0;
            if (pf_main < 'A' || pf_main > 'Z')
                pf_main = drive;
            trial[ntrials++] = pf_main;
            if (pf_main >= 'A' && pf_main < 'Z')
                trial[ntrials++] = (char)(pf_main + 1);
            if (drive != pf_main)
                trial[ntrials++] = drive;

            for (ti = 0; ti < ntrials && cnt < A7AI_MAX_SD_MODELS; ti++) {
                char L = trial[ti];
                char pat[24];
                int nent = 0, matched = 0, rc;
                pat[0] = L; pat[1] = ':'; pat[2] = '\\';
                ai_str_copy(pat + 3, "AI_MODELS\\*", sizeof(pat) - 3u);
                if (a7r3_pm_writable((uint8_t *)drv + 0x254, 1u))
                    ((uint8_t *)drv)[0x254] = 0u;
                ai_mem_zero(g_find_info, sizeof(g_find_info));
                rc = g_prfile_fsfirst(drv, pat, 0x80u, g_find_info);
                while (rc == 0 && nent < 64 && cnt < A7AI_MAX_SD_MODELS) {
                    const char *fname = *(const char *const *)g_find_info;
                    uint8_t fat_attr = g_find_info[0x26];
                    nent++;
                    if (fname && a7r3_pm_readable(fname, 1u) &&
                        !(fat_attr & 0x10u) && fname[0] != '.' &&
                        ai_ends_with_a7ai(fname)) {
                        const char *sname = NULL;
                        const char *sptr = (const char *)g_find_info + 0x4a2;
                        if (a7r3_pm_readable(sptr, 2u) && sptr[0] && sptr[0] != '.')
                            sname = sptr;
                        ai_add_sd_entry(L, drive, fname, sname, 0, &cnt);
                        matched++;
                    }
                    rc = g_prfile_fsnext(drv, g_find_info);
                }
                if (matched > 0)
                    break;
            }
        } else if (g_tntfs_opendir && g_tntfs_readdir && g_tntfs_closedir) {
            char dpath[24];
            void *dir;
            dpath[0] = drive; dpath[1] = ':'; dpath[2] = '\\';
            ai_str_copy(dpath + 3, "AI_MODELS", sizeof(dpath) - 3u);
            dir = g_tntfs_opendir(dpath);
            if (!dir) {
                ai_str_copy(dpath + 3, "ai_models", sizeof(dpath) - 3u);
                dir = g_tntfs_opendir(dpath);
            }
            if (dir) {
                while (cnt < A7AI_MAX_SD_MODELS) {
                    const uint8_t *ent = (const uint8_t *)g_tntfs_readdir(dir);
                    const char *fname;
                    if (!ent || !a7r3_pm_readable(ent, 0x14u))
                        break;
                    fname = (const char *)(ent + 0x13);
                    if (ent[0x12] != 4u && fname[0] && fname[0] != '.' && ai_ends_with_a7ai(fname))
                        ai_add_sd_entry(drive, drive, fname, NULL, 1, &cnt);
                }
                g_tntfs_closedir(dir);
            }
        }
        g_fsys_unlock_dev(mutex_id);
    }

    g_sd_count = cnt;
    if (g_ai_sel_model >= A7AI_BUILTIN_CNT + cnt)
        g_ai_sel_model = 0;
    a7r3_dsb();
    a7r3_log_hex("A7R4_AI_SD_CNT=", (unsigned long)cnt);
}

static int ai_load_sd_model(int sd_idx)
{
    const struct ai_sd_entry *e;
    void *drv = NULL;
    int mutex_id = 0;
    uint8_t fs_type = 0u;
    unsigned total = 0u;
    int rc;

    if (sd_idx < 0 || sd_idx >= g_sd_count)
        return -1;
    e = &g_sd_models[sd_idx];
    if (e->is_fsys) {
        int fh = -1;
        ai_resolve_pub_fsys();
        if (g_pub_fs_open && g_pub_fs_read && g_pub_fs_close &&
            g_pub_fs_open(e->path, &fh, 0u) == 0 && fh >= 0) {
            while (total < A7AI_MODEL_BUF_CAP) {
                uint32_t want = A7AI_MODEL_BUF_CAP - total;
                int got;
                if (want > 65536u) want = 65536u;
                got = g_pub_fs_read(fh, g_model_buf + total, want);
                if (got <= 0)
                    break;
                total += (unsigned)got;
            }
            (void)g_pub_fs_close(fh);
        }
        rc = ai_parse_model(g_model_buf, total);
        a7r3_log_hex("A7R4_AI_SD_LOAD=", ((unsigned long)(sd_idx & 0xff) << 16) | ((unsigned long)(rc & 0xffff)));
        return rc;
    }
    if (ai_acquire_drive(e->log_drive, &drv, &mutex_id, &fs_type) != 0)
        return -2;

    if (!e->is_tntfs && fs_type != 0x10u) {
        void *ctx = *(void *const *)((const uint8_t *)drv + 0x250);
        void *fp;
        if (!g_fsys_set_ctx || !g_pf2_fopen || !g_pf2_fread || !g_pf2_fclose) {
            g_fsys_unlock_dev(mutex_id);
            return -3;
        }
        g_fsys_set_ctx(ctx);
        fp = g_pf2_fopen(e->path, "r");
        if (!fp && e->spath[0])
            fp = g_pf2_fopen(e->spath, "r");
        if (fp) {
            while (total < A7AI_MODEL_BUF_CAP) {
                uint32_t got = g_pf2_fread(g_model_buf + total, 1u, A7AI_MODEL_BUF_CAP - total, fp);
                if (got == 0u) break;
                total += got;
            }
            g_pf2_fclose(fp);
        }
    } else if (g_tntfs_fopen && g_tntfs_fread && g_tntfs_fclose) {
        void *fp = g_tntfs_fopen(e->path, "rb");
        if (fp) {
            while (total < A7AI_MODEL_BUF_CAP) {
                int got = g_tntfs_fread(fp, g_model_buf + total, (int)(A7AI_MODEL_BUF_CAP - total));
                if (got <= 0) break;
                total += (unsigned)got;
            }
            g_tntfs_fclose(fp);
        }
    }
    g_fsys_unlock_dev(mutex_id);

    rc = ai_parse_model(g_model_buf, total);
    a7r3_log_hex("A7R4_AI_SD_LOAD=", ((unsigned long)(sd_idx & 0xff) << 16) | ((unsigned long)(rc & 0xffff)));
    return rc;
}

static void ai_load_selected_model(void)
{
    int sel = g_ai_sel_model;
    if (sel > 0 && sel - A7AI_BUILTIN_CNT < g_sd_count) {
        if (ai_load_sd_model(sel - A7AI_BUILTIN_CNT) == 0)
            return;
    }
    (void)ai_parse_model(g_a7r4_tiny_ai_builtin, A7R4_TINY_AI_BUILTIN_SIZE);
}

/* ---------- 输入主线程代跑：查询并触发索尼原生实时追踪 ---------- */

void a7r4_ai_main_tick(void)
{
    unsigned long b;
    int (*fn_get_trk)(void);
    void (*fn_do_trk)(int, int);
    int st;

    if (!g_trk_req)
        return;
    g_trk_req = 0;
    a7r3_dsb();

    b = a7r3_mod_base("/viewUnified2.so");
    if (!b) {
        g_trk_status = -1;
        g_trk_fired  = 0;
        a7r3_dsb();
        g_trk_done = 1;
        return;
    }

    fn_get_trk = (int (*)(void))(uintptr_t)(b + VU2_FN_GET_OBJ_TRK);
    fn_do_trk  = (void (*)(int, int))(uintptr_t)(b + VU2_FN_DO_TRK_ON);

    st = fn_get_trk();
    g_trk_status = st;
    g_trk_fired  = 0;
    if (g_trk_fire && st == 0) {
        fn_do_trk(g_trk_x, g_trk_y);
        g_trk_fired = 1;
    }
    a7r3_dsb();
    g_trk_done = 1;
}

int a7r4_ai_allow_osd_stamp(void)
{
    if (g_ai_mode == A7R4_AI_MODE_OFF || !g_ai_installed)
        return 0;
    if (a7r4_fb_rect_overlay_is_active())
        return 0;
    if (a7r3_menu_touch_menu_open() || a7r4_pbctx_in_pb())
        return 0;
    if (a7r4_fbr_is_running && a7r4_fbr_is_running())
        return 0;
    return 1;
}

/* ---------- SAHI 裁剪窗口计算辅助 ---------- */

static void ai_clamp_crop(int center_x, int center_y, unsigned cw, unsigned ch,
                          unsigned *out_x0, unsigned *out_y0)
{
    int x0 = center_x - (int)(cw >> 1);
    int y0 = center_y - (int)(ch >> 1);
    if (x0 < 0) x0 = 0;
    if (x0 + (int)cw > (int)LV_L0_W) x0 = (int)(LV_L0_W - cw);
    if (y0 < 0) y0 = 0;
    if (y0 + (int)ch > (int)LV_L0_H) y0 = (int)(LV_L0_H - ch);
    *out_x0 = (unsigned)x0 & ~1u; /* 对齐 UYVY 偶像素 */
    *out_y0 = (unsigned)y0;
}

/* ---------- 独立推理后台线程（含 SAHI 自适应双尺度巡航 + ROI 锁定） ---------- */

static void *ai_worker(void *arg)
{
    /* 智能双尺度 2x 巡天瓦片（覆盖中心 + 天空左右上 + 中下） */
    static const uint16_t k_auto_tiles[4][4] = {
        { 160u, 106u, 320u, 214u }, /* 画面正中 2x */
        {  48u,  24u, 320u, 214u }, /* 左上空域 2x */
        { 272u,  24u, 320u, 214u }, /* 右上空域 2x */
        { 160u, 180u, 320u, 214u }, /* 中下跑道 2x */
    };
    /* 远距强巡航 2.5x 瓦片（覆盖中心与四象限） */
    static const uint16_t k_zoom_tiles[5][4] = {
        { 192u, 128u, 256u, 170u }, /* 正中 2.5x */
        {  64u,  32u, 256u, 170u }, /* 左上 2.5x */
        { 320u,  32u, 256u, 170u }, /* 右上 2.5x */
        {  64u, 196u, 256u, 170u }, /* 左下 2.5x */
        { 320u, 196u, 256u, 170u }, /* 右下 2.5x */
    };

    unsigned last_reload = g_ai_reload_seq;
    unsigned last_rescan = g_ai_rescan_seq;
    int smooth_valid = 0, smooth_cls = 0;
    int sm_cx = 320, sm_cy = 240, sm_hw = 40, sm_hh = 36;
    int det_streak = 0, miss_streak = 0, stale_streak = 0;
    int box_visible = 0;
    int roi_active = 0;
    int roi_lx = 320, roi_ly = 213;
    int weak_pending = 0;
    int weak_lx = 320, weak_ly = 213;
    unsigned sahi_step = 0u;
    unsigned tile_idx = 0u;
    unsigned last_trk_ms = 0u;
    unsigned last_lv_try = 0u;

    (void)arg;
    g_ai_thread_running = 1;
    a7r3_dsb();

    /* 启动先加载内置模型，确保零延迟可用 */
    ai_load_selected_model();

    while (!g_ai_stop) {
        int mode, sahi;

        if (g_ai_rescan_seq != last_rescan) {
            last_rescan = g_ai_rescan_seq;
            ai_scan_sd_models();
            g_ai_rescan_done = last_rescan;
            a7r3_dsb();
        }
        if (g_ai_reload_seq != last_reload) {
            last_reload = g_ai_reload_seq;
            if (box_visible) {
                a7r4_fb_ai_box_hide();
                box_visible = 0;
            }
            smooth_valid = 0;
            det_streak = 0;
            roi_active = 0;
            weak_pending = 0;
            ai_load_selected_model();
        }

        mode = g_ai_mode;
        if (mode == A7R4_AI_MODE_OFF || !g_model_ready || !a7r4_ai_allow_osd_stamp()) {
            if (box_visible) {
                a7r4_fb_ai_box_hide();
                box_visible = 0;
            }
            if (g_lv_cnt > 0u)
                ai_lv_unmap_all();
            smooth_valid = 0;
            det_streak = 0;
            miss_streak = 0;
            stale_streak = 0;
            roi_active = 0;
            weak_pending = 0;
            g_ai_trk_locked = 0;
            a7r3_nanosleep_ms(70u);
            continue;
        }

        if (g_lv_cnt == 0u) {
            unsigned now = a7r3_now_ms();
            if ((unsigned)(now - last_lv_try) >= 400u) {
                last_lv_try = now;
                (void)ai_lv_discover_and_map();
            }
            a7r3_nanosleep_ms(80u);
            continue;
        }

        sahi = g_ai_sahi_mode;
        {
            unsigned t0 = a7r3_now_ms();
            unsigned gw = 0u, gh = 0u, dt;
            unsigned cx0 = 0u, cy0 = 0u, cw = LV_L0_W, ch = LV_L0_H;
            int is_crop = 0;
            const int8_t *logits;
            int cls = 0, conf = 0, cx = 0, cy = 0, hw = 0, hh = 0;
            int wconf = 0, wlx = 320, wly = 213;
            int found, changed = 0;

            /* 决策本帧采用全图还是 640x426 高清局部裁剪 */
            if (sahi != A7R4_AI_SAHI_OFF) {
                unsigned z_w = (sahi == A7R4_AI_SAHI_ZOOM) ? 256u : 320u;
                unsigned z_h = (sahi == A7R4_AI_SAHI_ZOOM) ? 170u : 214u;
                if (roi_active) {
                    /* 小目标锁定中：3 帧高清 ROI 追踪 + 1 帧全图保底 */
                    if ((sahi_step & 3u) != 3u) {
                        ai_clamp_crop(roi_lx, roi_ly, z_w, z_h, &cx0, &cy0);
                        cw = z_w; ch = z_h; is_crop = 1;
                    }
                } else if (weak_pending) {
                    /* 上一帧全图发现弱候选：立即局部 2x/2.5x 高清复核 */
                    ai_clamp_crop(weak_lx, weak_ly, z_w, z_h, &cx0, &cy0);
                    cw = z_w; ch = z_h; is_crop = 1;
                    weak_pending = 0;
                } else if (!smooth_valid && (sahi == A7R4_AI_SAHI_ZOOM ? ((sahi_step & 1u) == 1u) : ((sahi_step & 3u) == 3u))) {
                    /* 空白空域巡检：AUTO 每 4 帧插入 1 帧高清巡天（全图响应极快）；ZOOM 隔帧巡检 */
                    if (sahi == A7R4_AI_SAHI_ZOOM) {
                        unsigned ti = tile_idx;
                        tile_idx = (tile_idx + 1u >= 5u) ? 0u : (tile_idx + 1u);
                        cx0 = k_zoom_tiles[ti][0]; cy0 = k_zoom_tiles[ti][1];
                        cw  = k_zoom_tiles[ti][2]; ch  = k_zoom_tiles[ti][3];
                    } else {
                        unsigned ti = tile_idx & 3u;
                        tile_idx++;
                        cx0 = k_auto_tiles[ti][0]; cy0 = k_auto_tiles[ti][1];
                        cw  = k_auto_tiles[ti][2]; ch  = k_auto_tiles[ti][3];
                    }
                    is_crop = 1;
                }
                sahi_step++;
            } else {
                roi_active = 0;
                weak_pending = 0;
            }

            if (ai_capture_crop(g_act_a, cx0, cy0, cw, ch, &changed) != 0) {
                a7r3_nanosleep_ms(50u);
                continue;
            }
            if (!changed) {
                stale_streak++;
                if (stale_streak >= 25) {
                    stale_streak = 0;
                    ai_lv_unmap_all();
                    continue;
                }
            } else {
                stale_streak = 0;
            }

            logits = ai_infer_network(&gw, &gh);
            found = ai_decode_heatmap(logits, gw, gh, g_cur_hdr.num_classes,
                                      g_ai_target_cls, ai_sens_thresh(g_ai_sens),
                                      cx0, cy0, cw, ch,
                                      &cls, &conf, &cx, &cy, &hw, &hh,
                                      &wconf, &wlx, &wly);
            dt = (unsigned)(a7r3_now_ms() - t0);
            g_ai_last_ms = dt;
            g_ai_frames++;
            if (g_ai_frames == 1u || (g_ai_frames & 0x7fu) == 0u) {
                a7r3_log_hex("A7R4_AI_PERF=",
                             ((unsigned long)(dt & 0xffffu) << 16) |
                             ((unsigned long)(cls & 0xff) << 8) |
                             ((unsigned long)(conf & 0xff)));
            }

            if (found) {
                miss_streak = 0;
                if (smooth_valid && smooth_cls == cls) {
                    sm_cx = (sm_cx * 3 + cx * 5) >> 3;
                    sm_cy = (sm_cy * 3 + cy * 5) >> 3;
                    sm_hw = (sm_hw * 3 + hw * 5) >> 3;
                    sm_hh = (sm_hh * 3 + hh * 5) >> 3;
                    det_streak++;
                } else {
                    sm_cx = cx; sm_cy = cy; sm_hw = hw; sm_hh = hh;
                    smooth_cls = cls;
                    smooth_valid = 1;
                    det_streak = 1;
                }
                g_ai_last_cls  = cls;
                g_ai_last_conf = conf;

                /* 小目标自动粘性进入 2x/2.5x 高清 ROI 追踪；大目标回归全图 */
                if (sahi != A7R4_AI_SAHI_OFF && (is_crop || (sm_hw < 48 && sm_hh < 36))) {
                    roi_active = 1;
                    roi_lx = sm_cx;
                    roi_ly = (sm_cy >= 27) ? (sm_cy - 27) : 0;
                } else {
                    roi_active = 0;
                }

                /* 模式 2：自动联动索尼原生实时追焦（高置信首帧或连续 2 帧即触发） */
                if (mode == A7R4_AI_MODE_TRACK &&
                    (det_streak >= TRK_STREAK_NEED || conf >= ai_sens_thresh(g_ai_sens) + 14)) {
                    unsigned now = a7r3_now_ms();
                    if ((unsigned)(now - last_trk_ms) >= TRK_COOLDOWN_MS && !g_trk_req) {
                        int wait_i;
                        g_trk_x    = sm_cx;
                        g_trk_y    = sm_cy;
                        g_trk_fire = 1;
                        g_trk_done = 0;
                        a7r3_dsb();
                        g_trk_req  = 1;
                        a7r3_dsb();
                        for (wait_i = 0; wait_i < 60 && !g_trk_done && !g_ai_stop; wait_i++)
                            a7r3_nanosleep_ms(2u);
                        if (g_trk_done) {
                            g_ai_trk_locked = (g_trk_status != 0 || g_trk_fired) ? 1 : 0;
                            if (g_trk_fired) {
                                last_trk_ms = now;
                                a7r3_log_hex("A7R4_AI_TRK_FIRE=",
                                             ((unsigned long)(sm_cx & 0xfff) << 12) |
                                             ((unsigned long)(sm_cy & 0xfff)));
                            }
                        } else {
                            g_trk_req = 0;
                        }
                    }
                } else {
                    g_ai_trk_locked = 0;
                }

                if ((det_streak >= 2 || conf >= ai_sens_thresh(g_ai_sens) + 8) &&
                    a7r4_ai_allow_osd_stamp()) {
                    a7r4_fb_ai_box_show(sm_cx, sm_cy, sm_hw, sm_hh,
                                        ai_class_badge_id(cls), conf, g_ai_trk_locked);
                    box_visible = 1;
                }
            } else {
                /* ROI 小目标锁定期间的每 4 帧全图保底检查若未见小目标，不丢锁 */
                if (roi_active && !is_crop) {
                    /* 保持当前平滑框与 roi_active，等待下一帧高清 ROI 判定 */
                } else {
                    if (!is_crop && sahi != A7R4_AI_SAHI_OFF && wconf >= SAHI_WEAK_THRESH) {
                        weak_pending = 1;
                        weak_lx = wlx;
                        weak_ly = wly;
                    }
                    det_streak = 0;
                    g_ai_last_cls  = 0;
                    g_ai_last_conf = 0;
                    g_ai_trk_locked = 0;
                    if (box_visible || roi_active) {
                        miss_streak++;
                        if (miss_streak >= OSD_HIDE_MISSES) {
                            if (box_visible) {
                                a7r4_fb_ai_box_hide();
                                box_visible = 0;
                            }
                            smooth_valid = 0;
                            roi_active = 0;
                        }
                    }
                }
            }
        }

        /* 留出轻微 CPU 呼吸间隙（5ms），兼顾极速响应与主界面流畅 */
        a7r3_nanosleep_ms(5u);
    }

    if (box_visible)
        a7r4_fb_ai_box_hide();
    ai_mt_shutdown();
    ai_lv_unmap_all();
    g_ai_thread_running = 0;
    a7r3_dsb();
    return NULL;
}

/* ---------- 公共生命周期与菜单访问接口 ---------- */

int a7r4_ai_install(void)
{
    unsigned long tid = 0UL;
    int (*volatile pcreate)(unsigned long *, const void *,
                            void *(*)(void *), void *) = pthread_create;
    if (g_ai_installed)
        return 0;
    g_ai_stop = 0;
    g_ai_installed = 1;
    ai_init_fsys();
    if (pcreate)
        (void)pcreate(&tid, NULL, ai_worker, NULL);
    a7r3_log_hex("A7R4_AI_INSTALLED=", 1UL);
    return 0;
}

void a7r4_ai_remove(void)
{
    int spin;
    if (!g_ai_installed)
        return;
    g_ai_mode = A7R4_AI_MODE_OFF;
    g_ai_stop = 1;
    g_trk_req = 0;
    a7r3_dsb();
    for (spin = 0; spin < 100 && g_ai_thread_running; spin++)
        a7r3_nanosleep_ms(10u);
    ai_mt_shutdown();
    a7r4_fb_ai_box_hide();
    ai_lv_unmap_all();
    g_ai_installed = 0;
    a7r3_log_str("A7R4_AI_REMOVED\n");
}

int a7r4_ai_get_mode(void)
{
    int v = g_ai_mode;
    if (v < 0 || v >= A7R4_AI_MODE_COUNT)
        v = A7R4_AI_MODE_OFF;
    return v;
}

void a7r4_ai_set_mode(int mode)
{
    if (mode < 0 || mode >= A7R4_AI_MODE_COUNT)
        mode = A7R4_AI_MODE_OFF;
    g_ai_mode = mode;
    a7r3_dsb();
    if (mode == A7R4_AI_MODE_OFF)
        a7r4_fb_ai_box_hide();
    a7r3_log_hex("A7R4_AI_SET_MODE=", (unsigned long)mode);
}

int a7r4_ai_get_target_cls(void)
{
    int v = g_ai_target_cls;
    int cnt = a7r4_ai_target_cls_count();
    if (v < 0 || v >= cnt)
        v = 0;
    return v;
}

void a7r4_ai_set_target_cls(int cls)
{
    int cnt = a7r4_ai_target_cls_count();
    if (cls < 0 || cls >= cnt)
        cls = 0;
    g_ai_target_cls = cls;
    a7r3_dsb();
    a7r3_log_hex("A7R4_AI_SET_CLS=", (unsigned long)cls);
}

int a7r4_ai_target_cls_count(void)
{
    if (!g_model_ready || g_cur_hdr.num_classes < 2u)
        return 2;
    return (int)g_cur_hdr.num_classes;
}

const char *a7r4_ai_target_cls_label(int idx)
{
    if (idx == 0)
        return "全部目标";
    if (g_model_ready && idx >= 1 && idx < (int)g_cur_hdr.num_classes &&
        g_cur_hdr.class_names[idx][0])
        return g_cur_hdr.class_names[idx];
    if (idx == 1) return "飞机";
    if (idx == 2) return "鸟类";
    if (idx == 3) return "汽车";
    return "目标";
}

int a7r4_ai_get_sens(void)
{
    int v = g_ai_sens;
    if (v < 0 || v >= A7R4_AI_SENS_COUNT)
        v = A7R4_AI_SENS_MID;
    return v;
}

void a7r4_ai_set_sens(int sens)
{
    if (sens < 0 || sens >= A7R4_AI_SENS_COUNT)
        sens = A7R4_AI_SENS_MID;
    g_ai_sens = sens;
    a7r3_dsb();
    a7r3_log_hex("A7R4_AI_SET_SENS=", (unsigned long)sens);
}

int a7r4_ai_get_sahi_mode(void)
{
    int v = g_ai_sahi_mode;
    if (v < 0 || v >= A7R4_AI_SAHI_COUNT)
        v = A7R4_AI_SAHI_AUTO;
    return v;
}

void a7r4_ai_set_sahi_mode(int sahi)
{
    if (sahi < 0 || sahi >= A7R4_AI_SAHI_COUNT)
        sahi = A7R4_AI_SAHI_AUTO;
    g_ai_sahi_mode = sahi;
    a7r3_dsb();
    a7r3_log_hex("A7R4_AI_SET_SAHI=", (unsigned long)sahi);
}

const char *a7r4_ai_sahi_label(int sahi)
{
    if (sahi == A7R4_AI_SAHI_OFF)
        return "仅全图 (极速)";
    if (sahi == A7R4_AI_SAHI_ZOOM)
        return "远距强巡航 (2.5x)";
    return "智能双尺度 (推荐)";
}

int a7r4_ai_get_selected_model(void)
{
    int v = g_ai_sel_model;
    int cnt = a7r4_ai_model_count();
    if (v < 0 || v >= cnt)
        v = 0;
    return v;
}

void a7r4_ai_select_model(int idx)
{
    int cnt = a7r4_ai_model_count();
    if (idx < 0 || idx >= cnt)
        idx = 0;
    g_ai_sel_model = idx;
    g_ai_reload_seq++;
    a7r3_dsb();
    a7r3_log_hex("A7R4_AI_SET_MODEL=", (unsigned long)idx);
}

int a7r4_ai_model_count(void)
{
    return A7AI_BUILTIN_CNT + g_sd_count;
}

int a7r4_ai_sd_model_count(void)
{
    return g_sd_count;
}

const char *a7r4_ai_model_name(int idx)
{
    if (idx == 0) {
        if (g_builtin_label[0] == '\0' && A7R4_TINY_AI_BUILTIN_SIZE >= sizeof(struct a7ai_header)) {
            struct a7ai_header bh;
            unsigned k;
            ai_mem_copy(&bh, g_a7r4_tiny_ai_builtin, sizeof(bh));
            bh.model_name[23] = '\0';
            ai_str_copy(g_builtin_label, "内置: ", sizeof(g_builtin_label));
            k = 0u;
            while (g_builtin_label[k]) k++;
            ai_str_copy(g_builtin_label + k, bh.model_name[0] ? bh.model_name : "AI模型",
                        sizeof(g_builtin_label) - k);
        }
        return g_builtin_label[0] ? g_builtin_label : "内置: 飞机专精v3";
    }
    if (idx >= A7AI_BUILTIN_CNT && idx < A7AI_BUILTIN_CNT + g_sd_count)
        return g_sd_models[idx - A7AI_BUILTIN_CNT].name;
    if (idx == A7AI_BUILTIN_CNT && g_sd_count == 0)
        return "SD卡暂无.a7ai (点击刷新)";
    return "";
}

int a7r4_ai_rescan_sd_sync(void)
{
    unsigned target;
    int spin;
    if (!g_ai_thread_running) {
        ai_scan_sd_models();
        return g_sd_count;
    }
    target = g_ai_rescan_seq + 1u;
    g_ai_rescan_seq = target;
    a7r3_dsb();
    for (spin = 0; spin < 200; spin++) {
        a7r3_dsb();
        if ((int)(g_ai_rescan_done - target) >= 0 || !g_ai_thread_running)
            break;
        a7r3_nanosleep_ms(10u);
    }
    return g_sd_count;
}

const char *a7r4_ai_mode_label(int mode)
{
    if (mode == A7R4_AI_MODE_OSD)
        return "仅框选显示";
    if (mode == A7R4_AI_MODE_TRACK)
        return "框选 + 自动追焦";
    return "关闭";
}

const char *a7r4_ai_sens_label(int sens)
{
    if (sens == A7R4_AI_SENS_LOW)
        return "严格 (防误报)";
    if (sens == A7R4_AI_SENS_HIGH)
        return "灵敏 (高召回)";
    return "标准";
}

unsigned a7r4_ai_last_inf_ms(void)  { return g_ai_last_ms; }
int      a7r4_ai_last_det_cls(void) { return g_ai_last_cls; }
int      a7r4_ai_last_det_conf(void){ return g_ai_last_conf; }
unsigned a7r4_ai_frames_run(void)   { return g_ai_frames; }

void a7r4_ai_reset(void)
{
    g_ai_mode       = A7R4_AI_MODE_OFF;
    g_ai_target_cls = 0;
    g_ai_sens       = A7R4_AI_SENS_MID;
    g_ai_sahi_mode  = A7R4_AI_SAHI_AUTO;
    g_ai_sel_model  = 0;
    g_ai_reload_seq++;
    a7r3_dsb();
    a7r4_fb_ai_box_hide();
}
