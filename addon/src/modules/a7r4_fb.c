/*
 * a7r4_fb.c — A7R4 (FW 1.20) display surface manager + playback AF reticle.
 *
 * v2 (crash isolation): only the two 0x96000-byte linear units (type
 * 0004092e) from /proc/udm/dmm_units are mapped and used as flipA/flipB.
 * The 32MB graphics-arena render-surface scan is DISABLED: a camera reboot
 * happened ~1s after install, when the periodic arena scan was running.
 */
#include "a7r4_fb.h"
#include "a7r3_fb.h"
#include "a7r3_pb_focus.h"
#include "a7r3_sys.h"

#define LIBOBJ_IOCTL_GOT  0x013a17fcUL
#define FB_UNIT_TYPE_FLIP 0x0004092eUL
#define FB_UNIT_SIZE      A7R4_FB_BYTES
#define FB_FALLBACK_FLIP_A 0x22a87000UL
#define FB_FALLBACK_FLIP_B 0x22b1d000UL

#define PB_PX_MAX 640u
#define AI_PX_MAX 1024u
#define PB_SUPPRESS_GRACE_MS 300u

extern int a7r4_ai_allow_osd_stamp(void) __attribute__((weak));

typedef int (*ioctl_fn)(int fd, unsigned long req, unsigned long arg);

struct fb_map {
    void *base;
    unsigned long len;
};

static int g_mem_fd = -1;
static int g_fb_ok;
static struct fb_map g_map_a, g_map_b;
static volatile uint16_t *g_flip_va;
static volatile uint16_t *g_flip_vb;

static char g_ubuf[16384];

/* ---- ioctl hook state ---- */
static volatile unsigned long *g_ioctl_got;
static ioctl_fn g_orig_ioctl;

/* Fast tear-free RAM-backed rectangular overlay (e.g. Wi-Fi QR card) */
static volatile int g_ov_active;
static volatile int g_ov_updating;
static volatile int g_ov_in_ioctl;
static unsigned g_ov_x, g_ov_y, g_ov_w, g_ov_h;
static const uint16_t *volatile g_ov_src;
static uint16_t g_ov_saved[560u * 360u];
static int g_ov_has_saved;

/* ---- reticle state ---- */
struct pb_px {
    uint16_t x;
    uint16_t y;
    uint16_t orig;
    uint16_t drawn;
};
static struct pb_px g_pb_px[PB_PX_MAX];
static volatile unsigned g_pb_px_cnt;
static volatile int g_pb_box_active;
static volatile int g_pb_in_ioctl;
static volatile int g_pb_updating;
static volatile int g_pb_stamp_abort;
static volatile int g_pb_suppress;
static volatile unsigned g_pb_suppress_ms;
static int g_pb_cur_cx = -1;
static int g_pb_cur_cy = -1;
static int g_pb_cur_hw = -1;
static int g_pb_cur_hh = -1;
static int g_pb_cur_style = -1;

/* ---- live-view AI box state ---- */
static struct pb_px g_ai_px[AI_PX_MAX];
static volatile unsigned g_ai_px_cnt;
static volatile int g_ai_box_active;
static volatile int g_ai_in_ioctl;
static volatile int g_ai_updating;
static volatile int g_ai_stamp_abort;
static int g_ai_cur_cx = -1, g_ai_cur_cy = -1, g_ai_cur_hw = -1, g_ai_cur_hh = -1;
static int g_ai_cur_cls = -1, g_ai_cur_locked = -1;

/* ---- double-exposure ghost overlay ---- */
static inline unsigned lin_off(unsigned x, unsigned y);
static volatile const uint16_t *g_ghost_src;
static volatile int g_ghost_on;
static volatile int g_ghost_busy;
static int g_ghost_w, g_ghost_h, g_ghost_x0, g_ghost_y0, g_ghost_wt;
static volatile unsigned g_fb_hook_hits;
static volatile unsigned g_fb_stamp_cnt;
static volatile unsigned g_fb_last_req;
static volatile int g_ghost_sampled;
static volatile int g_ghost_fmt;
static volatile unsigned g_ghost_zlow, g_ghost_zhigh;
static uint16_t g_bg_a, g_bg_b;
static volatile unsigned g_ghost_px0, g_ghost_px1, g_ghost_px2, g_ghost_px3;
static volatile unsigned g_ghost_set_ms;
static unsigned long g_flips[2];
static volatile int g_vdf_installed;
static volatile unsigned g_vdf_hits;

#define GH_FMT_LOW_A   1
#define GH_FMT_HIGH_A  2

static uint16_t ghost_pack_px(int fmt, uint16_t s, unsigned alpha)
{
    unsigned r = ((unsigned)s >> 12) & 15u;
    unsigned g = ((unsigned)s >> 8) & 15u;
    unsigned b = ((unsigned)s >> 4) & 15u;
    if (fmt == GH_FMT_HIGH_A)
        return (uint16_t)(((alpha & 15u) << 12) | (r << 8) | (g << 4) | b);
    return (uint16_t)((r << 12) | (g << 8) | (b << 4) | (alpha & 15u));
}

static void ghost_wait_idle(void)
{
    int spin;
    for (spin = 0; spin < 50 && g_ghost_busy; spin++)
        a7r3_nanosleep_ms(1u);
}

static void ghost_erase(void)
{
    const uint16_t *src = (const uint16_t *)g_ghost_src;
    int w = g_ghost_w, h = g_ghost_h;
    int x0 = g_ghost_x0, y0 = g_ghost_y0;
    int tx, ty;
    int fmt = g_ghost_fmt;

    if (!g_fb_ok || !src || w <= 0 || h <= 0 || fmt == 0)
        return;
    if (x0 < 0 || y0 < 0 || x0 + w > (int)A7R4_FB_W || y0 + h > (int)A7R4_FB_H)
        return;
    for (ty = 0; ty < h; ty++) {
        for (tx = 0; tx < w; tx++) {
            uint16_t stamp = ghost_pack_px(fmt, src[ty * w + tx], (unsigned)g_ghost_wt);
            unsigned off = lin_off((unsigned)(x0 + tx), (unsigned)(y0 + ty));
            if (g_flip_va[off] == stamp) g_flip_va[off] = 0u;
            if (g_flip_vb[off] == stamp) g_flip_vb[off] = 0u;
        }
    }
    a7r3_dsb();
}

static void ghost_stamp(void)
{
    const uint16_t *src = (const uint16_t *)g_ghost_src;
    int w = g_ghost_w, h = g_ghost_h;
    int x0 = g_ghost_x0, y0 = g_ghost_y0;
    int tx, ty, fmt;
    unsigned wa = 0u, wb = 0u;

    if (!g_fb_ok || !src || !g_ghost_on || g_ov_active || w <= 0 || h <= 0)
        return;
    if (x0 < 0 || y0 < 0 || x0 + w > (int)A7R4_FB_W || y0 + h > (int)A7R4_FB_H)
        return;
    if (g_ghost_busy)
        return;
    g_ghost_busy = 1;
    a7r3_dsb();
    if (!g_ghost_sampled) {
        g_bg_a = g_flip_va[lin_off(8u, 472u)];
        g_bg_b = g_flip_vb[lin_off(8u, 472u)];
        g_ghost_fmt = GH_FMT_LOW_A;
        g_ghost_sampled = 1;
    }
    fmt = g_ghost_fmt ? g_ghost_fmt : GH_FMT_LOW_A;
    g_ghost_px0 = g_flip_va[lin_off(320u, 240u)];
    g_ghost_px1 = g_flip_vb[lin_off(320u, 240u)];
    g_ghost_px2 = g_flip_va[lin_off(10u, 10u)];
    g_ghost_px3 = g_flip_vb[lin_off(630u, 470u)];
    for (ty = 0; ty < h; ty++) {
        for (tx = 0; tx < w; tx++) {
            uint16_t stamp = ghost_pack_px(fmt, src[ty * w + tx], (unsigned)g_ghost_wt);
            unsigned off = lin_off((unsigned)(x0 + tx), (unsigned)(y0 + ty));
            uint16_t da = g_flip_va[off];
            uint16_t db = g_flip_vb[off];
            if (((da & 15u) == 0u) || (da == g_bg_a)) { g_flip_va[off] = stamp; wa++; }
            if (((db & 15u) == 0u) || (db == g_bg_b)) { g_flip_vb[off] = stamp; wb++; }
        }
    }
    g_ghost_zlow = wa;
    g_ghost_zhigh = wb;
    a7r3_dsb();
    g_fb_stamp_cnt++;
    g_ghost_busy = 0;
    a7r3_dsb();
}

void a7r4_fb_ghost_set(const uint16_t *src, int w, int h, int x0, int y0, int weight)
{
    if (weight < 1) weight = 1;
    if (weight > 14) weight = 14;
    g_ghost_on = 0;
    a7r3_dsb();
    ghost_wait_idle();
    ghost_erase();
    g_ghost_sampled = 0;
    g_ghost_fmt = 0;
    g_ghost_src = src;
    g_ghost_w = w;
    g_ghost_h = h;
    g_ghost_x0 = x0;
    g_ghost_y0 = y0;
    g_ghost_wt = weight;
    a7r3_dsb();
    g_ghost_set_ms = a7r3_now_ms();
    g_ghost_on = (src != NULL) ? 1 : 0;
    a7r3_dsb();
}

void a7r4_fb_ghost_suspend(void)
{
    g_ghost_on = 0;
    a7r3_dsb();
}

void a7r4_fb_ghost_clear(void)
{
    g_ghost_on = 0;
    a7r3_dsb();
    ghost_wait_idle();
    ghost_erase();
    g_ghost_src = NULL;
    g_ghost_w = g_ghost_h = 0;
    g_ghost_wt = 0;
    a7r3_dsb();
}

void a7r4_fb_diag_reset(void)
{
    g_fb_hook_hits = 0u;
    g_fb_stamp_cnt = 0u;
    g_fb_last_req = 0u;
    g_ghost_sampled = 0;
    g_ghost_fmt = 0;
    g_ghost_zlow = 0u;
    g_ghost_zhigh = 0u;
    g_ghost_px0 = g_ghost_px1 = g_ghost_px2 = g_ghost_px3 = 0u;
    a7r3_dsb();
}

void a7r4_fb_diag(unsigned long out[12])
{
    if (!out)
        return;
    out[0] = g_ioctl_got ? 1u : 0u;
    out[1] = g_fb_hook_hits;
    out[2] = g_fb_stamp_cnt;
    out[3] = g_ghost_zlow;
    out[4] = g_ghost_zhigh;
    out[5] = (unsigned long)g_ghost_fmt;
    out[6] = g_ghost_px0;
    out[7] = g_ghost_px1;
    out[8] = g_ghost_px2;
    out[9] = g_ghost_px3;
    out[10] = g_flips[0];
    out[11] = g_flips[1];
}

void a7r4_fb_ghost_refresh(void)
{
    if (g_ioctl_got)
        return;
    if (g_ghost_on && !g_ov_active && (unsigned)(a7r3_now_ms() - g_ghost_set_ms) >= 180u)
        ghost_stamp();
}

int a7r4_fb_vdf_hook_installed(void)
{
    return g_vdf_installed;
}

unsigned a7r4_fb_vdf_hook_hits(void)
{
    return g_vdf_hits;
}

#define LIBOBJ_VSLOT_OSD      0x0138447cUL
#define LIBOBJ_VSLOT_OSD_ORIG 0x00766cf9UL
#define LIBOBJ_OSD_WRAP_FN    0x00766cf8UL

typedef int (*osd_update_fn)(void *p0, void *p1, void *p2);
static unsigned long g_vsl_obj_base;

__attribute__((noinline))
static int vdf_osd_update_wrap(void *p0, void *p1, void *p2)
{
    osd_update_fn orig;
    int rc;
    orig = (osd_update_fn)(uintptr_t)(g_vsl_obj_base + LIBOBJ_OSD_WRAP_FN + 1UL);
    rc = orig(p0, p1, p2);
    if (g_fb_ok && g_ghost_on && g_ghost_src && !g_ov_active) {
        g_vdf_hits++;
        ghost_stamp();
    }
    return rc;
}

int a7r4_fb_install_vdf_hook(void)
{
    unsigned long obj_base, slot_va, page, cur;
    volatile unsigned long *slot;
    long rc;

    if (g_vdf_installed)
        return 0;
    a7r3_log_str("A7R4_FB_VT_BEGIN\n");
    obj_base = a7r3_mod_base("/libObj.so");
    if (!obj_base) {
        a7r3_log_str("A7R4_FB_VT_ERR=base\n");
        return -1;
    }
    slot_va = obj_base + LIBOBJ_VSLOT_OSD;
    slot = (volatile unsigned long *)(uintptr_t)slot_va;
    cur = *slot;
    a7r3_log_hex("A7R4_FB_VT_CUR=", cur);
    if (cur != obj_base + LIBOBJ_VSLOT_OSD_ORIG) {
        a7r3_log_str("A7R4_FB_VT_ERR=mismatch\n");
        return -2;
    }
    page = slot_va & ~0xfffUL;
    rc = a7r3_sys3(125L /* mprotect */, (long)page, 0x1000L, 7L);
    if (rc != 0) {
        a7r3_log_hex("A7R4_FB_VT_MP=", (unsigned long)rc);
        return -3;
    }
    g_vsl_obj_base = obj_base;
    *slot = (unsigned long)(uintptr_t)&vdf_osd_update_wrap;
    a7r3_dsb();
    (void)a7r3_sys3(125L /* mprotect */, (long)page, 0x1000L, 3L);
    a7r3_dsb();
    g_vdf_installed = 1;
    a7r3_log_hex("A7R4_FB_VT_OK=", (unsigned long)(uintptr_t)&vdf_osd_update_wrap);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Surface discovery                                                   */
/* ------------------------------------------------------------------ */

static int read_file_small(const char *path, char *buf, int max)
{
    int fd = a7r3_open(path, A7R3_O_RDONLY, 0);
    int n = 0;
    if (fd < 0)
        return -1;
    while (n < max - 1) {
        long r = a7r3_read(fd, buf + n, (size_t)(max - 1 - n));
        if (r <= 0)
            break;
        n += (int)r;
    }
    a7r3_close(fd);
    buf[n] = 0;
    return n;
}

static int hex_n(const char *s, int len, unsigned long *out)
{
    unsigned long v = 0;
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

/* Parse /proc/udm/dmm_units: find the two 0x96000 flip units. */
static unsigned find_units(unsigned long *flips, unsigned max_flips)
{
    int n = read_file_small("/proc/udm/dmm_units", g_ubuf, (int)sizeof(g_ubuf));
    int pos = 0;
    unsigned nf = 0;

    if (n <= 0)
        return 0;
    while (pos < n) {
        int e = pos, i, t = 0;
        int ts[10], tl[10];
        unsigned long addr = 0, size = 0, type = 0;
        while (e < n && g_ubuf[e] != '\n')
            e++;
        i = pos;
        while (i < e && t < 10) {
            int s;
            while (i < e && (g_ubuf[i] == ' ' || g_ubuf[i] == '\t' || g_ubuf[i] == '\r'))
                i++;
            if (i >= e)
                break;
            s = i;
            while (i < e && g_ubuf[i] != ' ' && g_ubuf[i] != '\t' && g_ubuf[i] != '\r')
                i++;
            ts[t] = s;
            tl[t] = i - s;
            t++;
        }
        if (t >= 10 &&
            hex_n(g_ubuf + ts[8], tl[8], &addr) &&
            hex_n(g_ubuf + ts[9], tl[9], &size) &&
            hex_n(g_ubuf + ts[1], tl[1], &type)) {
            if (size == FB_UNIT_SIZE && type == FB_UNIT_TYPE_FLIP && addr != 0UL && nf < max_flips) {
                unsigned k;
                int dup = 0;
                for (k = 0u; k < nf; k++)
                    if (flips[k] == addr) dup = 1;
                if (!dup)
                    flips[nf++] = addr;
            }
        }
        pos = e + 1;
    }
    return nf;
}

static void *map_region(unsigned long pa, unsigned long size, struct fb_map *slot)
{
    unsigned long base = pa & ~0xfffUL;
    unsigned long off = pa - base;
    unsigned long len = (off + size + 0xfffUL) & ~0xfffUL;
    void *m;

    if (g_mem_fd < 0 || !slot || slot->base)
        return NULL;
    m = a7r3_mmap2(NULL, (size_t)len, A7R3_PROT_READ | A7R3_PROT_WRITE,
                   A7R3_MAP_SHARED, g_mem_fd, base >> 12);
    if (!m)
        return NULL;
    slot->base = m;
    slot->len = len;
    return (void *)((char *)m + off);
}

static void unmap_region(struct fb_map *slot)
{
    if (slot && slot->base) {
        a7r3_munmap(slot->base, slot->len);
        slot->base = NULL;
        slot->len = 0u;
    }
}

static inline unsigned lin_off(unsigned x, unsigned y)
{
    return y * A7R4_FB_W + x;
}

int a7r4_fb_init(void)
{
    unsigned long flips[4], t;
    unsigned nf;

    if (g_fb_ok)
        return 0;
    if (g_mem_fd < 0) {
        g_mem_fd = a7r3_open("/dev/mem", A7R3_O_RDWR_SYNC, 0);
        if (g_mem_fd < 0) {
            a7r3_log_hex("A7R4_FB_ERR mem=", (unsigned long)(long)g_mem_fd);
            return -1;
        }
    }
    nf = find_units(flips, 4u);
    a7r3_log_hex("A7R4_FB_UNITS=", (unsigned long)nf);
    if (nf < 2u) {
        flips[0] = FB_FALLBACK_FLIP_A;
        flips[1] = FB_FALLBACK_FLIP_B;
    }
    if (flips[0] > flips[1]) {
        t = flips[0];
        flips[0] = flips[1];
        flips[1] = t;
    }
    g_flips[0] = flips[0];
    g_flips[1] = flips[1];
    a7r3_log_hex("A7R4_FB_FLIPA=", flips[0]);
    a7r3_log_hex("A7R4_FB_FLIPB=", flips[1]);

    g_flip_va = (volatile uint16_t *)map_region(flips[0], FB_UNIT_SIZE, &g_map_a);
    g_flip_vb = (volatile uint16_t *)map_region(flips[1], FB_UNIT_SIZE, &g_map_b);
    if (!g_flip_va || !g_flip_vb) {
        a7r3_log_str("A7R4_FB_ERR map_flip\n");
        unmap_region(&g_map_a);
        unmap_region(&g_map_b);
        g_flip_va = g_flip_vb = NULL;
        return -2;
    }
    g_fb_ok = 1;
    a7r3_dsb();
    a7r3_log_str("A7R4_FB_READY\n");
    return 0;
}

int a7r4_fb_ready(void)
{
    return g_fb_ok;
}

void a7r4_fb_close(void)
{
    g_pb_box_active = 0;
    g_pb_px_cnt = 0u;
    g_ai_box_active = 0;
    g_ai_px_cnt = 0u;
    unmap_region(&g_map_a);
    unmap_region(&g_map_b);
    g_flip_va = NULL;
    g_flip_vb = NULL;
    if (g_mem_fd >= 0) {
        a7r3_close(g_mem_fd);
        g_mem_fd = -1;
    }
    g_fb_ok = 0;
}

/* ------------------------------------------------------------------ */
/* Reticle drawing (flipA + flipB only)                                */
/* ------------------------------------------------------------------ */

static void pb_set_px(int x, int y, uint16_t color)
{
    unsigned i, n = g_pb_px_cnt;
    if (x < 0 || x >= (int)A7R4_FB_W || y < 0 || y >= (int)A7R4_FB_H)
        return;
    for (i = 0u; i < n; i++) {
        if ((int)g_pb_px[i].x == x && (int)g_pb_px[i].y == y) {
            g_pb_px[i].drawn = color;
            return;
        }
    }
    if (n < PB_PX_MAX) {
        g_pb_px[n].x = (uint16_t)x;
        g_pb_px[n].y = (uint16_t)y;
        g_pb_px[n].orig = 0u;
        g_pb_px[n].drawn = color;
        g_pb_px_cnt = n + 1u;
    }
}

static void pb_fill_rect_list(int x0, int y0, int w, int h, uint16_t color)
{
    int dx, dy;
    for (dy = 0; dy < h; dy++)
        for (dx = 0; dx < w; dx++)
            pb_set_px(x0 + dx, y0 + dy, color);
}

#define PB_COL_FG A7R4_RGBA4444(2, 15, 4, 15)
#define PB_COL_BG A7R4_RGBA4444(0, 0, 0, 14)

static inline int pb_is_reticle_color(uint16_t c)
{
    return (c == PB_COL_FG || c == PB_COL_BG);
}

static void pb_build_reticle(int cx, int cy, int hw, int hh, int style)
{
    uint16_t col_fg = PB_COL_FG;
    uint16_t col_bg = PB_COL_BG;
    int x0 = cx - hw, y0 = cy - hh;
    int x1 = cx + hw, y1 = cy + hh;
    int arm = 9;
    int t = 2;

    if (arm > hw)
        arm = hw;
    if (arm > hh)
        arm = hh;
    g_pb_px_cnt = 0u;

    if (style == 1) {
        int w = 2 * hw + 1;
        int h = 2 * hh + 1;
        pb_fill_rect_list(x0 - 1, y0 - 1, w + 2, t + 2, col_bg);
        pb_fill_rect_list(x0 - 1, y1 - 2, w + 2, t + 2, col_bg);
        pb_fill_rect_list(x0 - 1, y0 - 1, t + 2, h + 2, col_bg);
        pb_fill_rect_list(x1 - 2, y0 - 1, t + 2, h + 2, col_bg);

        pb_fill_rect_list(x0, y0, w, t, col_fg);
        pb_fill_rect_list(x0, y1 - 1, w, t, col_fg);
        pb_fill_rect_list(x0, y0, t, h, col_fg);
        pb_fill_rect_list(x1 - 1, y0, t, h, col_fg);
        return;
    }

    pb_fill_rect_list(x0 - 1, y0 - 1, arm + 2, t + 2, col_bg);
    pb_fill_rect_list(x0 - 1, y0 - 1, t + 2, arm + 2, col_bg);
    pb_fill_rect_list(x1 - arm, y0 - 1, arm + 2, t + 2, col_bg);
    pb_fill_rect_list(x1 - 1, y0 - 1, t + 2, arm + 2, col_bg);
    pb_fill_rect_list(x0 - 1, y1 - 1, arm + 2, t + 2, col_bg);
    pb_fill_rect_list(x0 - 1, y1 - arm, t + 2, arm + 2, col_bg);
    pb_fill_rect_list(x1 - arm, y1 - 1, arm + 2, t + 2, col_bg);
    pb_fill_rect_list(x1 - 1, y1 - arm, t + 2, arm + 2, col_bg);
    pb_fill_rect_list(cx - 2, cy - 2, 4, 4, col_bg);

    pb_fill_rect_list(x0, y0, arm, t, col_fg);
    pb_fill_rect_list(x0, y0, t, arm, col_fg);
    pb_fill_rect_list(x1 - arm + 1, y0, arm, t, col_fg);
    pb_fill_rect_list(x1 - 1, y0, t, arm, col_fg);
    pb_fill_rect_list(x0, y1 - 1, arm, t, col_fg);
    pb_fill_rect_list(x0, y1 - arm + 1, t, arm, col_fg);
    pb_fill_rect_list(x1 - arm + 1, y1 - 1, arm, t, col_fg);
    pb_fill_rect_list(x1 - 1, y1 - arm + 1, t, arm, col_fg);
    pb_fill_rect_list(cx - 1, cy - 1, 2, 2, col_fg);
}

static void pb_stamp_pixels(int refresh_orig)
{
    unsigned i, n = g_pb_px_cnt;
    int wrote = 0;
    if (!g_fb_ok || !n)
        return;
    for (i = 0u; i < n; i++) {
        unsigned x, y, off;
        uint16_t cur, curb, drawn;
        if ((i & 31u) == 0u && g_pb_stamp_abort) {
            if (wrote)
                a7r3_dsb();
            return;
        }
        x = g_pb_px[i].x;
        y = g_pb_px[i].y;
        off = lin_off(x, y);
        cur = g_flip_va[off];
        curb = g_flip_vb[off];
        drawn = g_pb_px[i].drawn;
        if (refresh_orig) {
            /* Never latch our own reticle colors as background orig, so a
             * partial GPU blit or dial redraw cannot leave ghost color blocks. */
            if (curb != drawn && !pb_is_reticle_color(curb))
                g_pb_px[i].orig = curb;
            else if (cur != drawn && !pb_is_reticle_color(cur))
                g_pb_px[i].orig = cur;
        }
        /* Dirty-write only: zero uncached writes when buffers are already
         * intact, while immediately healing any single clipped pixel. */
        if (cur != drawn) {
            g_flip_va[off] = drawn;
            wrote = 1;
        }
        if (curb != drawn) {
            g_flip_vb[off] = drawn;
            wrote = 1;
        }
    }
    if (wrote)
        a7r3_dsb();
}

static int pb_px_nibble_close(uint16_t a, uint16_t b, int tol)
{
    unsigned shift;
    for (shift = 0u; shift < 16u; shift += 4u) {
        int d = (int)((a >> shift) & 0x0fu) - (int)((b >> shift) & 0x0fu);
        if (d < 0)
            d = -d;
        if (d > tol)
            return 0;
    }
    return 1;
}

static int pb_box_sample_state(void)
{
    unsigned n = g_pb_px_cnt;
    unsigned k;
    int intact = 1, overlay = 0, restored = 0;

    if (!g_fb_ok || !g_pb_box_active || n == 0u)
        return 0;
    for (k = 0u; k <= 8u; k++) {
        unsigned idx = (k == 8u) ? (n - 1u) : ((k * (n - 1u)) >> 3);
        unsigned off = (unsigned)g_pb_px[idx].y * A7R4_FB_W + (unsigned)g_pb_px[idx].x;
        uint16_t d = g_pb_px[idx].drawn;
        uint16_t o = g_pb_px[idx].orig;
        uint16_t ca = g_flip_va[off];
        uint16_t cb = g_flip_vb[off];
        if (ca != d) {
            intact = 0;
            if (pb_px_nibble_close(ca, o, 1))
                restored = 1;
            else
                overlay = 1;
        }
        if (cb != d) {
            intact = 0;
            if (pb_px_nibble_close(cb, o, 1))
                restored = 1;
            else
                overlay = 1;
        }
    }
    if (intact)
        return 1;
    if (overlay)
        return 3;
    if (restored)
        return 2;
    return 3;
}

static int pb_suppress_hold(int st)
{
    if (!g_pb_suppress)
        return 0;
    if ((unsigned)(a7r3_now_ms() - g_pb_suppress_ms) < PB_SUPPRESS_GRACE_MS)
        return 1;
    if (st == 1 || st == 2) {
        g_pb_suppress = 0;
        a7r3_dsb();
        return 0;
    }
    return 1;
}

void a7r4_fb_pb_box_suppress(void)
{
    if (!g_fb_ok || !g_pb_box_active)
        return;
    g_pb_suppress = 1;
    g_pb_suppress_ms = a7r3_now_ms();
    a7r3_dsb();
}

int a7r4_fb_pb_box_is_suppressed(void)
{
    return g_pb_suppress;
}

int a7r4_fb_pb_box_is_active(void)
{
    return g_pb_box_active;
}

void a7r4_fb_pb_box_native_draw(void)
{
    int st;

    if (!g_fb_ok || !g_pb_box_active || g_pb_updating)
        return;
    st = pb_box_sample_state();
    if (pb_suppress_hold(st))
        return;
    if (st == 2 || st == 3)
        pb_stamp_pixels(1);
    else if (st == 1)
        pb_stamp_pixels(0);
    a7r3_dsb();
}

void a7r4_fb_pb_box_hide(void)
{
    unsigned i, n;
    int spin, pass;

    if (!g_pb_box_active && g_pb_px_cnt == 0u)
        return;
    g_pb_suppress = 0;
    g_pb_stamp_abort = 1;
    g_pb_updating = 1;
    g_pb_box_active = 0;
    a7r3_dsb();
    for (spin = 0; spin < 500 && g_pb_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);

    n = g_pb_px_cnt;
    if (g_fb_ok && n) {
        for (pass = 0; pass < 3; pass++) {
            int dirty = 0;
            for (i = 0u; i < n; i++) {
                unsigned x = g_pb_px[i].x;
                unsigned y = g_pb_px[i].y;
                unsigned off = lin_off(x, y);
                uint16_t drawn = g_pb_px[i].drawn;
                uint16_t orig = g_pb_px[i].orig;
                if (g_flip_va[off] == drawn) { g_flip_va[off] = orig; dirty = 1; }
                if (g_flip_vb[off] == drawn) { g_flip_vb[off] = orig; dirty = 1; }
            }
            a7r3_dsb();
            if (!dirty)
                break;
            a7r3_nanosleep_ms(1u);
        }
        a7r3_nanosleep_ms(2u);
        for (i = 0u; i < n; i++) {
            unsigned x = g_pb_px[i].x;
            unsigned y = g_pb_px[i].y;
            unsigned off = lin_off(x, y);
            uint16_t drawn = g_pb_px[i].drawn;
            uint16_t orig = g_pb_px[i].orig;
            if (g_flip_va[off] == drawn) g_flip_va[off] = orig;
            if (g_flip_vb[off] == drawn) g_flip_vb[off] = orig;
        }
        a7r3_dsb();
    }
    g_pb_px_cnt = 0u;
    g_pb_cur_cx = -1;
    g_pb_cur_cy = -1;
    g_pb_cur_hw = -1;
    g_pb_cur_hh = -1;
    g_pb_cur_style = -1;
    a7r3_dsb();
    g_pb_stamp_abort = 0;
    g_pb_updating = 0;
    a7r3_dsb();
}

void a7r4_fb_pb_box_show(int cx, int cy, int half_w, int half_h, int style)
{
    int spin;

    if (cx < 0)
        cx = 0;
    else if (cx >= (int)A7R4_FB_W)
        cx = (int)A7R4_FB_W - 1;
    if (cy < 0)
        cy = 0;
    else if (cy >= (int)A7R4_FB_H)
        cy = (int)A7R4_FB_H - 1;
    if (half_w < 4)
        half_w = 4;
    if (half_h < 4)
        half_h = 4;
    if (!g_fb_ok && a7r4_fb_init() != 0)
        return;

    if (g_pb_suppress &&
        (g_pb_cur_cx != cx || g_pb_cur_cy != cy ||
         g_pb_cur_hw != half_w || g_pb_cur_hh != half_h ||
         g_pb_cur_style != style)) {
        g_pb_suppress = 0;
        a7r3_dsb();
    }

    if (g_pb_box_active &&
        g_pb_cur_cx == cx && g_pb_cur_cy == cy &&
        g_pb_cur_hw == half_w && g_pb_cur_hh == half_h &&
        g_pb_cur_style == style) {
        int st = pb_box_sample_state();
        if (pb_suppress_hold(st))
            return;
        g_pb_updating = 1;
        a7r3_dsb();
        for (spin = 0; spin < 40 && g_pb_in_ioctl; spin++)
            a7r3_nanosleep_ms(1u);
        /* Refresh orig only when buffer genuinely changed; when st == 1 still
         * run dirty-write-only repair to catch any non-sampled clipped pixel. */
        pb_stamp_pixels(st == 2 || st == 3);
        g_pb_updating = 0;
        a7r3_dsb();
        return;
    }

    a7r4_fb_pb_box_hide();
    g_pb_updating = 1;
    a7r3_dsb();
    for (spin = 0; spin < 20 && g_pb_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);
    pb_build_reticle(cx, cy, half_w, half_h, style);
    pb_stamp_pixels(1);
    g_pb_cur_cx = cx;
    g_pb_cur_cy = cy;
    g_pb_cur_hw = half_w;
    g_pb_cur_hh = half_h;
    g_pb_cur_style = style;
    a7r3_dsb();
    g_pb_box_active = 1;
    a7r3_dsb();
    g_pb_updating = 0;
    a7r3_dsb();
}

static void fb_blit_rect_u32(volatile uint16_t *dst_fb, unsigned x0, unsigned y0,
                             unsigned w, unsigned h, const uint16_t *src)
{
    unsigned row, col, w2 = w >> 1;
    for (row = 0u; row < h; row++) {
        volatile uint32_t *d32 = (volatile uint32_t *)(dst_fb + (y0 + row) * A7R4_FB_W + x0);
        const uint32_t *s32 = (const uint32_t *)(src + row * w);
        for (col = 0u; col < w2; col++)
            d32[col] = s32[col];
    }
}

static void fb_save_rect_u32(volatile uint16_t *src_fb, unsigned x0, unsigned y0,
                             unsigned w, unsigned h, uint16_t *dst)
{
    unsigned row, col, w2 = w >> 1;
    for (row = 0u; row < h; row++) {
        const volatile uint32_t *s32 = (const volatile uint32_t *)(src_fb + (y0 + row) * A7R4_FB_W + x0);
        uint32_t *d32 = (uint32_t *)(dst + row * w);
        for (col = 0u; col < w2; col++)
            d32[col] = s32[col];
    }
}

void a7r4_fb_rect_overlay_show(unsigned x, unsigned y, unsigned w, unsigned h,
                               const uint16_t *ram_pixels)
{
    int spin;
    if (!ram_pixels || (x & 1u) || (w & 1u) || x + w > A7R4_FB_W || y + h > A7R4_FB_H ||
        w * h > (unsigned)(sizeof(g_ov_saved) / sizeof(g_ov_saved[0])))
        return;
    if (!g_fb_ok && a7r4_fb_init() != 0)
        return;

    g_ov_updating = 1;
    a7r3_dsb();
    for (spin = 0; spin < 100 && g_ov_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);

    if (!g_ov_has_saved && g_flip_va) {
        fb_save_rect_u32(g_flip_va, x, y, w, h, g_ov_saved);
        g_ov_has_saved = 1;
    }
    g_ov_x = x;
    g_ov_y = y;
    g_ov_w = w;
    g_ov_h = h;
    g_ov_src = ram_pixels;
    if (g_flip_va) fb_blit_rect_u32(g_flip_va, x, y, w, h, ram_pixels);
    if (g_flip_vb) fb_blit_rect_u32(g_flip_vb, x, y, w, h, ram_pixels);
    a7r3_dsb();
    g_ov_active = 1;
    g_ov_updating = 0;
    a7r3_dsb();
}

void a7r4_fb_rect_overlay_hide(void)
{
    int spin;
    if (!g_ov_active && !g_ov_has_saved)
        return;
    g_ov_updating = 1;
    g_ov_active = 0;
    a7r3_dsb();
    for (spin = 0; spin < 200 && g_ov_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);
    if (g_fb_ok && g_ov_has_saved) {
        if (g_flip_va) fb_blit_rect_u32(g_flip_va, g_ov_x, g_ov_y, g_ov_w, g_ov_h, g_ov_saved);
        if (g_flip_vb) fb_blit_rect_u32(g_flip_vb, g_ov_x, g_ov_y, g_ov_w, g_ov_h, g_ov_saved);
        a7r3_dsb();
    }
    g_ov_has_saved = 0;
    g_ov_src = NULL;
    g_ov_updating = 0;
    a7r3_dsb();
}

int a7r4_fb_rect_overlay_is_active(void)
{
    return g_ov_active;
}

/* ------------------------------------------------------------------ */
/* Live-view AI detection reticle overlay (flipA + flipB)              */
/* ------------------------------------------------------------------ */

static void ai_set_px(int x, int y, uint16_t color)
{
    unsigned i, n = g_ai_px_cnt;
    if (x < 0 || x >= (int)A7R4_FB_W || y < 0 || y >= (int)A7R4_FB_H)
        return;
    for (i = 0u; i < n; i++) {
        if ((int)g_ai_px[i].x == x && (int)g_ai_px[i].y == y) {
            g_ai_px[i].drawn = color;
            return;
        }
    }
    if (n < AI_PX_MAX) {
        g_ai_px[n].x = (uint16_t)x;
        g_ai_px[n].y = (uint16_t)y;
        g_ai_px[n].orig = 0u;
        g_ai_px[n].drawn = color;
        g_ai_px_cnt = n + 1u;
    }
}

static void ai_fill_rect(int x0, int y0, int w, int h, uint16_t color)
{
    int dx, dy;
    for (dy = 0; dy < h; dy++)
        for (dx = 0; dx < w; dx++)
            ai_set_px(x0 + dx, y0 + dy, color);
}

static void ai_draw_badge(int x0, int y0, int cls, uint16_t fg, uint16_t bg)
{
    static const uint8_t g_glyphs[7][5] = {
        { 0xE, 0x9, 0xE, 0x9, 0xE }, /* 1: B */
        { 0x7, 0x8, 0x8, 0x8, 0x7 }, /* 2: C */
        { 0xE, 0x9, 0xE, 0x8, 0x8 }, /* 3: P */
        { 0x9, 0x9, 0xF, 0x1, 0x1 }, /* 4: 4 */
        { 0xF, 0x8, 0xE, 0x1, 0xE }, /* 5: 5 */
        { 0x7, 0x8, 0xE, 0x9, 0x6 }, /* 6: 6 */
        { 0xF, 0x1, 0x2, 0x4, 0x4 }, /* 7: 7 */
    };
    int gi = cls - 1;
    int r, c;
    if (gi < 0 || gi >= 7)
        return;
    ai_fill_rect(x0 - 1, y0 - 1, 6, 7, bg);
    for (r = 0; r < 5; r++) {
        uint8_t row = g_glyphs[gi][r];
        for (c = 0; c < 4; c++) {
            if ((row >> (3 - c)) & 1u)
                ai_set_px(x0 + c, y0 + r, fg);
        }
    }
}

static void ai_build_reticle(int cx, int cy, int hw, int hh, int cls, int conf_pct, int locked)
{
    uint16_t col_fg;
    uint16_t col_bg = A7R4_RGBA4444(0, 0, 0, 13);
    int x0 = cx - hw, y0 = cy - hh;
    int x1 = cx + hw, y1 = cy + hh;
    int arm = 12;
    int t = 2;
    int bar_w;

    if (locked)
        col_fg = A7R4_RGBA4444(2, 15, 4, 15);   /* green: Sony Real-Time Tracking active */
    else if (cls == 1)
        col_fg = A7R4_RGBA4444(2, 15, 15, 15);  /* cyan: class 1 */
    else if (cls == 2)
        col_fg = A7R4_RGBA4444(15, 14, 1, 15);  /* yellow: class 2 */
    else if (cls == 3)
        col_fg = A7R4_RGBA4444(15, 5, 15, 15);  /* magenta: class 3 */
    else
        col_fg = A7R4_RGBA4444(15, 9, 1, 15);   /* orange: custom class */

    if (arm > hw) arm = hw;
    if (arm > hh) arm = hh;
    g_ai_px_cnt = 0u;

    ai_fill_rect(x0 - 1, y0 - 1, arm + 2, t + 2, col_bg);
    ai_fill_rect(x0 - 1, y0 - 1, t + 2, arm + 2, col_bg);
    ai_fill_rect(x1 - arm, y0 - 1, arm + 2, t + 2, col_bg);
    ai_fill_rect(x1 - 1, y0 - 1, t + 2, arm + 2, col_bg);
    ai_fill_rect(x0 - 1, y1 - 1, arm + 2, t + 2, col_bg);
    ai_fill_rect(x0 - 1, y1 - arm, t + 2, arm + 2, col_bg);
    ai_fill_rect(x1 - arm, y1 - 1, arm + 2, t + 2, col_bg);
    ai_fill_rect(x1 - 1, y1 - arm, t + 2, arm + 2, col_bg);
    ai_fill_rect(cx - 2, cy - 2, 4, 4, col_bg);

    ai_fill_rect(x0, y0, arm, t, col_fg);
    ai_fill_rect(x0, y0, t, arm, col_fg);
    ai_fill_rect(x1 - arm + 1, y0, arm, t, col_fg);
    ai_fill_rect(x1 - 1, y0, t, arm, col_fg);
    ai_fill_rect(x0, y1 - 1, arm, t, col_fg);
    ai_fill_rect(x0, y1 - arm + 1, t, arm, col_fg);
    ai_fill_rect(x1 - arm + 1, y1 - 1, arm, t, col_fg);
    ai_fill_rect(x1 - 1, y1 - arm + 1, t, arm, col_fg);
    ai_fill_rect(cx - 1, cy - 1, 2, 2, col_fg);

    if (y0 >= 10) {
        ai_draw_badge(x0 + 1, y0 - 8, cls, col_fg, col_bg);
        if (conf_pct < 0) conf_pct = 0;
        if (conf_pct > 100) conf_pct = 100;
        bar_w = (conf_pct * 24) / 100;
        if (bar_w < 2) bar_w = 2;
        ai_fill_rect(x0 + 8, y0 - 7, 26, 4, col_bg);
        ai_fill_rect(x0 + 9, y0 - 6, bar_w, 2, col_fg);
    }
}

static void ai_stamp_pixels(int refresh_orig)
{
    unsigned i, n = g_ai_px_cnt;
    if (!g_fb_ok || !n)
        return;
    for (i = 0u; i < n; i++) {
        unsigned x, y, off;
        uint16_t cur, curb, drawn;
        if ((i & 63u) == 0u && g_ai_stamp_abort) {
            a7r3_dsb();
            return;
        }
        x = g_ai_px[i].x;
        y = g_ai_px[i].y;
        off = lin_off(x, y);
        cur = g_flip_va[off];
        curb = g_flip_vb[off];
        drawn = g_ai_px[i].drawn;
        if (refresh_orig) {
            if (curb != drawn)
                g_ai_px[i].orig = curb;
            else if (cur != drawn)
                g_ai_px[i].orig = cur;
        }
        g_flip_va[off] = drawn;
        g_flip_vb[off] = drawn;
    }
    a7r3_dsb();
}

void a7r4_fb_ai_box_hide(void)
{
    unsigned i, n;
    int spin;

    if (!g_ai_box_active && g_ai_px_cnt == 0u)
        return;
    g_ai_stamp_abort = 1;
    g_ai_updating = 1;
    g_ai_box_active = 0;
    a7r3_dsb();
    for (spin = 0; spin < 200 && g_ai_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);

    n = g_ai_px_cnt;
    if (g_fb_ok && n) {
        for (i = 0u; i < n; i++) {
            unsigned off = lin_off(g_ai_px[i].x, g_ai_px[i].y);
            uint16_t drawn = g_ai_px[i].drawn;
            uint16_t orig = g_ai_px[i].orig;
            if (g_flip_va[off] == drawn) g_flip_va[off] = orig;
            if (g_flip_vb[off] == drawn) g_flip_vb[off] = orig;
        }
        a7r3_dsb();
    }
    g_ai_px_cnt = 0u;
    g_ai_cur_cx = -1;
    a7r3_dsb();
    g_ai_stamp_abort = 0;
    g_ai_updating = 0;
    a7r3_dsb();
}

void a7r4_fb_ai_box_show(int cx, int cy, int hw, int hh, int cls, int conf_pct, int locked)
{
    int spin;
    if (g_ov_active)
        return;
    if (cx < 8) cx = 8;
    else if (cx >= (int)A7R4_FB_W - 8) cx = (int)A7R4_FB_W - 9;
    if (cy < 12) cy = 12;
    else if (cy >= (int)A7R4_FB_H - 8) cy = (int)A7R4_FB_H - 9;
    if (hw < 16) hw = 16;
    if (hh < 14) hh = 14;
    if (cx - hw < 2) hw = cx - 2;
    if (cx + hw >= (int)A7R4_FB_W - 2) hw = (int)A7R4_FB_W - 3 - cx;
    if (cy - hh < 10) hh = cy - 10;
    if (cy + hh >= (int)A7R4_FB_H - 2) hh = (int)A7R4_FB_H - 3 - cy;
    if (hw < 10) hw = 10;
    if (hh < 10) hh = 10;

    if (!g_fb_ok && a7r4_fb_init() != 0)
        return;
    if (!g_ioctl_got)
        (void)a7r4_fb_install_ioctl_hook();

    if (g_ai_box_active && g_ai_cur_cx >= 0 &&
        g_ai_cur_cls == cls && g_ai_cur_locked == locked) {
        int dcx = cx - g_ai_cur_cx;
        int dcy = cy - g_ai_cur_cy;
        int dhw = hw - g_ai_cur_hw;
        int dhh = hh - g_ai_cur_hh;
        if (dcx < 0) dcx = -dcx;
        if (dcy < 0) dcy = -dcy;
        if (dhw < 0) dhw = -dhw;
        if (dhh < 0) dhh = -dhh;
        if (dcx <= 2 && dcy <= 2 && dhw <= 2 && dhh <= 2)
            return;
    }

    a7r4_fb_ai_box_hide();
    g_ai_updating = 1;
    a7r3_dsb();
    for (spin = 0; spin < 20 && g_ai_in_ioctl; spin++)
        a7r3_nanosleep_ms(1u);
    ai_build_reticle(cx, cy, hw, hh, cls, conf_pct, locked);
    ai_stamp_pixels(1);
    g_ai_cur_cx = cx;
    g_ai_cur_cy = cy;
    g_ai_cur_hw = hw;
    g_ai_cur_hh = hh;
    g_ai_cur_cls = cls;
    g_ai_cur_locked = locked;
    g_ai_box_active = 1;
    a7r3_dsb();
    g_ai_updating = 0;
    a7r3_dsb();
}

/* ------------------------------------------------------------------ */
/* GPU ioctl hook                                                      */
/* ------------------------------------------------------------------ */

__attribute__((noinline))
static int fb_ioctl_hook(int fd, unsigned long req, unsigned long arg)
{
    int rc;

    if (!g_fb_ok || (req & 0xff00u) != 0x8200u)
        return g_orig_ioctl(fd, req, arg);
    if (req == 0xc0048211UL || req == 0xc0048212UL) {
        g_fb_hook_hits++;
        g_fb_last_req = (unsigned)req;
    }
    if (g_ghost_on && a7r3_pb_focus_in_playback())
        a7r4_fb_ghost_suspend();
    if (!g_pb_box_active && !g_ov_active && !g_ai_box_active && !g_ghost_on)
        return g_orig_ioctl(fd, req, arg);
    rc = g_orig_ioctl(fd, req, arg);
    if (req == 0xc0048211UL || req == 0xc0048212UL) {
        if (g_ov_active && !g_ov_updating && g_ov_src) {
            g_ov_in_ioctl = 1;
            a7r3_dsb();
            if (g_ov_active && !g_ov_updating && g_ov_src) {
                const uint16_t *src = g_ov_src;
                if (g_flip_va) fb_blit_rect_u32(g_flip_va, g_ov_x, g_ov_y, g_ov_w, g_ov_h, src);
                if (g_flip_vb) fb_blit_rect_u32(g_flip_vb, g_ov_x, g_ov_y, g_ov_w, g_ov_h, src);
                a7r3_dsb();
            }
            g_ov_in_ioctl = 0;
            a7r3_dsb();
        } else if (g_pb_box_active && !g_pb_updating && a7r3_pb_focus_allow_stamp()) {
            g_pb_in_ioctl = 1;
            a7r3_dsb();
            if (g_pb_box_active && !g_pb_updating && a7r3_pb_focus_allow_stamp())
                a7r4_fb_pb_box_native_draw();
            g_pb_in_ioctl = 0;
            a7r3_dsb();
        } else if (g_ghost_on && !g_pb_updating && !a7r3_pb_focus_in_playback()) {
            g_pb_in_ioctl = 1;
            a7r3_dsb();
            if (g_ghost_on && !g_pb_updating && !a7r3_pb_focus_in_playback())
                ghost_stamp();
            g_pb_in_ioctl = 0;
            a7r3_dsb();
        } else if (g_ai_box_active && !g_ai_updating &&
                   a7r4_ai_allow_osd_stamp && a7r4_ai_allow_osd_stamp()) {
            g_ai_in_ioctl = 1;
            a7r3_dsb();
            if (g_ai_box_active && !g_ai_updating && a7r4_ai_allow_osd_stamp())
                ai_stamp_pixels(0);
            g_ai_in_ioctl = 0;
            a7r3_dsb();
        }
    }
    return rc;
}

int a7r4_fb_install_ioctl_hook(void)
{
    unsigned long obj_base, libc_lo, orig;
    volatile unsigned long *slot;

    if (g_ioctl_got)
        return 0;
    a7r3_log_str("A7R4_FB_IOCTL_BEGIN\n");
    obj_base = a7r3_mod_base("/libObj.so");
    libc_lo = a7r3_mod_base("/libc-2.11.2.so");
    if (!obj_base || !libc_lo)
        return -1;
    slot = (volatile unsigned long *)(obj_base + LIBOBJ_IOCTL_GOT);
    if (!a7r3_pm_writable((const void *)slot, 4u))
        return -2;
    orig = *slot;
    if (orig < libc_lo || orig > libc_lo + 0x200000UL)
        return -3;
    g_orig_ioctl = (ioctl_fn)(uintptr_t)orig;
    a7r3_dsb();
    *slot = (unsigned long)(uintptr_t)&fb_ioctl_hook;
    a7r3_dsb();
    g_ioctl_got = slot;
    a7r3_log_hex("A7R4_FB_IOCTL_HOOK=", (unsigned long)(uintptr_t)slot);
    return 0;
}

void a7r4_fb_remove_ioctl_hook(void)
{
    a7r4_fb_pb_box_hide();
    a7r4_fb_rect_overlay_hide();
    a7r4_fb_ai_box_hide();
    if (!g_ioctl_got || !g_orig_ioctl)
        return;
    *g_ioctl_got = (unsigned long)(uintptr_t)g_orig_ioctl;
    a7r3_dsb();
    a7r3_nanosleep_ms(30u);
    g_ioctl_got = NULL;
    a7r3_log_hex("A7R4_FB_IOCTL_RESTORED=", 1UL);
}