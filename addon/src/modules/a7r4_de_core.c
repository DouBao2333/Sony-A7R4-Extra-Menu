/* a7r4_de_core.c — 双重曝光机内合成引擎 v36（libjpeg-turbo 流式低内存）。
 *
 * 相比 v35：用 libjpeg-turbo 替换 picojpeg 解码 + jpge 编码：
 *   - 每张输入 JPEG 一个独立的 jpeg_decompress_struct，baseline JPEG 走
 *     decompress_onepass（不分配整张 61MP 系数数组，只保留 1 个 MCU 行缓冲）；
 *   - 逐扫描线读取 RGB（out_color_space=JCS_RGB），按模式混合到 outrow；
 *   - 逐扫描线喂给 libjpeg-turbo 编码器（内部仅 1 个 MCU 行缓冲）；
 *   - 自定义 source/dest manager：复用本文件的 de_rd_t（1MB 缓冲）与 de_wr_t
 *     （EXIF 插入 + 直接写相机文件句柄），不依赖 stdio；
 *   - 关闭 fancy upsampling、使用快速整数 DCT（JDCT_IFAST）进一步提速。
 * 内存预算：4×1MB 读缓冲 + 4×~0.5MB 解码行缓冲 + 1×~0.5MB 编码缓冲
 * 约 7~8MB，仍适配 A7R4 相机 ~125MB 内存。
 */
#include "a7r4_de_core.h"
#include "a7r4_de_sync.h"
#include "a7r3_sys.h"

#include <stdlib.h>
#include <string.h>

/* 固件 libc 没有 stdio；libjpeg 只用我们自己提供的 source/dest manager。
 * jpeglib.h 里 jpeg_stdio_* 原型需要 FILE 类型名，给个占位声明即可。 */
typedef struct de_dummy_FILE FILE;
#include "jpeglib.h"
#include "jerror.h"

/* 相机固件 libc 有 setjmp/longjmp（libc-2.11.2.so），但 zig 的 freestanding
 * sysroot 不带 setjmp.h；直接声明符号，jmp_buf 给足 512 字节对齐缓冲
 * （ARM glibc jmp_buf 约 392 字节，x86_64 约 200 字节）。 */
extern int setjmp(void *env) __attribute__((returns_twice));
extern void longjmp(void *env, int val) __attribute__((noreturn));
extern int jsimd_can_idct_ifast(void);
extern int a7r4_de_blend_row_neon(unsigned char *dst, const unsigned char *const *src,
                                  int n, int width, int mode);

#define DE_JMPBUF_BYTES 512
#define DE_RDBUF_SIZE (1024 * 1024)
/* 合成解码缩放分母：60MP 原图按 1/4 解码为 2376x1584（约 3.8MP），
 * 解码/混合/编码像素量降到 1/16，合成从数分钟压到约 20 秒，回放仍可放大。 */
#define DE_DEC_SCALE_DENOM 1

unsigned long a7r4_de_core_out_bytes;

typedef struct {
    const a7r4_de_io_t *io;
    int fd;
    long pos;
    long len;
    int eof;
    int err;
    unsigned char *buf;
    long cap;
    int dbg_fill;
} de_rd_t;

static int de_fill(de_rd_t *r)
{
    long n;
    int dbg = 0;
    if (r->eof || r->err)
        return -1;
    if (!r->dbg_fill) {
        r->dbg_fill = 1;
        dbg = 1;
        if (r->io && r->io->trace)
            r->io->trace(r->io->ctx, "C_RDB", r->fd);
    }
    n = r->io->read(r->io->ctx, r->fd, r->buf, r->cap > 0 ? r->cap : DE_RDBUF_SIZE);
    if (dbg && r->io && r->io->trace)
        r->io->trace(r->io->ctx, "C_RDA", n);
    if (n <= 0) {
        r->eof = 1;
        if (n < 0)
            r->err = 1;
        return -1;
    }
    r->pos = 0;
    r->len = n;
    return 0;
}

static int de_read_exact(de_rd_t *r, void *dst, long n)
{
    unsigned char *d = (unsigned char *)dst;
    long got = 0;
    while (got < n) {
        long avail;
        if (r->pos >= r->len) {
            if (de_fill(r) != 0)
                return -1;
        }
        avail = r->len - r->pos;
        if (avail > n - got)
            avail = n - got;
        memcpy(d + got, r->buf + r->pos, (size_t)avail);
        r->pos += avail;
        got += avail;
    }
    return 0;
}

/* ---------------- EXIF 段提取 ---------------- */

static unsigned char *de_load_exif(const a7r4_de_io_t *io, const char *path, long *out_len)
{
    de_rd_t r;
    unsigned char sbuf[4096];
    unsigned char *buf = NULL;
    long total = 0;
    unsigned char m[2];
    int guard;

    *out_len = 0;
    memset(&r, 0, sizeof(r));
    r.io = io;
    r.buf = sbuf;
    r.cap = (long)sizeof(sbuf);
    r.fd = io->open_rd(io->ctx, path);
    if (r.fd < 0)
        return NULL;
    if (de_read_exact(&r, m, 2) != 0 || m[0] != 0xff || m[1] != 0xd8)
        goto done;

    for (guard = 0; guard < 64; guard++) {
        unsigned char mk;
        if (de_read_exact(&r, m, 2) != 0)
            goto done;
        if (m[0] != 0xff)
            goto done;
        while (m[1] == 0xff) {
            if (de_read_exact(&r, m, 1) != 0)
                goto done;
        }
        mk = m[1];
        if (mk == 0xd9 || mk == 0xda)
            goto done;
        if ((mk >= 0xd0 && mk <= 0xd7) || mk == 0x01)
            continue;
        {
            unsigned char lb[2];
            long seglen;
            if (de_read_exact(&r, lb, 2) != 0)
                goto done;
            seglen = ((long)lb[0] << 8) | (long)lb[1];
            if (seglen < 2)
                goto done;
            if (mk == 0xe1 && seglen >= 8) {
                long payload = seglen - 2;
                unsigned char hdr[6];
                if (de_read_exact(&r, hdr, 6) != 0)
                    goto done;
                if (hdr[0] == 'E' && hdr[1] == 'x' && hdr[2] == 'i' && hdr[3] == 'f' &&
                    hdr[4] == 0 && hdr[5] == 0) {
                    long seg_total = seglen + 2;
                    buf = (unsigned char *)malloc((size_t)seg_total);
                    if (!buf)
                        goto done;
                    buf[0] = 0xff; buf[1] = 0xe1; buf[2] = lb[0]; buf[3] = lb[1];
                    memcpy(buf + 4, hdr, 6);
                    if (payload > 6) {
                        if (de_read_exact(&r, buf + 10, payload - 6) != 0) {
                            free(buf); buf = NULL;
                            goto done;
                        }
                    }
                    total = seg_total;
                    break;
                } else {
                    long skip = payload - 6;
                    unsigned char tmp[256];
                    while (skip > 0) {
                        long chunk = skip > (long)sizeof(tmp) ? (long)sizeof(tmp) : skip;
                        if (de_read_exact(&r, tmp, chunk) != 0)
                            goto done;
                        skip -= chunk;
                    }
                }
            } else {
                long skip = seglen - 2;
                unsigned char tmp[256];
                while (skip > 0) {
                    long chunk = skip > (long)sizeof(tmp) ? (long)sizeof(tmp) : skip;
                    if (de_read_exact(&r, tmp, chunk) != 0)
                        goto done;
                    skip -= chunk;
                }
            }
        }
    }
done:
    io->close(io->ctx, r.fd);
    if (buf)
        *out_len = total;
    else
        *out_len = 0;
    return buf;
}

/* ---------------- 输出包装（首次写入时插入 EXIF） ---------------- */

typedef struct {
    const a7r4_de_io_t *io;
    int fd;
    int started;
    int failed;
    unsigned char *exif;
    long exif_len;
    unsigned char pre[64];
    int pre_n;
} de_wr_t;

static int de_wr_raw(de_wr_t *w, const unsigned char *p, long n)
{
    if (n <= 0)
        return 0;
    if (w->io->write(w->io->ctx, w->fd, p, n) != n) {
        w->failed = 1;
        return -1;
    }
    a7r4_de_core_out_bytes += (unsigned long)n;
    return 0;
}

static int de_wr_flush_header(de_wr_t *w)
{
    int has_exif = (w->exif && w->exif_len > 0);
    int is_jpeg = (w->pre_n >= 2 && w->pre[0] == 0xff && w->pre[1] == 0xd8);
    int cut = 2;
    if (w->pre_n >= 6 && w->pre[2] == 0xff && w->pre[3] == 0xe0) {
        long seglen = ((long)w->pre[4] << 8) | w->pre[5];
        long app0_total = 4 + seglen;
        if (app0_total >= 6 && app0_total <= w->pre_n)
            cut = (int)app0_total;
    }
    if (!is_jpeg)
        cut = 0;
    /* 必须让 EXIF 紧跟 SOI，和索尼原厂 JPEG 一致（APP1 在前，不能先写 APP0 JFIF）。
     * cut 覆盖 SOI+APP0；这里只写 SOI 两字节，再插 EXIF，再跳过 APP0 写余下部分。 */
    if (is_jpeg) {
        if (de_wr_raw(w, w->pre, 2) != 0)
            return -1;
        if (has_exif && de_wr_raw(w, w->exif, w->exif_len) != 0)
            return -1;
        if (de_wr_raw(w, w->pre + cut, w->pre_n - cut) != 0)
            return -1;
    } else {
        if (de_wr_raw(w, w->pre, w->pre_n) != 0)
            return -1;
    }
    w->pre_n = 0;
    w->started = 1;
    return 0;
}

static int de_wr_cb(void *ctx, const void *buf, int len)
{
    de_wr_t *w = (de_wr_t *)ctx;
    const unsigned char *p = (const unsigned char *)buf;
    if (w->failed)
        return -1;
    if (len <= 0)
        return 0;
    if (!w->started) {
        if (w->pre_n + len <= (int)sizeof(w->pre)) {
            int decide = 0;
            memcpy(w->pre + w->pre_n, p, (size_t)len);
            w->pre_n += len;
            if (w->pre_n >= 2 && (w->pre[0] != 0xff || w->pre[1] != 0xd8))
                decide = 1;
            else if (w->pre_n >= 4 && (w->pre[2] != 0xff || w->pre[3] != 0xe0))
                decide = 1;
            else if (w->pre_n >= 6) {
                long seglen = ((long)w->pre[4] << 8) | w->pre[5];
                long app0_total = 4 + seglen;
                if (app0_total < 6 || app0_total > (long)sizeof(w->pre) ||
                    w->pre_n >= (int)app0_total)
                    decide = 1;
            }
            if (!decide)
                return 0;
            return de_wr_flush_header(w);
        } else {
            while (len > 0 && !w->started) {
                int take = (int)sizeof(w->pre) - w->pre_n;
                if (take > len)
                    take = len;
                memcpy(w->pre + w->pre_n, p, (size_t)take);
                w->pre_n += take;
                p += take;
                len -= take;
                {
                    int enough = 0;
                    if (w->pre_n >= 6) {
                        long seglen = ((long)w->pre[4] << 8) | w->pre[5];
                        long app0_total = 4 + seglen;
                        if (w->pre[0] != 0xff || w->pre[1] != 0xd8 ||
                            w->pre[2] != 0xff || w->pre[3] != 0xe0 ||
                            app0_total < 6 || w->pre_n >= (int)app0_total)
                            enough = 1;
                    }
                    if (!enough)
                        return 0;
                    if (de_wr_flush_header(w) != 0)
                        return -1;
                }
            }
        }
    }
    if (w->started && len > 0) {
        if (de_wr_raw(w, p, len) != 0)
            return -1;
    }
    return 0;
}

/* ---------------- libjpeg-turbo 自定义 source / dest / error ---------------- */

typedef struct {
    struct jpeg_source_mgr pub;
    de_rd_t *rd;
    JOCTET eoi[2];
    int eof_seen;
} de_jsrc_t;

static void de_jsrc_init(j_decompress_ptr cinfo)
{
    de_jsrc_t *s = (de_jsrc_t *)cinfo->src;
    s->pub.bytes_in_buffer = 0;
    s->pub.next_input_byte = NULL;
    s->eof_seen = 0;
}

static boolean de_jsrc_fill(j_decompress_ptr cinfo)
{
    de_jsrc_t *s = (de_jsrc_t *)cinfo->src;
    de_rd_t *r = s->rd;

    if (r->pos < r->len) {
        s->pub.next_input_byte = (const JOCTET *)(r->buf + r->pos);
        s->pub.bytes_in_buffer = (size_t)(r->len - r->pos);
        r->pos = r->len;
        return TRUE;
    }
    if (de_fill(r) == 0) {
        s->pub.next_input_byte = (const JOCTET *)(r->buf + r->pos);
        s->pub.bytes_in_buffer = (size_t)(r->len - r->pos);
        r->pos = r->len;
        return TRUE;
    }
    if (s->eof_seen) {
        cinfo->err->msg_code = JERR_INPUT_EOF;
        (*cinfo->err->error_exit)((j_common_ptr)cinfo);
        return FALSE;
    }
    s->eof_seen = 1;
    s->eoi[0] = 0xff;
    s->eoi[1] = 0xd9;
    s->pub.next_input_byte = s->eoi;
    s->pub.bytes_in_buffer = 2;
    return TRUE;
}

static void de_jsrc_skip(j_decompress_ptr cinfo, long num_bytes)
{
    struct jpeg_source_mgr *pub = cinfo->src;

    if (num_bytes <= 0)
        return;
    while ((size_t)num_bytes > pub->bytes_in_buffer) {
        num_bytes -= (long)pub->bytes_in_buffer;
        if (!de_jsrc_fill(cinfo))
            break;
    }
    if ((size_t)num_bytes <= pub->bytes_in_buffer) {
        pub->next_input_byte += (size_t)num_bytes;
        pub->bytes_in_buffer -= (size_t)num_bytes;
    } else {
        pub->next_input_byte += pub->bytes_in_buffer;
        pub->bytes_in_buffer = 0;
    }
}

static void de_jsrc_term(j_decompress_ptr cinfo)
{
    (void)cinfo;
}

typedef struct {
    struct jpeg_destination_mgr pub;
    de_wr_t *wr;
    JOCTET buf[65536];
} de_jdst_t;

static void de_jdst_init(j_compress_ptr cinfo)
{
    de_jdst_t *d = (de_jdst_t *)cinfo->dest;
    d->pub.next_output_byte = d->buf;
    d->pub.free_in_buffer = sizeof(d->buf);
}

static boolean de_jdst_empty(j_compress_ptr cinfo)
{
    de_jdst_t *d = (de_jdst_t *)cinfo->dest;
    if (de_wr_cb(d->wr, d->buf, (int)sizeof(d->buf)) != 0)
        return FALSE;
    d->pub.next_output_byte = d->buf;
    d->pub.free_in_buffer = sizeof(d->buf);
    return TRUE;
}

static void de_jdst_term(j_compress_ptr cinfo)
{
    de_jdst_t *d = (de_jdst_t *)cinfo->dest;
    size_t n = sizeof(d->buf) - d->pub.free_in_buffer;
    if (n > 0)
        (void)de_wr_cb(d->wr, d->buf, (int)n);
}

typedef struct {
    struct jpeg_error_mgr pub;
    void *jmp;
    int code;
} de_jerr_t;

static void de_err_exit(j_common_ptr cinfo)
{
    de_jerr_t *e = (de_jerr_t *)cinfo->err;
    e->code = cinfo->err->msg_code;
    if (e->jmp)
        longjmp(e->jmp, 1);
    for (;;) { }
}

static void de_err_output(j_common_ptr cinfo)
{
    (void)cinfo;
}

static void de_err_emit(j_common_ptr cinfo, int msg_level)
{
    (void)cinfo;
    (void)msg_level;
}

static void de_jerr_setup(de_jerr_t *e, void *jmp)
{
    jpeg_std_error(&e->pub);
    e->pub.error_exit = de_err_exit;
    e->pub.output_message = de_err_output;
    e->pub.emit_message = de_err_emit;
    e->jmp = jmp;
    e->code = 0;
}

/* ---------------- 像素混合 ---------------- */

static inline int de_div255(int x)
{
    x += 128;
    return (x + (x >> 8)) >> 8;
}

/* 滤色 2 图混合查表：255 - div255((255-a)*(255-b))，64KB，一次建表反复用 */
static unsigned char s_screen_lut[65536];
static volatile int s_screen_lut_ok;

static void de_blend_lut_init(void)
{
    int a, b;
    if (s_screen_lut_ok)
        return;
    for (a = 0; a < 256; a++) {
        for (b = 0; b < 256; b++) {
            int t = de_div255((255 - a) * (255 - b));
            s_screen_lut[(a << 8) | b] = (unsigned char)(255 - t);
        }
    }
    s_screen_lut_ok = 1;
}

static void de_blend_row(unsigned char *dst, const unsigned char *const *src,
                         int n, int width, int mode)
{
    const unsigned char *p0 = src[0];
    const unsigned char *p1 = src[1];
    const unsigned char *p2 = (n > 2) ? src[2] : src[0];
    const unsigned char *p3 = (n > 3) ? src[3] : src[0];
    int x;

    if (jsimd_can_idct_ifast() && a7r4_de_blend_row_neon(dst, src, n, width, mode))
        return;

    switch (mode) {
    case A7R4_DE_MODE_AVERAGE:
        if (n == 2) {
            for (x = 0; x < width * 3; x++)
                dst[x] = (unsigned char)((p0[x] + p1[x] + 1) >> 1);
        } else if (n == 4) {
            for (x = 0; x < width * 3; x++)
                dst[x] = (unsigned char)((p0[x] + p1[x] + p2[x] + p3[x] + 2) >> 2);
        } else {
            for (x = 0; x < width * 3; x++) {
                int s = p0[x] + p1[x] + p2[x] + 1;
                dst[x] = (unsigned char)((s * 21846) >> 16);
            }
        }
        break;
    case A7R4_DE_MODE_ADD:
        if (n == 2) {
            for (x = 0; x < width * 3; x++) {
                int v = p0[x] + p1[x];
                dst[x] = (unsigned char)(v > 255 ? 255 : v);
            }
        } else if (n == 3) {
            for (x = 0; x < width * 3; x++) {
                int v = p0[x] + p1[x] + p2[x];
                dst[x] = (unsigned char)(v > 255 ? 255 : v);
            }
        } else {
            for (x = 0; x < width * 3; x++) {
                int v = p0[x] + p1[x] + p2[x] + p3[x];
                dst[x] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
        break;
    case A7R4_DE_MODE_LIGHTEN:
        if (n == 2) {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x];
                dst[x] = (unsigned char)(a > b ? a : b);
            }
        } else if (n == 3) {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x] > p2[x] ? p1[x] : p2[x];
                dst[x] = (unsigned char)(a > b ? a : b);
            }
        } else {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x], c2 = p2[x], d = p3[x];
                int m = a > b ? a : b;
                if (c2 > m) m = c2;
                if (d > m) m = d;
                dst[x] = (unsigned char)m;
            }
        }
        break;
    case A7R4_DE_MODE_SCREEN:
        /* 把 n 的分支移到循环外，n=2 是默认常用路径（60MP×3 字节） */
        if (n == 2) {
            const unsigned char *lut = s_screen_lut;
            for (x = 0; x < width * 3; x++)
                dst[x] = lut[((unsigned)p0[x] << 8) | (unsigned)p1[x]];
        } else if (n == 3) {
            const unsigned char *lut = s_screen_lut;
            for (x = 0; x < width * 3; x++) {
                unsigned char t1 = lut[((unsigned)p0[x] << 8) | (unsigned)p1[x]];
                dst[x] = lut[((unsigned)t1 << 8) | (unsigned)p2[x]];
            }
        } else {
            const unsigned char *lut = s_screen_lut;
            for (x = 0; x < width * 3; x++) {
                unsigned char t1 = lut[((unsigned)p0[x] << 8) | (unsigned)p1[x]];
                unsigned char t2 = lut[((unsigned)t1 << 8) | (unsigned)p2[x]];
                dst[x] = lut[((unsigned)t2 << 8) | (unsigned)p3[x]];
            }
        }
        break;
    case A7R4_DE_MODE_DARKEN:
    default:
        if (n == 2) {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x];
                dst[x] = (unsigned char)(a < b ? a : b);
            }
        } else if (n == 3) {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x] < p2[x] ? p1[x] : p2[x];
                dst[x] = (unsigned char)(a < b ? a : b);
            }
        } else {
            for (x = 0; x < width * 3; x++) {
                int a = p0[x], b = p1[x], c2 = p2[x], d = p3[x];
                int m = a < b ? a : b;
                if (c2 < m) m = c2;
                if (d < m) m = d;
                dst[x] = (unsigned char)m;
            }
        }
        break;
    }
}

/* ---------------- 合成主流程 ---------------- */

typedef struct {
    de_rd_t rd[4];
    de_jsrc_t src[4];
    struct jpeg_decompress_struct *dec[4];
    de_jerr_t jerr[4];
    JSAMPLE *rowbuf[4];          /* 单线程回退路径用；多线程直接写环形槽 */

    struct jpeg_compress_struct *enc;
    de_jerr_t jerr_enc;
    de_jdst_t dst;

    JSAMPLE *outrow;             /* 单线程回退路径用 */
    unsigned char *exif;
    long exif_len;
    de_wr_t wr;
    int fd_in[4];
    int out_fd;
    int dec_created[4];
    int enc_created;
    int phase; /* 0=decode, 1=encode */
    int width, height;
    unsigned char jmp[DE_JMPBUF_BYTES] __attribute__((aligned(8)));
    unsigned char jmp_dec[4][DE_JMPBUF_BYTES] __attribute__((aligned(8)));
    unsigned char jmp_enc[DE_JMPBUF_BYTES] __attribute__((aligned(8)));
} de_job_t;

extern int open(const char *path, int flags, ...);
extern long read(int fd, void *buf, unsigned long n);
extern int close(int fd);

/* 诊断：/proc/cpuinfo 是否存在、是否含 neon 标记 */
static long de_cpu_diag(void)
{
    char buf[4096];
    int fd, got, i, neon = 0, opened = 0, ncpu = 0;
    long total = 0;
    fd = open("/proc/cpuinfo", 0);
    if (fd >= 0) {
        opened = 1;
        while (total < 65536) {
            got = (int)read(fd, buf, sizeof(buf));
            if (got <= 0)
                break;
            for (i = 0; i + 4 <= got; i++) {
                if (buf[i] == 'n' && buf[i+1] == 'e' && buf[i+2] == 'o' && buf[i+3] == 'n')
                    neon = 1;
                if (buf[i] == 'p' && buf[i+1] == 'r' && buf[i+2] == 'o' &&
                    buf[i+3] == 'c' && i + 9 <= got &&
                    buf[i+4] == 'e' && buf[i+5] == 's' && buf[i+6] == 's' &&
                    buf[i+7] == 'o' && buf[i+8] == 'r') {
                    if (ncpu < 15)
                        ncpu++;
                }
            }
            total += got;
        }
        (void)close(fd);
    }
    if (ncpu < 1)
        ncpu = 1;
    return (long)(opened | (neon << 1) | ((long)ncpu << 8));
}

static unsigned long de_tcpu_ms(void)
{
    struct a7r3_timespec32 ts;
    if (a7r3_sys2(A7R3_SYS_CLOCK_GETTIME, 3 /* CLOCK_THREAD_CPUTIME_ID */, (long)&ts) != 0)
        return 0;
    return (unsigned long)(unsigned)ts.tv_sec * 1000ul + (unsigned long)(ts.tv_nsec / 1000000);
}

static void de_tr(const a7r4_de_io_t *io, const char *tag, long v)
{
    if (io && io->trace)
        io->trace(io->ctx, tag, v);
}

/* ---------------- 四核流水线（解码线程 ×N + 混合主线程 + 编码线程） ----------------
 * A7R4 是 4×Cortex-A5、无 NEON、无硬件除法，单线程 60MP 双重曝光需要 ~90s。
 * 把三件互不依赖的工作分到不同核心并行：
 *   - 每个输入 JPEG 一个解码线程，按 8 行一个 band 写入环形槽；
 *   - 主线程等待同一 band 的各输入就绪后混合，交给编码线程；
 *   - 编码线程逐 band 调 jpeg_write_scanlines，最后 jpeg_finish_compress。
 * 环形槽每个 band = width*3*8 ≈ 228KB（9504 宽），4 槽 × (n+1) 流：
 * n=2 约 2.7MB，n=4 约 4.6MB，仍在相机低内存预算内。 */
#define DE_BAND_ROWS  16
#define DE_BAND_SLOTS 3

typedef struct de_pipe de_pipe_t;
typedef struct {
    de_pipe_t *p;
    int idx;
} de_th_arg_t;

struct de_pipe {
    de_job_t *jb;
    int n, mode, width, height, total_bands;
    long rowbytes;
    unsigned char *dec_slot[4][DE_BAND_SLOTS];
    unsigned char *out_slot[DE_BAND_SLOTS];
    int dec_prod[4], dec_cons[4];
    int out_ready, enc_cons;
    volatile int start, abort;
    volatile int dec_err[4], enc_err;
    unsigned char mu[A7R_DE_MUTEX_BYTES] __attribute__((aligned(8)));
    unsigned char cv[A7R_DE_COND_BYTES] __attribute__((aligned(8)));
    int mu_ok, cv_ok;
    unsigned long th_dec[4], th_enc;
    int th_dec_ok[4], th_enc_ok;
    de_th_arg_t arg[5];
    unsigned long cpu_dec[4], cpu_enc, cpu_blend, wall_ms;
};

static void pipe_lock(de_pipe_t *p)
{
    if (p->mu_ok)
        (void)pthread_mutex_lock(p->mu);
}

static void pipe_unlock(de_pipe_t *p)
{
    if (p->mu_ok)
        (void)pthread_mutex_unlock(p->mu);
}

static void pipe_wait(de_pipe_t *p)
{
    if (p->cv_ok)
        (void)pthread_cond_wait(p->cv, p->mu);
}

static void pipe_bcast(de_pipe_t *p)
{
    if (p->cv_ok)
        (void)pthread_cond_broadcast(p->cv);
}

static void pipe_fail(de_pipe_t *p, int is_enc, int idx)
{
    pipe_lock(p);
    if (is_enc)
        p->enc_err = 1;
    else if (idx >= 0 && idx < 4)
        p->dec_err[idx] = 1;
    p->abort = 1;
    pipe_bcast(p);
    pipe_unlock(p);
}

static int pipe_band_rows(const de_pipe_t *p, int b)
{
    int r0 = b * DE_BAND_ROWS;
    int rows = p->height - r0;
    if (rows > DE_BAND_ROWS)
        rows = DE_BAND_ROWS;
    return rows > 0 ? rows : 0;
}

static void *de_dec_worker(void *arg)
{
    de_th_arg_t *a = (de_th_arg_t *)arg;
    de_pipe_t *p = a->p;
    de_job_t *jb = p->jb;
    int i = a->idx;
    int b, r;
    unsigned long cpu0, cpu1;

    pipe_lock(p);
    while (!p->start && !p->abort)
        pipe_wait(p);
    if (p->abort) {
        pipe_unlock(p);
        return NULL;
    }
    pipe_unlock(p);

    /* libjpeg 的 fatal error 走 longjmp；必须是本线程自己的 jmp_buf，
     * 且调用 jpeg_read_scanlines 时没有持有流水线锁。 */
    jb->jerr[i].jmp = jb->jmp_dec[i];
    if (setjmp(jb->jmp_dec[i]) != 0) {
        pipe_fail(p, 0, i);
        return NULL;
    }

    cpu0 = de_tcpu_ms();
    for (b = 0; b < p->total_bands; b++) {
        unsigned char *band;
        int rows;
        pipe_lock(p);
        while (!p->abort && b >= p->dec_cons[i] + DE_BAND_SLOTS)
            pipe_wait(p);
        if (p->abort) {
            pipe_unlock(p);
            break;
        }
        pipe_unlock(p);

        band = p->dec_slot[i][b % DE_BAND_SLOTS];
        rows = pipe_band_rows(p, b);
        for (r = 0; r < rows; r++) {
            JSAMPROW rp = band + (long)r * p->rowbytes;
            if (jpeg_read_scanlines(jb->dec[i], &rp, 1) != 1) {
                pipe_fail(p, 0, i);
                return NULL;
            }
        }

        pipe_lock(p);
        p->dec_prod[i] = b + 1;
        pipe_bcast(p);
        pipe_unlock(p);
    }
    cpu1 = de_tcpu_ms();
    p->cpu_dec[i] = (cpu1 >= cpu0) ? (cpu1 - cpu0) : 0;
    return NULL;
}

static void *de_enc_worker(void *arg)
{
    de_th_arg_t *a = (de_th_arg_t *)arg;
    de_pipe_t *p = a->p;
    de_job_t *jb = p->jb;
    int b, r;
    unsigned long cpu0, cpu1;

    pipe_lock(p);
    while (!p->start && !p->abort)
        pipe_wait(p);
    if (p->abort) {
        pipe_unlock(p);
        return NULL;
    }
    pipe_unlock(p);

    jb->jerr_enc.jmp = jb->jmp_enc;
    if (setjmp(jb->jmp_enc) != 0) {
        pipe_fail(p, 1, 0);
        return NULL;
    }

    cpu0 = de_tcpu_ms();
    for (b = 0; b < p->total_bands; b++) {
        unsigned char *band;
        int rows;
        pipe_lock(p);
        while (!p->abort && p->out_ready <= b)
            pipe_wait(p);
        if (p->abort) {
            pipe_unlock(p);
            return NULL;
        }
        pipe_unlock(p);

        band = p->out_slot[b % DE_BAND_SLOTS];
        rows = pipe_band_rows(p, b);
        for (r = 0; r < rows; r++) {
            JSAMPROW op = band + (long)r * p->rowbytes;
            if (jpeg_write_scanlines(jb->enc, &op, 1) != 1) {
                pipe_fail(p, 1, 0);
                return NULL;
            }
        }

        pipe_lock(p);
        p->enc_cons = b + 1;
        pipe_bcast(p);
        pipe_unlock(p);
    }

    /* 写最后缓冲的扫描线 + EOI，仍在编码线程里完成（错误直接 longjmp 到本线程） */
    jpeg_finish_compress(jb->enc);
    cpu1 = de_tcpu_ms();
    p->cpu_enc = (cpu1 >= cpu0) ? (cpu1 - cpu0) : 0;
    return NULL;
}

static void pipe_free(de_pipe_t *p)
{
    int i, k;
    if (!p)
        return;
    for (i = 0; i < 4; i++) {
        for (k = 0; k < DE_BAND_SLOTS; k++) {
            if (p->dec_slot[i][k]) {
                free(p->dec_slot[i][k]);
                p->dec_slot[i][k] = NULL;
            }
        }
    }
    for (k = 0; k < DE_BAND_SLOTS; k++) {
        if (p->out_slot[k]) {
            free(p->out_slot[k]);
            p->out_slot[k] = NULL;
        }
    }
    if (p->cv_ok && pthread_cond_destroy)
        (void)pthread_cond_destroy(p->cv);
    if (p->mu_ok && pthread_mutex_destroy)
        (void)pthread_mutex_destroy(p->mu);
    free(p);
}

static de_pipe_t *pipe_alloc(de_job_t *jb, const a7r4_de_io_t *io,
                             int n, int mode, int width, int height)
{
    de_pipe_t *p;
    size_t band_bytes;
    int i, k;

    p = (de_pipe_t *)calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->jb = jb;
    p->n = n;
    p->mode = mode;
    p->width = width;
    p->height = height;
    p->rowbytes = (long)width * 3L;
    p->total_bands = (height + DE_BAND_ROWS - 1) / DE_BAND_ROWS;
    band_bytes = (size_t)p->rowbytes * DE_BAND_ROWS;
    for (i = 0; i < n; i++) {
        for (k = 0; k < DE_BAND_SLOTS; k++) {
            p->dec_slot[i][k] = (unsigned char *)malloc(band_bytes);
            if (!p->dec_slot[i][k]) {
                de_tr(io, "C_PIPE_NOMEM", i);
                pipe_free(p);
                return NULL;
            }
        }
    }
    for (k = 0; k < DE_BAND_SLOTS; k++) {
        p->out_slot[k] = (unsigned char *)malloc(band_bytes);
        if (!p->out_slot[k]) {
            de_tr(io, "C_PIPE_NOMEM", 4);
            pipe_free(p);
            return NULL;
        }
    }
    if (pthread_mutex_init && pthread_cond_init &&
        pthread_mutex_init(p->mu, NULL) == 0) {
        p->mu_ok = 1;
        if (pthread_cond_init(p->cv, NULL) == 0)
            p->cv_ok = 1;
    }
    return p;
}

/* 运行流水线。threads=1 时启线程；创建失败或 pthread 不可用则回退单线程。
 * 返回 A7R4_DE_ERR_OK / DECODE / ENCODE。线程全部 join 后才返回，
 * 所以调用方（以及顶层 setjmp 的 fail 路径）可以安全释放 pipe。 */
static int de_pipe_run(de_pipe_t *p, int want_threads,
                       const a7r4_de_io_t *io,
                       a7r4_de_progress_fn prog, void *prog_ctx)
{
    de_job_t *jb = p->jb;
    int n = p->n, mode = p->mode, width = p->width, height = p->height;
    int b, i, r, rc = A7R4_DE_ERR_OK;
    int threaded = 0;
    unsigned long wall0 = a7r3_now_ms(), cpu0 = de_tcpu_ms(), cpu1;

    if (want_threads && p->mu_ok && p->cv_ok &&
        pthread_create && pthread_join) {
        unsigned char attr_mem[A7R_DE_ATTR_BYTES] __attribute__((aligned(8)));
        int attr_ok = 0;
        int created = 1;
        if (pthread_attr_init && pthread_attr_setstacksize &&
            pthread_attr_init(attr_mem) == 0) {
            attr_ok = 1;
            (void)pthread_attr_setstacksize(attr_mem, A7R_DE_TH_STACK);
        }
        for (i = 0; i < n; i++) {
            p->arg[i].p = p;
            p->arg[i].idx = i;
            if ((*pthread_create)(&p->th_dec[i], attr_ok ? attr_mem : NULL,
                                  de_dec_worker, &p->arg[i]) != 0) {
                created = 0;
                break;
            }
            p->th_dec_ok[i] = 1;
        }
        if (created) {
            p->arg[4].p = p;
            p->arg[4].idx = 0;
            if ((*pthread_create)(&p->th_enc, attr_ok ? attr_mem : NULL,
                                  de_enc_worker, &p->arg[4]) == 0)
                p->th_enc_ok = 1;
            else
                created = 0;
        }
        if (attr_ok && pthread_attr_destroy)
            (void)pthread_attr_destroy(attr_mem);

        pipe_lock(p);
        p->start = 1;
        if (!created)
            p->abort = 1;
        pipe_bcast(p);
        pipe_unlock(p);

        if (!created) {
            for (i = 0; i < n; i++)
                if (p->th_dec_ok[i])
                    (void)(*pthread_join)(p->th_dec[i], NULL);
            if (p->th_enc_ok)
                (void)(*pthread_join)(p->th_enc, NULL);
            /* 全部线程已退出且未读任何扫描线，重置状态走单线程回退 */
            for (i = 0; i < 4; i++) {
                p->th_dec_ok[i] = 0;
                p->dec_prod[i] = p->dec_cons[i] = 0;
            }
            p->th_enc_ok = 0;
            p->out_ready = p->enc_cons = 0;
            p->start = p->abort = 0;
            p->enc_err = 0;
            for (i = 0; i < 4; i++)
                p->dec_err[i] = 0;
        } else {
            threaded = 1;
            de_tr(io, "C_MT", 1);
        }
    }
    if (!threaded)
        de_tr(io, "C_MT", 0);

    if (!threaded) {
        /* 单线程回退：libjpeg 错误直接 longjmp 到顶层 setjmp → fail 释放 pipe */
        for (i = 0; i < n; i++)
            jb->jerr[i].jmp = jb->jmp;
        jb->jerr_enc.jmp = jb->jmp;
    }

    for (b = 0; b < p->total_bands; b++) {
        int slot = b % DE_BAND_SLOTS;
        int rows = pipe_band_rows(p, b);

        if (threaded) {
            pipe_lock(p);
            while (!p->abort) {
                int ready = (b < p->enc_cons + DE_BAND_SLOTS);
                for (i = 0; i < n; i++) {
                    if (p->dec_prod[i] <= b)
                        ready = 0;
                }
                if (ready)
                    break;
                pipe_wait(p);
            }
            if (p->abort) {
                pipe_unlock(p);
                break;
            }
            pipe_unlock(p);
        } else {
            for (i = 0; i < n; i++) {
                unsigned char *band = p->dec_slot[i][slot];
                int bad = 0;
                jb->phase = 0;
                for (r = 0; r < rows; r++) {
                    JSAMPROW rp = band + (long)r * p->rowbytes;
                    if (jpeg_read_scanlines(jb->dec[i], &rp, 1) != 1) {
                        bad = 1;
                        break;
                    }
                }
                if (bad) {
                    rc = A7R4_DE_ERR_DECODE;
                    break;
                }
            }
            if (rc != A7R4_DE_ERR_OK)
                break;
        }

        /* 主线程混合这一 band */
        for (r = 0; r < rows; r++) {
            const unsigned char *srcrow[4];
            unsigned char *out = p->out_slot[slot] + (long)r * p->rowbytes;
            for (i = 0; i < n; i++)
                srcrow[i] = p->dec_slot[i][slot] + (long)r * p->rowbytes;
            de_blend_row(out, srcrow, n, width, mode);
        }

        if (threaded) {
            pipe_lock(p);
            p->out_ready = b + 1;
            for (i = 0; i < n; i++)
                p->dec_cons[i] = b + 1;
            pipe_bcast(p);
            pipe_unlock(p);
        } else {
            unsigned char *band = p->out_slot[slot];
            int bad = 0;
            jb->phase = 1;
            for (r = 0; r < rows; r++) {
                JSAMPROW op = band + (long)r * p->rowbytes;
                if (jpeg_write_scanlines(jb->enc, &op, 1) != 1) {
                    bad = 1;
                    break;
                }
            }
            if (bad) {
                rc = A7R4_DE_ERR_ENCODE;
                break;
            }
        }

        if (b == 0)
            de_tr(io, "C_ROW0", 1);
        if (((b + 1) & 3) == 0 || b == p->total_bands - 1) {
            int done = (b + 1) * DE_BAND_ROWS;
            if (done > height)
                done = height;
            if (prog)
                prog(prog_ctx, 0, done * 1000 / height);
            if (io->idle)
                io->idle(io->ctx);
        }
    }

    if (threaded) {
        if (p->abort) {
            pipe_lock(p);
            pipe_bcast(p);
            pipe_unlock(p);
        }
        for (i = 0; i < n; i++) {
            if (p->th_dec_ok[i])
                (void)(*pthread_join)(p->th_dec[i], NULL);
        }
        if (p->th_enc_ok)
            (void)(*pthread_join)(p->th_enc, NULL);
        if (p->abort) {
            rc = p->enc_err ? A7R4_DE_ERR_ENCODE : A7R4_DE_ERR_DECODE;
        } else if (jb->wr.failed) {
            rc = A7R4_DE_ERR_IO;
        }
        for (i = 0; i < n; i++)
            jb->jerr[i].jmp = jb->jmp;
        jb->jerr_enc.jmp = jb->jmp;
        cpu1 = de_tcpu_ms();
        p->cpu_blend = (cpu1 >= cpu0) ? (cpu1 - cpu0) : 0;
        p->wall_ms = a7r3_now_ms() - wall0;
        de_tr(io, "C_DC0", (long)p->cpu_dec[0]);
        de_tr(io, "C_DC1", (long)p->cpu_dec[1]);
        de_tr(io, "C_EC", (long)p->cpu_enc);
        de_tr(io, "C_BC", (long)p->cpu_blend);
        de_tr(io, "C_WALL", (long)p->wall_ms);
    } else if (rc == A7R4_DE_ERR_OK) {
        jb->phase = 1;
        jpeg_finish_compress(jb->enc);
        if (jb->wr.failed)
            rc = A7R4_DE_ERR_IO;
    }
    if (rc != A7R4_DE_ERR_OK)
        de_tr(io, "C_PIPE_RC", (long)rc);
    return rc;
}

int a7r4_de_compose(const a7r4_de_io_t *io,
                    const char *const *in_paths, int n,
                    int mode, int quality,
                    const char *exif_src_path,
                    const char *out_path,
                    a7r4_de_progress_fn prog, void *prog_ctx)
{
    int i, rc = A7R4_DE_ERR_OK;
    int src_w = 0, src_h = 0;
    de_job_t *volatile jb = NULL;
    de_pipe_t *volatile pipe = NULL;

    a7r4_de_core_out_bytes = 0;
    if (mode == A7R4_DE_MODE_SCREEN)
        de_blend_lut_init();
    if (!io || !in_paths || !out_path || n < A7R4_DE_MIN_IMG || n > A7R4_DE_MAX_IMG ||
        mode < 0 || mode >= A7R4_DE_MODE_COUNT || quality < 1 || quality > 100)
        return A7R4_DE_ERR_PARAM;

    jb = (de_job_t *)calloc(1, sizeof(de_job_t));
    if (!jb)
        return A7R4_DE_ERR_NOMEM;
    for (i = 0; i < 4; i++) {
        jb->fd_in[i] = -1;
        jb->rd[i].fd = -1;
    }
    jb->out_fd = -1;
    jb->wr.fd = -1;
    jb->wr.io = io;

    if (setjmp(jb->jmp) != 0) {
        /* libjpeg 错误路径（fatal error / 写失败）统一从这里收尾。
         * 注意：多线程运行期间工作线程错误不会 longjmp 到这里；
         * 此时线程已 join，pipe 可安全释放。 */
        if (jb->wr.failed)
            rc = A7R4_DE_ERR_IO;
        else if (jb->phase == 1)
            rc = A7R4_DE_ERR_ENCODE;
        else
            rc = A7R4_DE_ERR_DECODE;
        goto fail;
    }

    /* ---- 打开 N 张输入并初始化解码器 ---- */
    for (i = 0; i < n; i++) {
        struct jpeg_decompress_struct *d;
        de_tr(io, "C_OPEN", i);
        jb->rd[i].buf = (unsigned char *)malloc(DE_RDBUF_SIZE);
        if (!jb->rd[i].buf) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
        jb->rd[i].io = io;
        jb->rd[i].fd = io->open_rd(io->ctx, in_paths[i]);
        jb->fd_in[i] = jb->rd[i].fd;
        if (jb->rd[i].fd < 0) { rc = A7R4_DE_ERR_OPEN; goto fail; }
        de_tr(io, "C_OPENED", jb->rd[i].fd);

        d = (struct jpeg_decompress_struct *)calloc(1, sizeof(struct jpeg_decompress_struct));
        if (!d) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
        jb->dec[i] = d;
        de_jerr_setup(&jb->jerr[i], jb->jmp);
        d->err = &jb->jerr[i].pub;
        de_tr(io, "C_DALLOC", i);
        jpeg_create_decompress(d);
        de_tr(io, "C_CREATE", i);
        jb->dec_created[i] = 1;

        memset(&jb->src[i], 0, sizeof(jb->src[i]));
        jb->src[i].pub.init_source = de_jsrc_init;
        jb->src[i].pub.fill_input_buffer = de_jsrc_fill;
        jb->src[i].pub.skip_input_data = de_jsrc_skip;
        jb->src[i].pub.resync_to_restart = jpeg_resync_to_restart;
        jb->src[i].pub.term_source = de_jsrc_term;
        jb->src[i].rd = &jb->rd[i];
        d->src = &jb->src[i].pub;
        de_jsrc_init(d);

        jb->phase = 0;
        de_tr(io, "C_HDR_B", i);
        if (jpeg_read_header(d, TRUE) != JPEG_HEADER_OK) {
            rc = A7R4_DE_ERR_DECODE;
            goto fail;
        }
        de_tr(io, "C_INIT", 0);
        if (d->progressive_mode) {
            rc = A7R4_DE_ERR_DECODE;
            goto fail;
        }
        if (d->image_width <= 0 || d->image_height <= 0 || d->num_components != 3) {
            rc = A7R4_DE_ERR_DECODE;
            goto fail;
        }
        if (i == 0) {
            src_w = (int)d->image_width;
            src_h = (int)d->image_height;
            de_tr(io, "C_DIMW", (long)src_w);
            de_tr(io, "C_DIMH", (long)src_h);
            de_tr(io, "C_MCU", (long)16 << 16 | 16);
        } else if ((int)d->image_width != src_w || (int)d->image_height != src_h) {
            rc = A7R4_DE_ERR_MISMATCH;
            goto fail;
        }
        d->out_color_space = JCS_RGB;
        d->dct_method = JDCT_IFAST;
        d->do_fancy_upsampling = FALSE;
        d->do_block_smoothing = FALSE;
        /* 只解 1/4 DCT 系数块直接输出 1/4 像素，省掉 15/16 的 IDCT 与混合写入 */
        d->scale_num = 1;
        d->scale_denom = DE_DEC_SCALE_DENOM;
        jpeg_start_decompress(d);
        if (d->output_components != 3 || d->output_width <= 0 || d->output_height <= 0) {
            rc = A7R4_DE_ERR_DECODE;
            goto fail;
        }
        if (i == 0) {
            jb->width = (int)d->output_width;
            jb->height = (int)d->output_height;
            de_tr(io, "C_OUTW", (long)jb->width);
            de_tr(io, "C_OUTH", (long)jb->height);
        } else if ((int)d->output_width != jb->width || (int)d->output_height != jb->height) {
            rc = A7R4_DE_ERR_MISMATCH;
            goto fail;
        }
        jb->rowbuf[i] = (JSAMPLE *)malloc((size_t)jb->width * 3u);
        if (!jb->rowbuf[i]) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
    }

    jb->outrow = (JSAMPLE *)malloc((size_t)jb->width * 3u);
    if (!jb->outrow) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
    de_tr(io, "C_SIMD", (long)jsimd_can_idct_ifast());
    de_tr(io, "C_CPU", de_cpu_diag());
    de_tr(io, "C_BANDOK", 1);

    if (exif_src_path && exif_src_path[0])
        jb->exif = de_load_exif(io, exif_src_path, &jb->exif_len);
    de_tr(io, "C_EXIF", jb->exif_len);

    jb->out_fd = io->open_wr(io->ctx, out_path, 0);
    if (jb->out_fd < 0) { rc = A7R4_DE_ERR_OPEN; goto fail; }
    de_tr(io, "C_OUT", jb->out_fd);

    jb->wr.io = io;
    jb->wr.fd = jb->out_fd;
    jb->wr.exif = jb->exif;
    jb->wr.exif_len = jb->exif_len;

    /* ---- 初始化 libjpeg-turbo 编码器 ---- */
    {
        struct jpeg_compress_struct *e = (struct jpeg_compress_struct *)calloc(1, sizeof(struct jpeg_compress_struct));
        if (!e) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
        jb->enc = e;
        de_jerr_setup(&jb->jerr_enc, jb->jmp);
        e->err = &jb->jerr_enc.pub;
        jpeg_create_compress(e);
        jb->enc_created = 1;
        e->image_width = (JDIMENSION)jb->width;
        e->image_height = (JDIMENSION)jb->height;
        e->input_components = 3;
        e->in_color_space = JCS_RGB;
        jpeg_set_defaults(e);
        jpeg_set_quality(e, quality, TRUE);
        e->dct_method = JDCT_IFAST;
        /* 索尼 A7R4 原厂 JPEG 是 4:2:2 (Y 2x1, Cb/Cr 1x1) 且无 APP0 JFIF；
         * 相机回看对 4:2:0/APP0 结构可能报“无法显示”，这里强制对齐原厂。 */
        e->write_JFIF_header = FALSE;
        if (e->num_components >= 3) {
            e->comp_info[0].h_samp_factor = 2;
            e->comp_info[0].v_samp_factor = 1;
            e->comp_info[1].h_samp_factor = 1;
            e->comp_info[1].v_samp_factor = 1;
            e->comp_info[2].h_samp_factor = 1;
            e->comp_info[2].v_samp_factor = 1;
        }

        memset(&jb->dst, 0, sizeof(jb->dst));
        jb->dst.pub.init_destination = de_jdst_init;
        jb->dst.pub.empty_output_buffer = de_jdst_empty;
        jb->dst.pub.term_destination = de_jdst_term;
        jb->dst.wr = &jb->wr;
        e->dest = &jb->dst.pub;

        jb->phase = 1;
        de_tr(io, "C_ENC", 0);
        jpeg_start_compress(e, TRUE);
    }

    /* ---- 解码 -> 混合 -> 编码 流水线 ---- */
    pipe = pipe_alloc(jb, io, n, mode, jb->width, jb->height);
    if (!pipe) {
        rc = A7R4_DE_ERR_NOMEM;
        goto fail;
    }
    rc = de_pipe_run(pipe, 1, io, prog, prog_ctx);
    pipe_free(pipe);
    pipe = NULL;
    if (rc != A7R4_DE_ERR_OK)
        goto fail_finish;

    de_tr(io, "C_DECODE_DONE", 1);
    if (prog)
        prog(prog_ctx, 0, 1000);

    /* 编码器已在编码线程里 finish；这里销毁并关闭 */
    jb->phase = 1;
    if (jb->enc_created && jb->enc) {
        jpeg_destroy_compress(jb->enc);
        jb->enc_created = 0;
    }
    if (jb->enc) { free(jb->enc); jb->enc = NULL; }

    if (jb->wr.failed) { rc = A7R4_DE_ERR_IO; goto fail_finish; }

    jb->phase = 0;
    for (i = 0; i < n; i++) {
        jb->jerr[i].jmp = jb->jmp;
        jpeg_finish_decompress(jb->dec[i]);
        jpeg_destroy_decompress(jb->dec[i]);
        jb->dec_created[i] = 0;
    }

    io->close(io->ctx, jb->out_fd);
    jb->out_fd = -1;
    for (i = 0; i < n; i++) {
        if (jb->fd_in[i] >= 0) {
            io->close(io->ctx, jb->fd_in[i]);
            jb->fd_in[i] = -1;
            jb->rd[i].fd = -1;
        }
    }
    for (i = 0; i < 4; i++) {
        if (jb->dec[i]) { free(jb->dec[i]); jb->dec[i] = NULL; }
        if (jb->rowbuf[i]) { free(jb->rowbuf[i]); jb->rowbuf[i] = NULL; }
        if (jb->rd[i].buf) { free(jb->rd[i].buf); jb->rd[i].buf = NULL; }
    }
    if (jb->outrow) free(jb->outrow);
    if (jb->exif) free(jb->exif);
    free(jb);
    if (prog)
        prog(prog_ctx, 1, 1000);
    return A7R4_DE_ERR_OK;

fail_finish:
    pipe_free(pipe);
    pipe = NULL;
fail:
    pipe_free(pipe);
    de_tr(io, "C_FAIL", (long)rc);
    if (jb->enc_created && jb->enc) {
        jpeg_destroy_compress(jb->enc);
        jb->enc_created = 0;
    }
    if (jb->enc) { free(jb->enc); jb->enc = NULL; }
    for (i = 0; i < n; i++) {
        if (jb->dec_created[i] && jb->dec[i]) {
            jpeg_destroy_decompress(jb->dec[i]);
            jb->dec_created[i] = 0;
        }
        if (jb->dec[i]) { free(jb->dec[i]); jb->dec[i] = NULL; }
        if (jb->rowbuf[i]) { free(jb->rowbuf[i]); jb->rowbuf[i] = NULL; }
    }
    if (jb->out_fd >= 0)
        io->close(io->ctx, jb->out_fd);
    for (i = 0; i < n; i++) {
        if (jb->fd_in[i] >= 0)
            io->close(io->ctx, jb->fd_in[i]);
    }
    for (i = 0; i < 4; i++) {
        if (jb->rd[i].buf) free(jb->rd[i].buf);
    }
    if (jb->outrow) free(jb->outrow);
    if (jb->exif) free(jb->exif);
    free(jb);
    return rc;
}

/* ---------------- JPEG 尺寸探测 ---------------- */

int a7r4_de_probe_dims(const a7r4_de_io_t *io, const char *path, int *out_w, int *out_h)
{
    de_rd_t r;
    unsigned char sbuf[4096];
    unsigned char m[2];
    int guard;

    if (!io || !path || !out_w || !out_h)
        return A7R4_DE_ERR_PARAM;
    memset(&r, 0, sizeof(r));
    r.io = io;
    r.buf = sbuf;
    r.cap = (long)sizeof(sbuf);
    r.fd = io->open_rd(io->ctx, path);
    if (r.fd < 0)
        return A7R4_DE_ERR_OPEN;
    if (de_read_exact(&r, m, 2) != 0 || m[0] != 0xff || m[1] != 0xd8)
        goto bad;
    for (guard = 0; guard < 128; guard++) {
        unsigned char mk;
        unsigned char lb[2];
        long seglen;
        if (de_read_exact(&r, m, 2) != 0 || m[0] != 0xff)
            goto bad;
        while (m[1] == 0xff) {
            if (de_read_exact(&r, m, 1) != 0)
                goto bad;
        }
        mk = m[1];
        if (mk == 0xd9 || mk == 0xda)
            goto bad;
        if ((mk >= 0xd0 && mk <= 0xd7) || mk == 0x01)
            continue;
        if (de_read_exact(&r, lb, 2) != 0)
            goto bad;
        seglen = ((long)lb[0] << 8) | (long)lb[1];
        if (seglen < 2)
            goto bad;
        if (mk == 0xc0 || mk == 0xc1 || mk == 0xc2) {
            unsigned char sof[7];
            if (seglen < 9 || de_read_exact(&r, sof, 7) != 0)
                goto bad;
            *out_h = (int)(((unsigned)sof[1] << 8) | sof[2]);
            *out_w = (int)(((unsigned)sof[3] << 8) | sof[4]);
            io->close(io->ctx, r.fd);
            return (*out_w > 0 && *out_h > 0) ? 0 : A7R4_DE_ERR_DECODE;
        } else {
            long skip = seglen - 2;
            unsigned char tmp[128];
            while (skip > 0) {
                long chunk = skip > (long)sizeof(tmp) ? (long)sizeof(tmp) : skip;
                if (de_read_exact(&r, tmp, chunk) != 0)
                    goto bad;
                skip -= chunk;
            }
        }
    }
bad:
    io->close(io->ctx, r.fd);
    return A7R4_DE_ERR_DECODE;
}
/* ---------------- v50: 内嵌预览 JPEG 生成 ---------------- */

typedef struct {
    struct jpeg_destination_mgr pub;
    unsigned char *buf;
    long cap;
    long len;
    int ovf;
} de_mdst_t;

static void de_mdst_init(j_compress_ptr cinfo)
{
    de_mdst_t *d = (de_mdst_t *)cinfo->dest;
    d->pub.next_output_byte = d->buf;
    d->pub.free_in_buffer = (size_t)d->cap;
    d->len = 0;
    d->ovf = 0;
}

static boolean de_mdst_empty(j_compress_ptr cinfo)
{
    de_mdst_t *d = (de_mdst_t *)cinfo->dest;
    d->ovf = 1;
    return FALSE; /* 触发 libjpeg 错误，由 setjmp 恢复 */
}

static void de_mdst_term(j_compress_ptr cinfo)
{
    de_mdst_t *d = (de_mdst_t *)cinfo->dest;
    d->len = d->cap - (long)d->pub.free_in_buffer;
}

#define DE_PRV_W 1616
#define DE_PRV_H 1080
#define DE_PRV_CAP (1024 * 1024)

int a7r4_de_make_preview(const a7r4_de_io_t *io, const char *main_path,
                         unsigned char **out_buf, long *out_len)
{
    struct jpeg_decompress_struct *d = NULL;
    struct jpeg_compress_struct *e = NULL;
    de_rd_t *rd = NULL;
    de_jsrc_t *src = NULL;
    de_mdst_t *dst = NULL;
    de_jerr_t jerr;
    char jmp[DE_JMPBUF_BYTES] __attribute__((aligned(8)));
    unsigned char *obuf = NULL;
    unsigned char *rbuf = NULL, *row0 = NULL, *row1 = NULL, *prow = NULL;
    long sw, sh;
    int rc = A7R4_DE_ERR_OK;
    int i, x, y, idx0;

    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!io || !main_path || !out_buf || !out_len)
        return A7R4_DE_ERR_PARAM;

    rd = (de_rd_t *)calloc(1, sizeof(*rd));
    src = (de_jsrc_t *)calloc(1, sizeof(*src));
    d = (struct jpeg_decompress_struct *)calloc(1, sizeof(*d));
    e = (struct jpeg_compress_struct *)calloc(1, sizeof(*e));
    dst = (de_mdst_t *)calloc(1, sizeof(*dst));
    obuf = (unsigned char *)malloc(DE_PRV_CAP);
    if (!rd || !src || !d || !e || !dst || !obuf) {
        rc = A7R4_DE_ERR_NOMEM;
        goto fail;
    }
    rd->buf = (unsigned char *)malloc(256 * 1024);
    if (!rd->buf) { rc = A7R4_DE_ERR_NOMEM; goto fail; }
    rd->cap = 256 * 1024;
    rd->io = io;
    rd->fd = io->open_rd(io->ctx, main_path);
    if (rd->fd < 0) { rc = A7R4_DE_ERR_OPEN; goto fail; }

    de_jerr_setup(&jerr, jmp);
    if (setjmp(jmp) != 0) {
        rc = A7R4_DE_ERR_DECODE;
        goto fail;
    }
    d->err = &jerr.pub;
    jpeg_create_decompress(d);
    src->rd = rd;
    src->pub.init_source = de_jsrc_init;
    src->pub.fill_input_buffer = de_jsrc_fill;
    src->pub.skip_input_data = de_jsrc_skip;
    src->pub.resync_to_restart = jpeg_resync_to_restart;
    src->pub.term_source = de_jsrc_term;
    d->src = &src->pub;
    (void)jpeg_read_header(d, TRUE);
    {
        unsigned den = 4u;
        while (den > 1u &&
               (((unsigned)d->image_width + den - 1u) / den < DE_PRV_W ||
                ((unsigned)d->image_height + den - 1u) / den < DE_PRV_H))
            den >>= 1;
        d->scale_num = 1;
        d->scale_denom = den;
    }
    d->out_color_space = JCS_RGB;
    d->dct_method = JDCT_IFAST;
    d->do_fancy_upsampling = FALSE;
    d->do_block_smoothing = FALSE;
    (void)jpeg_start_decompress(d);
    sw = (long)d->output_width;
    sh = (long)d->output_height;
    if (sw < DE_PRV_W || sh < DE_PRV_H) {
        rc = A7R4_DE_ERR_DECODE;
        goto fail;
    }
    rbuf = (unsigned char *)malloc((size_t)sw * 3u);
    row0 = (unsigned char *)malloc((size_t)sw * 3u);
    row1 = (unsigned char *)malloc((size_t)sw * 3u);
    prow = (unsigned char *)malloc((size_t)DE_PRV_W * 3u);
    if (!rbuf || !row0 || !row1 || !prow) { rc = A7R4_DE_ERR_NOMEM; goto fail; }

    /* 先读第 0 行、第 1 行 */
    {
        JSAMPROW rp = rbuf;
        if (jpeg_read_scanlines(d, &rp, 1) != 1) { rc = A7R4_DE_ERR_DECODE; goto fail; }
        memcpy(row0, rbuf, (size_t)sw * 3u);
        idx0 = 0;
        rp = rbuf;
        if (jpeg_read_scanlines(d, &rp, 1) != 1) { rc = A7R4_DE_ERR_DECODE; goto fail; }
        memcpy(row1, rbuf, (size_t)sw * 3u);
    }

    /* 初始化预览编码器（内存目的） */
    jerr.jmp = jmp;
    e->err = &jerr.pub;
    jpeg_create_compress(e);
    e->image_width = DE_PRV_W;
    e->image_height = DE_PRV_H;
    e->input_components = 3;
    e->in_color_space = JCS_RGB;
    jpeg_set_defaults(e);
    jpeg_set_quality(e, 85, TRUE);
    e->dct_method = JDCT_IFAST;
    e->write_JFIF_header = FALSE;
    if (e->num_components >= 3) {
        e->comp_info[0].h_samp_factor = 2;
        e->comp_info[0].v_samp_factor = 1;
        e->comp_info[1].h_samp_factor = 1;
        e->comp_info[1].v_samp_factor = 1;
        e->comp_info[2].h_samp_factor = 1;
        e->comp_info[2].v_samp_factor = 1;
    }
    dst->buf = obuf;
    dst->cap = DE_PRV_CAP;
    dst->pub.init_destination = de_mdst_init;
    dst->pub.empty_output_buffer = de_mdst_empty;
    dst->pub.term_destination = de_mdst_term;
    e->dest = &dst->pub;
    (void)jpeg_start_compress(e, TRUE);

    for (y = 0; y < DE_PRV_H; y++) {
        long num = (long)y * (sh - 1);
        long a = num / (DE_PRV_H - 1);
        long fr = ((num % (DE_PRV_H - 1)) << 8) / (DE_PRV_H - 1);
        unsigned char *ra, *rb;
        JSAMPROW op;
        while (idx0 < a) {
            unsigned char *tmpb = row0;
            row0 = row1;
            row1 = tmpb;
            idx0++;
            if (idx0 + 1 < sh) {
                JSAMPROW rp = rbuf;
                if (jpeg_read_scanlines(d, &rp, 1) != 1) { rc = A7R4_DE_ERR_DECODE; goto fail; }
                memcpy(row1, rbuf, (size_t)sw * 3u);
            }
        }
        ra = row0;
        rb = (a + 1 < sh) ? row1 : row0;
        for (x = 0; x < DE_PRV_W; x++) {
            long sx = ((long)x * sw) / DE_PRV_W;
            long sx2 = (sx + 1 < sw) ? sx + 1 : sx;
            int k;
            for (k = 0; k < 3; k++) {
                unsigned v0 = ((unsigned)ra[sx * 3 + k] * (256u - (unsigned)fr) +
                               (unsigned)rb[sx * 3 + k] * (unsigned)fr + 128u) >> 8;
                unsigned v1 = ((unsigned)ra[sx2 * 3 + k] * (256u - (unsigned)fr) +
                               (unsigned)rb[sx2 * 3 + k] * (unsigned)fr + 128u) >> 8;
                prow[x * 3 + k] = (unsigned char)((v0 + v1 + 1u) >> 1);
            }
        }
        op = prow;
        if (jpeg_write_scanlines(e, &op, 1) != 1) { rc = A7R4_DE_ERR_ENCODE; goto fail; }
    }
    jpeg_finish_compress(e);
    if (dst->ovf || dst->len <= 0) { rc = A7R4_DE_ERR_ENCODE; goto fail; }
    jpeg_destroy_compress(e);
    e = NULL;
    jpeg_finish_decompress(d);
    jpeg_destroy_decompress(d);
    d = NULL;

    *out_buf = obuf;
    *out_len = dst->len;
    obuf = NULL;
    rc = A7R4_DE_ERR_OK;

fail:
    if (d) {
        /* 若仍处于解压状态，忽略错误直接销毁 */
        jpeg_destroy_decompress(d);
    }
    if (e) jpeg_destroy_compress(e);
    if (rd) {
        if (rd->fd >= 0 && io) io->close(io->ctx, rd->fd);
        if (rd->buf) free(rd->buf);
        free(rd);
    }
    if (src) free(src);
    if (dst) free(dst);
    if (rbuf) free(rbuf);
    if (row0) free(row0);
    if (row1) free(row1);
    if (prow) free(prow);
    if (obuf) free(obuf);
    return rc;
}
