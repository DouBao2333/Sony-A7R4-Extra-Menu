/* a7r4_de_ghost.c — 双重曝光残影帧解码。
 *
 * 优先流式解析索尼 JPEG 的 APP2/MPF 索引，直接跳到内嵌的 1616x1080 预览图
 * 解码（比整张 60MP 快约 36 倍）；没有预览时回退到整张解码。
 * 所有 SD 读取都按 4KB 小块进行（与已验证的合成读文件路径一致）。
 */
#include "a7r4_de_ghost.h"
#include "a7r4_fb.h"
#include "picojpeg.h"
#include "a7r4_de_fs.h"
#include "a7r3_sys.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define G_MAX_W 640
#define G_MAX_H 480
#define G_RDBUF 4096

extern unsigned char pjpeg_decode_init_0(pjpeg_image_info_t *pInfo,
                                         pjpeg_need_bytes_callback_t cb,
                                         void *data, unsigned char reduce);
extern unsigned char pjpeg_decode_mcu_0(void);

static uint16_t g_gh[G_MAX_W * G_MAX_H];
static unsigned char g_io[G_RDBUF];
static int g_gw, g_ghh, g_gh_x0, g_gh_y0;
static volatile int g_gh_active;
static int g_hdr_seeked;

typedef struct {
    int fd;
    int eof;
    int err;
    long pos, len, remain;   /* remain: -1 = 读到文件尾；>=0 = 本次最多再读这么多字节 */
} gh_rd_t;

static unsigned char gh_need(unsigned char *pBuf, unsigned char size,
                             unsigned char *pBytes, void *data)
{
    gh_rd_t *r = (gh_rd_t *)data;
    long want = (long)size, got = 0;
    if (r->err) {
        *pBytes = 0;
        return 0x20;
    }
    while (got < want) {
        long avail;
        if (r->pos >= r->len) {
            long n, ask;
            if (r->eof)
                break;
            ask = G_RDBUF;
            if (r->remain >= 0 && ask > r->remain)
                ask = r->remain;
            if (ask <= 0) {
                r->eof = 1;
                break;
            }
            n = a7r4_de_fs_read(r->fd, g_io, ask);
            if (n <= 0) {
                r->eof = 1;
                if (n < 0)
                    r->err = 1;
                break;
            }
            if (r->remain >= 0)
                r->remain -= n;
            r->pos = 0;
            r->len = n;
        }
        avail = r->len - r->pos;
        if (avail > want - got)
            avail = want - got;
        memcpy(pBuf + got, g_io + r->pos, (size_t)avail);
        r->pos += avail;
        got += avail;
    }
    *pBytes = (unsigned char)got;
    return got == 0 ? 0x20 : 0;
}

static uint32_t rd16(const unsigned char *p, int le)
{
    return le ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8))
              : (((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static uint32_t rd32(const unsigned char *p, int le)
{
    return le ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                 ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
              : (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                 ((uint32_t)p[2] << 8) | (uint32_t)p[3]);
}

static int gh_read_exact(int fd, unsigned char *b, int n)
{
    int got = 0;
    while (got < n) {
        long ask = n - got;
        long r;
        if (ask > G_RDBUF) ask = G_RDBUF;
        r = a7r4_de_fs_read(fd, b + got, ask);
        if (r <= 0)
            return got;
        got += (int)r;
    }
    return got;
}

static long gh_skip(int fd, long n, unsigned char c)
{
    while (n > 0) {
        long ask = n > G_RDBUF ? G_RDBUF : n;
        long r = a7r4_de_fs_read(fd, g_io, ask);
        if (r <= 0)
            return -1;
        (void)c;
        n -= r;
    }
    return 0;
}

/* 流式遍历 JPEG 段；遇到 APP2/MPF 就返回内嵌大预览的偏移和长度。
 * 返回 0 成功（*pos_out = 当前 fd 位置），-1 没找到。 */
static int ghost_find_preview(int fd, long *pv_off, long *pv_size, long *pos_out)
{
    unsigned char h[2];
    long pos = 0;
    int seg;

    if (gh_read_exact(fd, h, 2) != 2 || h[0] != 0xFF || h[1] != 0xD8)
        return -1;
    pos = 2;
    for (seg = 0; seg < 64; seg++) {
        unsigned m, len;
        long payload_pos, payload;
        if (gh_read_exact(fd, h, 2) != 2) { *pos_out = pos; return -1; }
        pos += 2;
        if (h[0] != 0xFF) { *pos_out = pos; return -1; }
        m = h[1];
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7))
            continue;
        if (m == 0xDA) { *pos_out = pos; return -1; }
        if (gh_read_exact(fd, h, 2) != 2) { *pos_out = pos; return -1; }
        pos += 2;
        len = ((unsigned)h[0] << 8) | (unsigned)h[1];
        if (len < 2) { *pos_out = pos; return -1; }
        payload = (long)len - 2;
        payload_pos = pos;
        if (m == 0xE2 && payload >= 32 && payload <= 1024) {
            unsigned char buf[1030];
            int pl = (int)payload;
            if (gh_read_exact(fd, buf, pl) != pl) { *pos_out = pos; return -1; }
            pos += pl;
            if (buf[0] == 'M' && buf[1] == 'P' && buf[2] == 'F' && buf[3] == 0) {
                const unsigned char *t = buf + 4;
                const unsigned char *tend = buf + pl;
                int le, be, ifd, cnt, k;
                uint32_t mpoff = 0, mpcnt = 0;
                le = (t[0] == 'I' && t[1] == 'I');
                be = (t[0] == 'M' && t[1] == 'M');
                if (le || be) {
                    ifd = (int)rd32(t + 4, le);
                    if (ifd >= 8 && t + ifd + 2 <= tend) {
                        cnt = (int)rd16(t + ifd, le);
                        if (t + ifd + 2 + cnt * 12 <= tend) {
                            for (k = 0; k < cnt; k++) {
                                const unsigned char *e = t + ifd + 2 + k * 12;
                                if (rd16(e, le) == 0xB002) {
                                    mpcnt = rd32(e + 4, le);
                                    mpoff = rd32(e + 8, le);
                                    break;
                                }
                            }
                        }
                    }
                }
                if (mpcnt >= 32 && mpoff > 0 && t + mpoff + 32 <= tend) {
                    int num = (int)(mpcnt / 16u);
                    int j;
                    if (num > 8) num = 8;
                    for (j = 1; j < num; j++) {
                        const unsigned char *e = t + mpoff + j * 16;
                        uint32_t sz = rd32(e + 4, le);
                        uint32_t off = rd32(e + 8, le);
                        if (sz >= 16000u && sz <= 4000000u && off > 0u) {
                            *pv_off = (payload_pos + 4) + (long)off;
                            *pv_size = (long)sz;
                            *pos_out = pos;
                            return 0;
                        }
                    }
                }
            }
        } else {
            if (gh_skip(fd, payload, 0) != 0) { *pos_out = pos; return -1; }
            pos += payload;
        }
    }
    *pos_out = pos;
    return -1;
}

void a7r4_de_ghost_off(void)
{
    g_gh_active = 0;
    a7r4_fb_ghost_clear();
}

void a7r4_de_ghost_pause(void)
{
    g_gh_active = 0;
    a7r4_fb_ghost_suspend();
}

int a7r4_de_ghost_active(void)
{
    return g_gh_active;
}

int a7r4_de_ghost_load(const char *path, int weight)
{
    gh_rd_t r;
    pjpeg_image_info_t info;
    unsigned char st;
    int iw, ih, gw, gh, x0, y0, mx, my;
    int mcu_w, mcu_h, mcx, mcy;
    int used_prev = 0;
    unsigned long t0;

    if (!path || weight <= 0 || weight > 15)
        return -1;
    t0 = a7r3_now_ms();
    a7r3_log_str("A7R4_GH_ENTER\n");
    if (!a7r4_fb_ready() && a7r4_fb_init() != 0)
        return -2;

    memset(&r, 0, sizeof(r));
    memset(&info, 0, sizeof(info));
    r.fd = a7r4_de_fs_open_rd(path);
    if (r.fd < 0) {
        a7r3_log_str("A7R4_GH_OPENFAIL\n");
        return -3;
    }

    {
        long pv_off = 0, pv_size = 0, cur_pos = 0;
        unsigned char eo[2];
        int ok = 0;
        if (ghost_find_preview(r.fd, &pv_off, &pv_size, &cur_pos) == 0 &&
            pv_off >= cur_pos && pv_size >= 4) {
            /* 只在预览图确实完整（末尾为 JPEG EOI）时解码；相机还在写卡时
             * 直接返回让上层重试，绝不在这里回退去解 60MP 整图，避免卡死。 */
            if (a7r4_de_fs_seek(r.fd, pv_off + pv_size - 2) == 0 &&
                gh_read_exact(r.fd, eo, 2) == 2 &&
                eo[0] == 0xFF && eo[1] == 0xD9 &&
                a7r4_de_fs_seek(r.fd, pv_off) == 0) {
                ok = 1;
                g_hdr_seeked = 1;
            }
        }
        if (!ok) {
            a7r4_de_fs_close(r.fd);
            return -6;
        }
        r.pos = 0;
        r.len = 0;
        r.eof = 0;
        r.remain = pv_size;
        used_prev = 1;
    }

    st = pjpeg_decode_init_0(&info, gh_need, &r, 1);
    if (st != 0 || info.m_width <= 0 || info.m_height <= 0 ||
        !info.m_pMCUBufR || !info.m_pMCUBufG || !info.m_pMCUBufB ||
        info.m_MCUSPerRow <= 0 || info.m_MCUSPerCol <= 0) {
        a7r4_de_fs_close(r.fd);
        return -4;
    }
    iw = info.m_width;
    ih = info.m_height;
    mcu_w = info.m_MCUWidth;
    mcu_h = info.m_MCUHeight;
    mcx = info.m_MCUSPerRow;
    mcy = info.m_MCUSPerCol;

    if (iw >= ih) {
        gw = G_MAX_W;
        gh = (int)((long)G_MAX_W * ih / iw) & ~1;
    } else {
        gh = G_MAX_H;
        gw = (int)((long)G_MAX_H * iw / ih) & ~1;
    }
    if (gw < 2) gw = 2;
    if (gh < 2) gh = 2;
    if (gw > G_MAX_W) gw = G_MAX_W;
    if (gh > G_MAX_H) gh = G_MAX_H;
    x0 = (640 - gw) / 2;
    y0 = (480 - gh) / 2;

    g_gh_active = 0;
    memset(g_gh, 0, (size_t)gw * (size_t)gh * sizeof(uint16_t));

    for (my = 0; my < mcy; my++) {
        for (mx = 0; mx < mcx; mx++) {
            int idx[4], ns = 1, k;
            int rr = 0, gg = 0, bb = 0;
            int tx, ty;
            st = pjpeg_decode_mcu_0();
            if (st != 0) {
                a7r4_de_fs_close(r.fd);
                a7r4_fb_ghost_clear();
                return -5;
            }
            {
                int bx, by;
                ns = 0;
                for (by = 0; by < (mcu_h == 16 ? 2 : 1); by++)
                    for (bx = 0; bx < (mcu_w == 16 ? 2 : 1); bx++)
                        idx[ns++] = by * 128 + bx * 64;
                if (ns > 4) ns = 4;
            }
            for (k = 0; k < ns; k++) {
                rr += info.m_pMCUBufR[idx[k]];
                gg += info.m_pMCUBufG[idx[k]];
                bb += info.m_pMCUBufB[idx[k]];
            }
            rr /= ns; gg /= ns; bb /= ns;
            {
                uint16_t col = (uint16_t)((((unsigned)rr >> 4) << 12) |
                                          (((unsigned)gg >> 4) << 8) |
                                          (((unsigned)bb >> 4) << 4));
                int xs = (int)((long)mx * gw / mcx);
                int xe = (int)((long)(mx + 1) * gw / mcx);
                int ys = (int)((long)my * gh / mcy);
                int ye = (int)((long)(my + 1) * gh / mcy);
                if (xe <= xs) xe = xs + 1;
                if (ye <= ys) ye = ys + 1;
                if (xe > gw) xe = gw;
                if (ye > gh) ye = gh;
                for (ty = ys; ty < ye; ty++)
                    for (tx = xs; tx < xe; tx++)
                        g_gh[ty * gw + tx] = col;
            }
        }
    }
    a7r4_de_fs_close(r.fd);
    if (used_prev)
        a7r4_de_fs_jrn(g_hdr_seeked ? "A7R4_GH_DECODED_PREV_S\n" : "A7R4_GH_DECODED_PREV\n");
    else
        a7r4_de_fs_jrn("A7R4_GH_DECODED_FULL\n");

    g_gw = gw;
    g_ghh = gh;
    g_gh_x0 = x0;
    g_gh_y0 = y0;
    g_gh_active = 1;
    a7r4_fb_ghost_set(g_gh, gw, gh, x0, y0, weight);
    a7r4_de_fs_jrn("A7R4_GH_SET\n");
    a7r3_log_hex("A7R4_GH_SEEKED=", (unsigned long)g_hdr_seeked);
    a7r3_log_hex("A7R4_GH_T=", a7r3_now_ms() - t0);
    a7r3_log_hex("A7R4_GHOST_LOAD=", ((unsigned long)gw << 20) | ((unsigned long)gh << 8) | (unsigned long)weight);
    return 0;
}
