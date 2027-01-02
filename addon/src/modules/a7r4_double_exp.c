/* a7r4_double_exp.c — 双重曝光（路线A：机内 JPEG 合成）状态机 + SD 扫描 + 合成调度。
 *
 * 流程：菜单点「开始」→ 等 5s（用户按 MENU 回到拍摄界面）→ 远程 S1/S2 连拍 N 张
 *   → 每张等新 DSC*.JPG 落盘 → N 张齐后调 a7r4_de_compose 流式合成
 *   → 先写临时文件 DE_TMP.JPG（带最后一张的 EXIF），成功后 rename 覆盖最后一张。
 */
#include "a7r4_double_exp.h"
#include "a7r4_de_core.h"
#include "a7r4_de_ghost.h"
#include "a7r4_fb.h"
#include "a7r4_de_fs.h"
#include "a7r3_sys.h"
#include "a7r3_input.h"
#include "a7r3_pb_focus.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* 事件日志：同时写 /tmp_bt 日志 + /mnt/A7DE.TXT + SD:\A7DE.TXT（卡死重启后可查） */
static void de_jlog_kv(const char *tag, unsigned long v)
{
    char buf[72];
    char tmp[16];
    int n = 0, t = 0;
    while (tag[n] && n < 34)
        buf[n] = tag[n], n++;
    buf[n++] = '0'; buf[n++] = 'x';
    if (!v)
        tmp[t++] = '0';
    while (v) {
        unsigned d = (unsigned)(v & 15u);
        tmp[t++] = (char)(d < 10u ? ('0' + d) : ('A' + d - 10u));
        v >>= 4;
    }
    while (t > 0 && n < 68)
        buf[n++] = tmp[--t];
    buf[n++] = '\n';
    buf[n] = '\0';
    a7r4_de_fs_jrn(buf);
}

#define DE_KEY_S1          0x1a00000eu
#define DE_KEY_S2          0x1a00000fu

#define DE_ARM_MS          5000u
#define DE_S1_HOLD_MS      120u
#define DE_S2_HOLD_MS      200u
#define DE_AFTER_SHOT_MS   3000u
#define DE_FILE_WAIT_MAX   30000u
#define DE_COMPOSE_SETTLE  800u
#define DE_POLL_MS         400u

#define DE_MAX_NEW         8
#define DE_PATH_LEN        A7R4_DE_FS_PATH_MAX

typedef a7r4_de_ent_t de_file_t;

static volatile int g_de_mode  = A7R4_DE_MODE_SCREEN;
static volatile int g_de_count = A7R4_DE_IMG_DEFAULT;
static volatile int g_de_ghost_sel = 3;   /* 0=关闭 1=25% 2=40% 3=60%（默认 60%） */
static volatile int g_de_sw_mode = A7R4_DE_SW_OFF; /* 0=关闭 1=单次 2=连续（默认关闭） */
static volatile int g_de_stop_pending;
static int de_ghost_diag_logged;
static char de_ghost_retry_path[DE_PATH_LEN];
static int de_ghost_retry_n;
static unsigned de_ghost_retry_ms;
static unsigned de_ghost_refresh_ms;
static volatile int g_de_running;
static volatile int g_de_done;
static volatile int g_de_fail;       /* 0=无 1=超时未出新照片 2=合成失败 3=rename失败 */
static volatile int g_de_prog;       /* 0..1000 */
static volatile int g_de_ok;         /* 最近一次合成成功 */

/* v49: 合成图补零到原图大小，让 AVF_INFO 数据库记录的文件大小校验通过 */
static int g_de_pad_fd = -1;
static unsigned long g_de_pad_target;
static unsigned char g_de_zero[16384];

enum {
    DE_ST_IDLE = 0,
    DE_ST_ARM,
    DE_ST_S1_DOWN,
    DE_ST_S2_DOWN,
    DE_ST_RELEASE,
    DE_ST_WAIT_FILE,
    DE_ST_COMPOSE
};
static int de_st;
static unsigned de_t0;
static unsigned de_t_poll;
static int g_de_base_max;
static de_file_t g_de_new[DE_MAX_NEW];
static int g_de_new_cnt;
static int g_de_last_log_prog;
static int de_pend_num;
static long de_pend_size;
static int de_pend_stable;
static unsigned de_first_seen_ms;
static int de_need_base;        /* 开始时 SD 未挂载，等 DCIM 出现后再建基线 */
static unsigned de_dbg_last_ms;
static int de_dbg_last_tuple;
static unsigned de_dbg_wait_ms;
static int de_dbg_last_raw;
static int de_pb_paused;
static int de_sd_lost_logged;
static unsigned de_sd_fail_since;

static void de_strcpy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!cap)
        return;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void de_strcat(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    while (dst[i] && i + 1 < cap) i++;
    while (*src && i + 1 < cap) dst[i++] = *src++;
    dst[i] = '\0';
}

/* ---------------- 目录扫描（走固件 FSYS API） ---------------- */

/* 扫描 SD 卡 DCIM（实现见 a7r4_de_fs.c）。
 * build_base=1：记录每个 DCIM 子目录的最大编号作为基线；
 * build_base=0：收集编号大于各自基线的 JPG 到 out。 */
static int de_scan_dcim(int build_base, de_file_t *out, int cap, int *out_cnt, int *out_max)
{
    int rc = a7r4_de_fs_scan(build_base, out, cap, out_cnt, out_max);
    if (rc != 0) {
        if (out_cnt) *out_cnt = 0;
        if (out_max) *out_max = 0;
    }
    return rc;
}

/* ---------------- I/O 回调（给引擎用） ---------------- */

static long de_io_read(void *ctx, int fd, void *buf, long n)
{
    (void)ctx;
    return a7r4_de_fs_read(fd, buf, n);
}

static int de_io_open_rd(void *ctx, const char *path)
{
    (void)ctx;
    return a7r4_de_fs_open_rd(path);
}

static int de_io_open_wr(void *ctx, const char *path, int flags)
{
    int fd;
    (void)ctx;
    (void)flags;
    fd = a7r4_de_fs_open_wr(path);
    if (fd >= 0 && g_de_pad_target != 0)
        g_de_pad_fd = fd;
    return fd;
}

static int de_io_close(void *ctx, int fd)
{
    (void)ctx;
    if (fd >= 0 && fd == g_de_pad_fd) {
        long cur = a7r4_de_fs_written(fd);
        unsigned long tgt = g_de_pad_target;
        de_jlog_kv("A7R4_DE_PAD_CUR=", (unsigned long)cur);
        de_jlog_kv("A7R4_DE_PAD_TGT=", tgt);
        if (cur >= 0 && (unsigned long)cur < tgt) {
            unsigned long left = tgt - (unsigned long)cur;
            int ok = 1;
            while (left > 0) {
                long chunk = left > (unsigned long)sizeof(g_de_zero)
                                 ? (long)sizeof(g_de_zero) : (long)left;
                long w = a7r4_de_fs_write(fd, g_de_zero, chunk);
                if (w != chunk) { ok = 0; break; }
                left -= (unsigned long)w;
            }
            de_jlog_kv("A7R4_DE_PAD_RC=", (unsigned long)(ok ? 0 : 1));
        }
        g_de_pad_fd = -1;
    }
    return a7r4_de_fs_close(fd);
}

static long de_io_write(void *ctx, int fd, const void *buf, long n)
{
    (void)ctx;
    return a7r4_de_fs_write(fd, buf, n);
}

static void de_trace_cb(void *ctx, const char *tag, long v)
{
    char k[48];
    int i = 0;
    (void)ctx;
    while (tag && tag[0] && *tag && i < 40) {
        k[i++] = *tag++;
    }
    k[i++] = '=';
    k[i] = '\0';
    de_jlog_kv(k, (unsigned long)v);
}

static void de_io_idle(void *ctx)
{
    (void)ctx;
    a7r3_nanosleep_ms(2u);   /* 每 MCU 行让出 2ms，相机 UI 不退化成死机 */
}

static const a7r4_de_io_t g_de_io = {
    NULL, de_io_read, de_io_open_rd, de_io_open_wr, de_io_close, de_io_write,
    de_trace_cb, de_io_idle
};

static unsigned g_de_comp_t0;

static char *de_put_hex(char *p, unsigned long v)
{
    char t[16];
    int n = 0;
    *p++ = '0'; *p++ = 'x';
    if (!v)
        t[n++] = '0';
    while (v) {
        unsigned d = (unsigned)(v & 15u);
        t[n++] = (char)(d < 10u ? ('0' + d) : ('A' + d - 10u));
        v >>= 4;
    }
    while (n > 0)
        *p++ = t[--n];
    return p;
}

static void de_progress(void *ctx, int stage, int permille)
{
    int v = (stage == 1) ? 1000 : permille;
    (void)ctx;
    g_de_prog = v;
    /* 每 5% 打一条综合进度（耗时 + IO 计数），减少 SD 日志改写次数 */
    if (v - g_de_last_log_prog >= 250 || stage == 1) {
        char line[160];
        char *p = line;
        const char *t1 = "A7R4_DE_PG=";
        const char *t2 = " T=";
        const char *t3 = " RD=";
        const char *t4 = " RB=";
        const char *t5 = " WR=";
        const char *t6 = " WB=";
        const char *t7 = " LK=";
        while (*t1) *p++ = *t1++;
        p = de_put_hex(p, (unsigned long)v);
        while (*t2) *p++ = *t2++;
        p = de_put_hex(p, (unsigned long)(a7r3_now_ms() - g_de_comp_t0));
        while (*t3) *p++ = *t3++;
        p = de_put_hex(p, a7r4_de_fs_rd_calls);
        while (*t4) *p++ = *t4++;
        p = de_put_hex(p, a7r4_de_fs_rd_bytes >> 10);
        while (*t5) *p++ = *t5++;
        p = de_put_hex(p, a7r4_de_fs_wr_calls);
        while (*t6) *p++ = *t6++;
        p = de_put_hex(p, a7r4_de_fs_wr_bytes >> 10);
        while (*t7) *p++ = *t7++;
        p = de_put_hex(p, a7r4_de_fs_locks);
        *p++ = '\n';
        *p = '\0';
        g_de_last_log_prog = v;
        a7r4_de_fs_jrn(line);
    }
}


/* ---------------- v50: Sony 回看封装（XMP + MPF + 1616x1080 预览 + 补零） ---------------- */

static int de_fs_read_full(int fd, void *buf, long n)
{
    unsigned char *p = (unsigned char *)buf;
    long got = 0;
    while (got < n) {
        long r = a7r4_de_fs_read(fd, p + got, n - got);
        if (r <= 0)
            return -1;
        got += r;
    }
    return 0;
}

static int de_fs_skip(int fd, long n)
{
    unsigned char t[128];
    while (n > 0) {
        long chunk = n > (long)sizeof(t) ? (long)sizeof(t) : n;
        if (de_fs_read_full(fd, t, chunk) != 0)
            return -1;
        n -= chunk;
    }
    return 0;
}

static int de_fs_write_all(int fd, const void *buf, long n)
{
    const unsigned char *p = (const unsigned char *)buf;
    long sent = 0;
    while (sent < n) {
        long w = a7r4_de_fs_write(fd, p + sent, n - sent);
        if (w <= 0)
            return -1;
        sent += w;
    }
    return 0;
}

static int de_fs_copy(int rfd, int wfd, unsigned long n)
{
    static unsigned char cbuf[32768];
    while (n > 0) {
        long chunk = n > (unsigned long)sizeof(cbuf) ? (long)sizeof(cbuf) : (long)n;
        if (de_fs_read_full(rfd, cbuf, chunk) != 0)
            return -1;
        if (de_fs_write_all(wfd, cbuf, chunk) != 0)
            return -1;
        n -= (unsigned long)chunk;
    }
    return 0;
}

/* 从原图 last 里读取 XMP APP1（整段）和 MPF APP2（payload，含 "MPF\0"） */
static int de_load_sony_aux(const char *path, unsigned char **xmp_out, long *xmp_len_out,
                            unsigned char **mpf_out, long *mpf_len_out)
{
    int fd, guard;
    unsigned char b, m[2], lb[2];
    unsigned char *xmp = NULL, *mpf = NULL;
    long xmp_len = 0, mpf_len = 0;

    *xmp_out = NULL; *xmp_len_out = 0;
    *mpf_out = NULL; *mpf_len_out = 0;
    fd = a7r4_de_fs_open_rd(path);
    if (fd < 0)
        return -1;
    if (de_fs_read_full(fd, m, 2) != 0 || m[0] != 0xff || m[1] != 0xd8)
        goto fail;
    for (guard = 0; guard < 32; guard++) {
        long seglen, payload;
        if (de_fs_read_full(fd, &b, 1) != 0 || b != 0xff)
            goto fail;
        do {
            if (de_fs_read_full(fd, &b, 1) != 0)
                goto fail;
        } while (b == 0xff);
        if (b == 0xda || b == 0xd9)
            break;
        if ((b >= 0xd0 && b <= 0xd7) || b == 0x01)
            continue;
        if (de_fs_read_full(fd, lb, 2) != 0)
            goto fail;
        seglen = ((long)lb[0] << 8) | (long)lb[1];
        if (seglen < 2)
            goto fail;
        payload = seglen - 2;
        if (b == 0xe1 && !xmp && payload >= 28) {
            unsigned char *pb = (unsigned char *)malloc((size_t)payload);
            if (!pb)
                goto fail;
            if (de_fs_read_full(fd, pb, payload) != 0) { free(pb); goto fail; }
            if (memcmp(pb, "http://ns.adobe.com/xap/1.0/", 28) == 0) {
                unsigned char *seg = (unsigned char *)malloc((size_t)payload + 4);
                if (!seg) { free(pb); goto fail; }
                seg[0] = 0xff; seg[1] = 0xe1; seg[2] = lb[0]; seg[3] = lb[1];
                memcpy(seg + 4, pb, (size_t)payload);
                xmp = seg;
                xmp_len = payload + 4;
            }
            free(pb);
        } else if (b == 0xe2 && !mpf && payload >= 4) {
            unsigned char *pb = (unsigned char *)malloc((size_t)payload);
            if (!pb)
                goto fail;
            if (de_fs_read_full(fd, pb, payload) != 0) { free(pb); goto fail; }
            if (pb[0] == 'M' && pb[1] == 'P' && pb[2] == 'F' && pb[3] == 0) {
                mpf = pb;
                mpf_len = payload;
            } else {
                free(pb);
            }
        } else {
            if (de_fs_skip(fd, payload) != 0)
                goto fail;
        }
        if (xmp && mpf)
            break;
    }
    (void)a7r4_de_fs_close(fd);
    *xmp_out = xmp; *xmp_len_out = xmp_len;
    *mpf_out = mpf; *mpf_len_out = mpf_len;
    return 0;

fail:
    (void)a7r4_de_fs_close(fd);
    if (xmp) free(xmp);
    if (mpf) free(mpf);
    return -1;
}

static int de_get_exif_total(const char *main_path, long *out_total)
{
    int fd;
    unsigned char h[6];
    long seglen;
    *out_total = 0;
    fd = a7r4_de_fs_open_rd(main_path);
    if (fd < 0)
        return -1;
    if (de_fs_read_full(fd, h, 6) != 0 || h[0] != 0xff || h[1] != 0xd8 ||
        h[2] != 0xff || h[3] != 0xe1) {
        (void)a7r4_de_fs_close(fd);
        return -1;
    }
    (void)a7r4_de_fs_close(fd);
    seglen = ((long)h[4] << 8) | (long)h[5];
    if (seglen < 8)
        return -1;
    *out_total = seglen + 2;
    return 0;
}

static void de_put_le32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static void de_put_le16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
}

/* 生成最终 Sony 封装文件 DE_FIN.JPG：SOI+EXIF+XMP+MPF+主体+预览+补零到 target。
 * 若预览或 XMP/MPF 获取失败，则退化为 SOI+EXIF+主体+补零。 */
static int de_finalize_sony(const char *main_path, const char *last_path,
                            const char *fin_path, unsigned long target)
{
    unsigned long main_total = a7r4_de_core_out_bytes;
    long exif_total = 0, body_len = 0;
    unsigned char *xmp = NULL, *mpf = NULL, *prev = NULL;
    long xmp_len = 0, mpf_len = 0, prev_len = 0;
    int use_wrap = 0, rfd = -1, wfd = -1, ret = -1;
    unsigned long wr = 0;
    unsigned long preview_abs = 0;

    if (de_get_exif_total(main_path, &exif_total) != 0)
        goto done;
    if ((unsigned long)(2 + exif_total) >= main_total)
        goto done;
    body_len = (long)(main_total - (unsigned long)(2 + exif_total));

    (void)de_load_sony_aux(last_path, &xmp, &xmp_len, &mpf, &mpf_len);
    {
        int prc = a7r4_de_make_preview(&g_de_io, main_path, &prev, &prev_len);
        de_jlog_kv("A7R4_DE_PREV=", (unsigned long)(long)prc);
        de_jlog_kv("A7R4_DE_PREV_LEN=", (unsigned long)prev_len);
    }
    if (prev && prev_len > 0 && xmp && xmp_len > 0 && mpf && mpf_len >= 86)
        use_wrap = 1;
    if (use_wrap) {
        unsigned long mpf_total = (unsigned long)mpf_len + 4;
        unsigned long tiff_abs = (unsigned long)(2 + exif_total) + (unsigned long)xmp_len + 8;
        preview_abs = (unsigned long)(2 + exif_total) + (unsigned long)xmp_len +
                      mpf_total + (unsigned long)body_len;
        /* MPF payload = "MPF\0" + TIFF；条目位于 payload 偏移 54 / 70 */
        de_put_le32(mpf + 58, preview_abs);
        de_put_le32(mpf + 62, 0);
        de_put_le16(mpf + 66, 2);
        de_put_le32(mpf + 74, (unsigned long)prev_len);
        de_put_le32(mpf + 78, preview_abs - tiff_abs);
        de_put_le16(mpf + 82, 0);
    }
    de_jlog_kv("A7R4_DE_FIN_WRAP=", (unsigned long)use_wrap);
    de_jlog_kv("A7R4_DE_FIN_MT=", main_total);
    de_jlog_kv("A7R4_DE_FIN_BODY=", (unsigned long)body_len);

    rfd = a7r4_de_fs_open_rd(main_path);
    if (rfd < 0)
        goto done;
    wfd = a7r4_de_fs_open_wr(fin_path);
    if (wfd < 0)
        goto done;

    {
        unsigned char soi[2];
        soi[0] = 0xff; soi[1] = 0xd8;
        if (de_fs_write_all(wfd, soi, 2) != 0) goto done;
        wr += 2;
    }
    {
        unsigned char skip2[2];
        if (de_fs_read_full(rfd, skip2, 2) != 0) goto done; /* 跳过主图 SOI */
    }
    if (de_fs_copy(rfd, wfd, (unsigned long)exif_total) != 0) goto done;
    wr += (unsigned long)exif_total;

    if (use_wrap) {
        unsigned char mhdr[4];
        if (de_fs_write_all(wfd, xmp, xmp_len) != 0) goto done;
        wr += (unsigned long)xmp_len;
        mhdr[0] = 0xff; mhdr[1] = 0xe2;
        mhdr[2] = (unsigned char)(((mpf_len + 2) >> 8) & 0xff);
        mhdr[3] = (unsigned char)((mpf_len + 2) & 0xff);
        if (de_fs_write_all(wfd, mhdr, 4) != 0) goto done;
        if (de_fs_write_all(wfd, mpf, mpf_len) != 0) goto done;
        wr += (unsigned long)mpf_len + 4;
    }

    if (de_fs_copy(rfd, wfd, (unsigned long)body_len) != 0) goto done;
    wr += (unsigned long)body_len;

    if (use_wrap) {
        if (de_fs_write_all(wfd, prev, prev_len) != 0) goto done;
        wr += (unsigned long)prev_len;
    }
    if (wr < target) {
        unsigned long left = target - wr;
        while (left > 0) {
            long chunk = left > (unsigned long)sizeof(g_de_zero)
                             ? (long)sizeof(g_de_zero) : (long)left;
            if (de_fs_write_all(wfd, g_de_zero, chunk) != 0) goto done;
            wr += (unsigned long)chunk;
            left -= (unsigned long)chunk;
        }
    }
    ret = 0;

done:
    if (rfd >= 0) (void)a7r4_de_fs_close(rfd);
    if (wfd >= 0) {
        if (a7r4_de_fs_close(wfd) != 0)
            ret = -1;
    }
    if (ret != 0 && fin_path)
        (void)a7r4_de_fs_remove(fin_path);
    if (xmp) free(xmp);
    if (mpf) free(mpf);
    if (prev) free(prev);
    de_jlog_kv("A7R4_DE_FIN_RC=", (unsigned long)(long)ret);
    de_jlog_kv("A7R4_DE_FIN_WR=", wr);
    return ret;
}

/* ---------------- 合成执行（阻塞，可能数十秒） ---------------- */

static void de_do_compose(void)
{
    int cnt = 0, mx = 0, i, n;
    const char *in[4];
    char tmp[DE_PATH_LEN];
    const char *last;
    int rc;

    if (de_scan_dcim(0, g_de_new, DE_MAX_NEW, &cnt, &mx) != 0 || cnt < 1) {
        a7r4_de_fs_jrn("A7R4_DE_COMPOSE_NOFILES\n");
        g_de_fail = 2;
        return;
    }
    n = g_de_count;
    if (n < A7R4_DE_IMG_MIN || cnt < n) {
        de_jlog_kv("A7R4_DE_COMPOSE_TOOFEW=", ((unsigned long)cnt << 16) | (unsigned long)(unsigned)n);
        g_de_fail = 2;
        return;
    }
    for (i = 0; i < n; i++)
        in[i] = g_de_new[cnt - n + i].path;
    last = in[n - 1];

    /* 临时文件与最后一张同目录（盘符路径用反斜杠） */
    de_strcpy(tmp, sizeof(tmp), last);
    {
        /* 截掉 basename */
        char *p = tmp;
        char *slash = NULL;
        while (*p) {
            if (*p == '\\')
                slash = p;
            p++;
        }
        if (slash)
            *(slash + 1) = '\0';
        else
            tmp[0] = '\0';
        de_strcat(tmp, sizeof(tmp), "DE_TMP.JPG");
    }

    a7r4_de_fs_jrn("A7R4_DE_COMPOSE_BEGIN\n");
    de_jlog_kv("A7R4_DE_COMPOSE_N=", ((unsigned long)(unsigned)g_de_mode << 8) | (unsigned long)(unsigned)n);
    g_de_prog = 0;
    g_de_last_log_prog = 0;

    g_de_comp_t0 = a7r3_now_ms();
    /* v50: 合成阶段不再在 close 时补零，改由 de_finalize_sony 一次完成封装+补零 */
    g_de_pad_fd = -1;
    g_de_pad_target = 0;
    rc = a7r4_de_compose(&g_de_io, in, n, g_de_mode, 90, last, tmp, de_progress, NULL);
    de_jlog_kv("A7R4_DE_COMPOSE_RC=", (unsigned long)(unsigned long)(long)rc);
    de_jlog_kv("A7R4_DE_COMP_T=", (unsigned long)(a7r3_now_ms() - g_de_comp_t0));
    if (rc != A7R4_DE_ERR_OK) {
        (void)a7r4_de_fs_remove(tmp);
        g_de_fail = 2;
        return;
    }
    {
        char fin[DE_PATH_LEN];
        unsigned long tgt = (unsigned long)g_de_new[cnt - 1].size;
        int frc;
        de_strcpy(fin, sizeof(fin), last);
        {
            char *bp = fin, *bs = NULL;
            while (*bp) { if (*bp == '\\') bs = bp; bp++; }
            if (bs) { *(bs + 1) = '\0'; } else { fin[0] = '\0'; }
            de_strcat(fin, sizeof(fin), "DE_FIN.JPG");
        }
        frc = de_finalize_sony(tmp, last, fin, tgt);
        if (frc == 0) {
            (void)a7r4_de_fs_remove(tmp);
            de_strcpy(tmp, sizeof(tmp), fin);
        }
    }

    /* 覆盖最后一张：先试 rename 直接替换；失败则把原图改名备份，
     * 再把合成图改成原图名；仍失败则回滚备份，绝不丢原图 */
    {
        int rr = a7r4_de_fs_rename(tmp, last);
        if (rr != 0) {
            char bak[DE_PATH_LEN];
            de_jlog_kv("A7R4_DE_RENAME_1ST=", (unsigned long)(long)rr);
            de_strcpy(bak, sizeof(bak), last);
            {
                char *bp = bak, *bs = NULL;
                while (*bp) { if (*bp == '\\') bs = bp; bp++; }
                if (bs) { *(bs + 1) = '\0'; } else { bak[0] = '\0'; }
                de_strcat(bak, sizeof(bak), "DE_BAK.JPG");
            }
            {
                int rb = a7r4_de_fs_rename(last, bak);
                de_jlog_kv("A7R4_DE_RN_BAK=", (unsigned long)(long)rb);
                if (rb == 0) {
                    rr = a7r4_de_fs_rename(tmp, last);
                    if (rr == 0) {
                        (void)a7r4_de_fs_remove(bak);
                    } else {
                        int rbr = a7r4_de_fs_rename(bak, last);
                        de_jlog_kv("A7R4_DE_RN_RESTORE=", (unsigned long)(long)rbr);
                    }
                }
            }
        }
        if (rr != 0) {
            de_jlog_kv("A7R4_DE_RENAME_FAIL=", (unsigned long)(long)rr);
            (void)a7r4_de_fs_remove(tmp);
            g_de_fail = 3;
            return;
        }
    }
    g_de_ok = 1;
    g_de_fail = 0;
    a7r4_de_fs_jrn("A7R4_DE_COMPOSE_OK\n");
    de_jlog_kv("A7R4_DE_OUT_NUM=", (unsigned long)g_de_new[cnt - 1].num);
}

/* ---------------- 对外接口 ---------------- */

static const int g_de_ghost_wt[4] = { 0, 4, 6, 9 }; /* 0/24/40/60 % of 15 */

static int de_ghost_weight(void)
{
    int s = g_de_ghost_sel;
    if (s < 0 || s > 3)
        s = 2;
    return g_de_ghost_wt[s];
}

int a7r4_de_get_mode(void)
{
    int v = g_de_mode;
    if (v < 0 || v >= A7R4_DE_MODE_COUNT)
        v = A7R4_DE_MODE_SCREEN;
    return v;
}

void a7r4_de_set_mode(int m)
{
    if (m < 0 || m >= A7R4_DE_MODE_COUNT)
        m = A7R4_DE_MODE_SCREEN;
    if (g_de_running)
        return;
    g_de_mode = m;
    de_jlog_kv("A7R4_DE_SET=1:", (unsigned long)m);
}

int a7r4_de_get_count(void)
{
    int v = g_de_count;
    if (v < A7R4_DE_IMG_MIN)
        v = A7R4_DE_IMG_MIN;
    if (v > A7R4_DE_IMG_MAX)
        v = A7R4_DE_IMG_MAX;
    return v;
}

void a7r4_de_set_count(int n)
{
    if (n < A7R4_DE_IMG_MIN)
        n = A7R4_DE_IMG_MIN;
    if (n > A7R4_DE_IMG_MAX)
        n = A7R4_DE_IMG_MAX;
    if (g_de_running)
        return;
    g_de_count = n;
    de_jlog_kv("A7R4_DE_SET=2:", (unsigned long)n);
}

int a7r4_de_get_ghost(void)
{
    int v = g_de_ghost_sel;
    if (v < 0 || v > 3)
        v = 3;
    return v;
}

void a7r4_de_set_ghost(int sel)
{
    if (sel < 0 || sel > 3)
        sel = 3;
    if (g_de_running)
        return;
    g_de_ghost_sel = sel;
    de_jlog_kv("A7R4_DE_SET=3:", (unsigned long)sel);
}

int a7r4_de_is_running(void)
{
    return g_de_running ? 1 : 0;
}

int a7r4_de_shots_done(void)
{
    int v = g_de_done;
    return (v < 0) ? 0 : v;
}

int a7r4_de_fail_code(void)
{
    return g_de_fail;
}

int a7r4_de_last_ok(void)
{
    return g_de_ok ? 1 : 0;
}

int a7r4_de_get_switch(void)
{
    if (!g_de_running)
        return A7R4_DE_SW_OFF;
    return g_de_sw_mode;
}

void a7r4_de_set_switch(int sw)
{
    if (sw < A7R4_DE_SW_OFF || sw > A7R4_DE_SW_CONTINUOUS)
        sw = A7R4_DE_SW_OFF;
    if (sw == A7R4_DE_SW_OFF) {
        g_de_sw_mode = A7R4_DE_SW_OFF;
        if (g_de_running && de_st == DE_ST_COMPOSE) {
            g_de_stop_pending = 1;
            a7r4_de_fs_jrn("A7R4_DE_STOP_DEFERRED\n");
            return;
        }
        g_de_stop_pending = 0;
        a7r4_de_stop();
        return;
    }
    g_de_sw_mode = sw;
    g_de_stop_pending = 0;
    if (!g_de_running)
        a7r4_de_start();
    else
        de_jlog_kv("A7R4_DE_SW_CHG=", (unsigned long)sw);
}

/* 手动两按流程（V3.3.1 独立启动开关）：
 *   开关选「单次开启」或「连续开启」→ 用户按快门拍第 1 张 → 检测到新 JPEG → 实时取景叠加残影
 *   → 用户对位后再按快门拍第 2 张（若张数=3/4 继续）→ 检测齐 → 合成覆盖最后一张
 *   → 单次模式合成后自动回归关闭；连续模式自动重建基线等下一组，切回「关闭」退出。
 */
void a7r4_de_start(void)
{
    int cnt = 0, mx = 0;
    int scanned;
    if (g_de_running)
        return;
    if (g_de_sw_mode == A7R4_DE_SW_OFF)
        g_de_sw_mode = A7R4_DE_SW_SINGLE;
    g_de_stop_pending = 0;
    (void)a7r4_de_fs_init();
    a7r4_de_fs_jrn_begin();
    scanned = de_scan_dcim(1, NULL, 0, &cnt, &mx);
    g_de_base_max = mx;
    g_de_done = 0;
    g_de_ok = 0;
    g_de_fail = 0;
    g_de_prog = 0;
    de_pend_num = 0;
    de_pend_size = -1;
    de_pend_stable = 0;
    de_first_seen_ms = 0;
    g_de_new_cnt = 0;
    a7r4_de_ghost_off();
    de_ghost_diag_logged = 0;
    {
        int frc = -1, hrc = -1, vrc = -1;
        de_jlog_kv("A7R4_DE_VER=", 0x40UL);   /* v64: suspend ghost in playback (no flip writes) */
        de_ghost_retry_n = 0;
        if (de_ghost_weight() > 0) {
            a7r4_fb_diag_reset();
            frc = a7r4_fb_init();
            if (frc == 0) {
                hrc = a7r4_fb_install_ioctl_hook();
                vrc = a7r4_fb_install_vdf_hook();
            }
        }
        de_jlog_kv("A7R4_DE_FB=", ((unsigned long)(unsigned)(frc & 0xff) << 16) |
                                   ((unsigned long)(unsigned)(hrc & 0xff) << 8) |
                                   (unsigned long)de_ghost_weight());
        de_jlog_kv("A7R4_DE_VRC=", (unsigned long)(vrc & 0xff));
        if (frc == 0) {
            unsigned long d[12];
            a7r4_fb_diag(d);
            de_jlog_kv("A7R4_DE_FBA=", d[10]);
            de_jlog_kv("A7R4_DE_FBB=", d[11]);
        }
    }
    g_de_running = 1;
    de_st = DE_ST_WAIT_FILE;
    de_t0 = a7r3_now_ms();
    de_t_poll = de_t0;
    de_need_base = (scanned != 0) ? 1 : 0;   /* 没找到卡：等 SD 挂载后再建基线 */
    de_dbg_last_ms = 0;
    de_dbg_last_tuple = -1;
    de_dbg_wait_ms = 0;
    de_dbg_last_raw = 0;
    de_pb_paused = 0;
    de_sd_lost_logged = 0;
    de_sd_fail_since = 0;
    a7r4_de_fs_jrn("A7R4_DE_START_MANUAL\n");
    de_jlog_kv("A7R4_DE_BASE_MAX=", (unsigned long)mx);
    de_jlog_kv("A7R4_DE_CFG=", ((unsigned long)a7r4_de_get_count() << 16) |
                 ((unsigned long)a7r4_de_get_mode() << 8) |
                 (unsigned long)a7r4_de_get_ghost());
    if (de_need_base)
        a7r4_de_fs_jrn("A7R4_DE_START_WAIT_SD\n");
}

void a7r4_de_stop(void)
{
    a7r4_de_ghost_off();
    if (!g_de_running) {
        g_de_sw_mode = A7R4_DE_SW_OFF;
        g_de_stop_pending = 0;
        return;
    }
    if (de_st == DE_ST_COMPOSE) {
        g_de_sw_mode = A7R4_DE_SW_OFF;
        g_de_stop_pending = 1;
        a7r4_de_fs_jrn("A7R4_DE_STOP_IGNORED_COMPOSE\n");
        return;
    }
    de_st = DE_ST_IDLE;
    g_de_running = 0;
    g_de_sw_mode = A7R4_DE_SW_OFF;
    g_de_stop_pending = 0;
    de_jlog_kv("A7R4_DE_STOP=", (unsigned long)g_de_done);
}

void a7r4_de_reset(void)
{
    a7r4_de_stop();
    if (g_de_running)
        return;
    g_de_mode = A7R4_DE_MODE_SCREEN;
    g_de_count = A7R4_DE_IMG_DEFAULT;
    g_de_ghost_sel = 3;
    g_de_sw_mode = A7R4_DE_SW_OFF;
    g_de_stop_pending = 0;
    g_de_done = 0;
    g_de_fail = 0;
    g_de_ok = 0;
}

const char *a7r4_de_mode_name(int m)
{
    switch (m) {
    case A7R4_DE_MODE_SCREEN:  return "滤色";
    case A7R4_DE_MODE_LIGHTEN: return "明亮";
    case A7R4_DE_MODE_AVERAGE: return "平均";
    case A7R4_DE_MODE_ADD:     return "加法";
    case A7R4_DE_MODE_DARKEN:  return "黑暗";
    default:                   return "滤色";
    }
}

/* 主循环每 ~15ms 调一次 */
void a7r4_de_tick(void)
{
    unsigned now;
    if (!g_de_running)
        return;
    now = a7r3_now_ms();
    if (a7r4_de_ghost_active() && !a7r3_pb_focus_in_playback()) {
        if (!de_ghost_diag_logged) {
            unsigned long d[12];
            a7r4_fb_diag(d);
            if (d[2] > 0u) {
                unsigned long hits = d[1] > 0xffffu ? 0xffffu : d[1];
                unsigned long stmp = d[2] > 0xffffu ? 0xffffu : d[2];
                unsigned long zl = d[3] > 0xffffu ? 0xffffu : d[3];
                unsigned long zh = d[4] > 0xffffu ? 0xffffu : d[4];
                de_jlog_kv("A7R4_DE_GH_H=", ((d[0] & 1u) << 16) | hits);
                de_jlog_kv("A7R4_DE_GH_S=", (stmp << 16) | zl);
                de_jlog_kv("A7R4_DE_GH_N=", (zh << 16) | (d[5] & 0xffffu));
                de_jlog_kv("A7R4_DE_GH_P0=", ((d[6] & 0xffffu) << 16) | (d[7] & 0xffffu));
                de_jlog_kv("A7R4_DE_GH_P1=", ((d[8] & 0xffffu) << 16) | (d[9] & 0xffffu));
                {
                    unsigned vh = a7r4_fb_vdf_hook_hits();
                    if (vh > 0xffffu) vh = 0xffffu;
                    de_jlog_kv("A7R4_DE_VDFH=", (unsigned long)vh);
                }
                de_ghost_diag_logged = 1;
            }
        }
        if ((unsigned)(now - de_ghost_refresh_ms) >= 200u) {
            de_ghost_refresh_ms = now;
            a7r4_fb_ghost_refresh();
        }
    }
    /* 回放期间：不扫 SD、不叠残影、不启动合成，避免和相机回放抢 SD 设备锁 */
    if (a7r3_pb_focus_in_playback()) {
        if (!de_pb_paused) {
            de_pb_paused = 1;
            a7r4_de_ghost_pause();
            a7r4_de_fs_jrn("A7R4_DE_PB_PAUSE\n");
        }
        return;
    }
    if (de_pb_paused) {
        de_pb_paused = 0;
        de_t_poll = now;
        if (de_st == DE_ST_COMPOSE)
            de_t0 = now;
        a7r4_de_fs_jrn("A7R4_DE_PB_RESUME\n");
        /* 退出回放后恢复残影（拍完第 1 张还没拍齐时） */
        if (de_st == DE_ST_WAIT_FILE && g_de_done >= 1 &&
            g_de_done < g_de_count && de_ghost_weight() > 0 &&
            g_de_new[0].path[0]) {
            int grc = a7r4_de_ghost_load(g_de_new[0].path, de_ghost_weight());
            de_jlog_kv("A7R4_DE_GHOST_RL=", (unsigned long)(long)grc);
        }
    }
    switch (de_st) {
    case DE_ST_WAIT_FILE: {
        int cnt = 0, mx = 0;
        if ((unsigned)(now - de_t_poll) < DE_POLL_MS)
            break;
        de_t_poll = now;
        if (g_de_done == 1 && g_de_done < g_de_count &&
            de_ghost_weight() > 0 && de_ghost_retry_n >= 1 &&
            de_ghost_retry_n <= 20 && !a7r4_de_ghost_active() &&
            (unsigned)(now - de_ghost_retry_ms) >= 400u) {
            int grc = a7r4_de_ghost_load(de_ghost_retry_path, de_ghost_weight());
            de_ghost_retry_ms = now;
            de_ghost_retry_n++;
            if (grc == 0)
                de_ghost_retry_n = 0;
        }
        if (de_need_base) {
            int c3 = 0, m3 = 0;
            if (de_scan_dcim(1, NULL, 0, &c3, &m3) == 0) {
                g_de_base_max = m3;
                de_need_base = 0;
                a7r4_de_fs_jrn("A7R4_DE_SD_APPEAR\n");
                de_jlog_kv("A7R4_DE_BASE_LATE=", (unsigned long)m3);
            } else if ((unsigned)(now - de_dbg_wait_ms) >= 2000u) {
                de_dbg_wait_ms = now;
                a7r4_de_fs_jrn("A7R4_DE_WAIT_SD\n");
            }
            break;
        }
        if (de_scan_dcim(0, g_de_new, DE_MAX_NEW, &cnt, &mx) != 0) {
            /* 扫描偶发失败（相机正写卡/忙）不能重建基线，否则会把新一轮
             * 已经拍好的照片吞进基线里；只重试，连续 10 秒失败才记日志 */
            cnt = 0;
            if (!de_sd_fail_since)
                de_sd_fail_since = now ? now : 1u;
            if (!de_sd_lost_logged && (unsigned)(now - de_sd_fail_since) >= 10000u) {
                de_sd_lost_logged = 1;
                a7r4_de_fs_jrn("A7R4_DE_SD_LOST\n");
            }
        } else {
            if (de_sd_lost_logged) {
                de_sd_lost_logged = 0;
                a7r4_de_fs_jrn("A7R4_DE_SD_BACK\n");
            }
            de_sd_fail_since = 0;
        }
        g_de_new_cnt = cnt;
        if (a7r4_de_fs_rawnew != de_dbg_last_raw) {
            de_dbg_last_raw = a7r4_de_fs_rawnew;
            de_jlog_kv("A7R4_DE_RAW_NEW=", (unsigned long)a7r4_de_fs_rawnew);
            if (a7r4_de_fs_rawsample[0]) {
                a7r4_de_fs_jrn("A7R4_DE_RAW_NAME=");
                a7r4_de_fs_jrn(a7r4_de_fs_rawsample);
                a7r4_de_fs_jrn("\n");
            }
            if (a7r4_de_fs_rawnew > 0 && cnt == 0)
                a7r4_de_fs_jrn("A7R4_DE_RAW_ONLY\n");
        }
        {
            int tuple = (cnt << 16) ^ (mx & 0xffff) ^
                        (a7r4_de_fs_dirs << 8) ^ (a7r4_de_fs_jpg << 4) ^ a7r4_de_fs_oth;
            if (tuple != de_dbg_last_tuple || (unsigned)(now - de_dbg_last_ms) >= 30000u) {
                de_dbg_last_tuple = tuple;
                de_dbg_last_ms = now;
                de_jlog_kv("A7R4_DE_SCAN_C=", (unsigned long)cnt);
                de_jlog_kv("A7R4_DE_SCAN_MX=", (unsigned long)mx);
                de_jlog_kv("A7R4_DE_SCAN_DIR=", (unsigned long)a7r4_de_fs_dirs);
                de_jlog_kv("A7R4_DE_SCAN_JPG=", (unsigned long)a7r4_de_fs_jpg);
                de_jlog_kv("A7R4_DE_SCAN_OTH=", (unsigned long)a7r4_de_fs_oth);
                if (a7r4_de_fs_sample[0]) {
                    a7r4_de_fs_jrn("A7R4_DE_SCAN_NAME=");
                    a7r4_de_fs_jrn(a7r4_de_fs_sample);
                    a7r4_de_fs_jrn("\n");
                }
            }
        }
        if (cnt >= g_de_done + 1) {
            de_file_t *cand = &g_de_new[g_de_done];
            long sz = (long)cand->size;
            if (sz > 4096) {
                if (!de_first_seen_ms)
                    de_first_seen_ms = now ? now : 1u;
                if (de_pend_num == cand->num && de_pend_size == sz) {
                    if (de_pend_stable < 2)
                        de_pend_stable++;
                } else {
                    de_pend_num = cand->num;
                    de_pend_size = sz;
                    de_pend_stable = 1;
                }
            } else {
                de_pend_stable = 0;
            }
        }
        if (cnt >= g_de_done + 1 && de_pend_stable >= 2) {
            int done_now = g_de_done + 1;
            int gw = de_ghost_weight();
            char shot_path[DE_PATH_LEN];
            de_strcpy(shot_path, sizeof(shot_path), g_de_new[g_de_done].path);
            g_de_done = done_now;
            de_pend_num = 0;
            de_pend_size = -1;
            de_pend_stable = 0;
            de_jlog_kv("A7R4_DE_SHOT_DONE=", (unsigned long)g_de_done);
            if (g_de_done == 1 && de_first_seen_ms)
                de_jlog_kv("A7R4_DE_WAIT_T=", (unsigned long)(now - de_first_seen_ms));
            de_first_seen_ms = 0;
            if (g_de_done == 1 && gw > 0) {
                unsigned long g0 = a7r3_now_ms();
                int grc = a7r4_de_ghost_load(shot_path, gw);
                de_jlog_kv("A7R4_DE_GHOST_RC=", (unsigned long)(long)grc);
                de_jlog_kv("A7R4_DE_GHD_T=", a7r3_now_ms() - g0);
                if (grc != 0) {
                    de_strcpy(de_ghost_retry_path, sizeof(de_ghost_retry_path), shot_path);
                    de_ghost_retry_n = 1;
                    de_ghost_retry_ms = now;
                }
            }
            if (g_de_done >= g_de_count) {
                a7r4_de_ghost_off();
                de_st = DE_ST_COMPOSE;
                de_t0 = now;
                a7r4_de_fs_jrn("A7R4_DE_WAIT_COMPOSE\n");
            } else {
                a7r4_de_fs_jrn("A7R4_DE_WAIT_NEXT_SHOT\n");
            }
        }
        break;
    }
    case DE_ST_COMPOSE:
        if ((unsigned)(now - de_t0) >= DE_COMPOSE_SETTLE) {
            de_do_compose();
            if (g_de_fail == 0 && !g_de_stop_pending &&
                g_de_sw_mode == A7R4_DE_SW_CONTINUOUS) {
                int cnt2 = 0, mx2 = 0;
                if (de_scan_dcim(1, NULL, 0, &cnt2, &mx2) == 0) {
                    g_de_base_max = mx2;
                    g_de_done = 0;
                    g_de_new_cnt = 0;
                    de_pend_num = 0;
                    de_pend_size = -1;
                    de_pend_stable = 0;
                    de_t0 = a7r3_now_ms();
                    de_t_poll = de_t0;
                    de_st = DE_ST_WAIT_FILE;
                    a7r4_de_fs_jrn("A7R4_DE_GROUP_NEXT\n");
                } else {
                    g_de_running = 0;
                    g_de_sw_mode = A7R4_DE_SW_OFF;
                    g_de_stop_pending = 0;
                    de_st = DE_ST_IDLE;
                    a7r4_de_fs_jrn("A7R4_DE_END\n");
                }
            } else {
                g_de_running = 0;
                g_de_sw_mode = A7R4_DE_SW_OFF;
                g_de_stop_pending = 0;
                de_st = DE_ST_IDLE;
                de_jlog_kv("A7R4_DE_END=", ((unsigned long)(unsigned)g_de_fail << 16) | (unsigned long)g_de_done);
            }
        }
        break;
    default:
        de_st = DE_ST_IDLE;
        g_de_running = 0;
        break;
    }
}
