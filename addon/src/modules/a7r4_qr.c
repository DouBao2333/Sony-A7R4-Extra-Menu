/*
 * a7r4_qr.c — Freestanding ISO/IEC 18004 QR Code encoder (V1..V6, ECC-L, Byte mode)
 *             + 5x7 crisp bitmap font + RGBA4444 dual-QR overlay card renderer.
 *
 * Zero external dependencies, zero dynamic allocation, -Wall -Wextra -Werror clean.
 */
#include "a7r4_qr.h"

#define QR_RGBA(r4, g4, b4, a4) \
    ((uint16_t)((((unsigned)(r4) & 0xfu) << 12) | \
                (((unsigned)(g4) & 0xfu) << 8)  | \
                (((unsigned)(b4) & 0xfu) << 4)  | \
                ((unsigned)(a4) & 0xfu)))

/* QR Version 1..6 (ECC-L, single block for V1..V5, 2 blocks for V6) */
struct qr_ver_info {
    uint8_t ver;
    uint8_t size;
    uint8_t total_cw;
    uint8_t data_cw;
    uint8_t ec_per_blk;
    uint8_t num_blks;
    uint8_t align_pos; /* 0 for V1, else second alignment coord */
};

static const struct qr_ver_info k_qr_vers[6] = {
    { 1, 21,  26,  19,  7, 1,  0 },
    { 2, 25,  44,  34, 10, 1, 18 },
    { 3, 29,  70,  55, 15, 1, 22 },
    { 4, 33, 100,  80, 20, 1, 26 },
    { 5, 37, 134, 108, 26, 1, 30 },
    { 6, 41, 172, 136, 18, 2, 34 },
};

/* Precomputed 15-bit format info for ECC-L (01) and masks 0..7, XORed with 0x5412 */
static const uint16_t k_fmt_l[8] = {
    0x77C4u, 0x72F3u, 0x7DAAu, 0x789Du,
    0x662Fu, 0x6318u, 0x6C41u, 0x6976u
};

static uint8_t gf_mul(uint8_t x, uint8_t y)
{
    uint8_t z = 0u;
    int i;
    for (i = 7; i >= 0; i--) {
        z = (uint8_t)((z << 1) ^ ((z >> 7) * 0x1Du));
        if ((y >> i) & 1u)
            z ^= x;
    }
    return z;
}

static void rs_compute_ecc(const uint8_t *data, int data_len,
                           uint8_t *ecc, int ec_len)
{
    uint8_t gen[32];
    int i, j;
    uint8_t root = 1u;

    for (i = 0; i < 32; i++)
        gen[i] = 0u;
    gen[ec_len - 1] = 1u;

    for (i = 0; i < ec_len; i++) {
        for (j = 0; j < ec_len; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < ec_len)
                gen[j] ^= gen[j + 1];
        }
        root = gf_mul(root, 0x02u);
    }

    for (i = 0; i < ec_len; i++)
        ecc[i] = 0u;

    for (i = 0; i < data_len; i++) {
        uint8_t factor = (uint8_t)(data[i] ^ ecc[0]);
        for (j = 0; j < ec_len - 1; j++)
            ecc[j] = ecc[j + 1];
        ecc[ec_len - 1] = 0u;
        for (j = 0; j < ec_len; j++)
            ecc[j] ^= gf_mul(gen[j], factor);
    }
}

static void set_func_mod(uint8_t *mods, uint8_t *is_fn, int sz, int x, int y, int dark)
{
    if (x < 0 || y < 0 || x >= sz || y >= sz)
        return;
    mods[y * sz + x] = (uint8_t)(dark ? 1u : 0u);
    is_fn[y * sz + x] = 1u;
}

static void draw_finder(uint8_t *mods, uint8_t *is_fn, int sz, int cx, int cy)
{
    int dx, dy;
    for (dy = -4; dy <= 4; dy++) {
        for (dx = -4; dx <= 4; dx++) {
            int adx = dx < 0 ? -dx : dx;
            int ady = dy < 0 ? -dy : dy;
            int dist = adx > ady ? adx : ady;
            int dark = (dist != 2 && dist != 4) ? 1 : 0;
            set_func_mod(mods, is_fn, sz, cx + dx, cy + dy, dark);
        }
    }
}

static void draw_align(uint8_t *mods, uint8_t *is_fn, int sz, int cx, int cy)
{
    int dx, dy;
    for (dy = -2; dy <= 2; dy++) {
        for (dx = -2; dx <= 2; dx++) {
            int adx = dx < 0 ? -dx : dx;
            int ady = dy < 0 ? -dy : dy;
            int dist = adx > ady ? adx : ady;
            set_func_mod(mods, is_fn, sz, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void draw_format_bits(uint8_t *mods, uint8_t *is_fn, int sz, int mask)
{
    uint16_t bits = k_fmt_l[mask & 7];
    int i;
    for (i = 0; i <= 5; i++)
        set_func_mod(mods, is_fn, sz, 8, i, (bits >> i) & 1u);
    set_func_mod(mods, is_fn, sz, 8, 7, (bits >> 6) & 1u);
    set_func_mod(mods, is_fn, sz, 8, 8, (bits >> 7) & 1u);
    set_func_mod(mods, is_fn, sz, 7, 8, (bits >> 8) & 1u);
    for (i = 9; i < 15; i++)
        set_func_mod(mods, is_fn, sz, 14 - i, 8, (bits >> i) & 1u);

    for (i = 0; i < 8; i++)
        set_func_mod(mods, is_fn, sz, sz - 1 - i, 8, (bits >> i) & 1u);
    for (i = 8; i < 15; i++)
        set_func_mod(mods, is_fn, sz, 8, sz - 15 + i, (bits >> i) & 1u);
    set_func_mod(mods, is_fn, sz, 8, sz - 8, 1); /* dark module */
}

static uint32_t qr_udiv(uint32_t n, uint32_t d, uint32_t *rem)
{
    uint32_t q = 0u, r = 0u;
    int i;
    if (d == 0u) { if (rem) *rem = 0u; return 0u; }
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= (1u << i); }
    }
    if (rem) *rem = r;
    return q;
}

static int mask_cond(int mask, int x, int y)
{
    uint32_t r3 = 0u;
    switch (mask) {
    case 0: return ((x + y) & 1) == 0;
    case 1: return (y & 1) == 0;
    case 2: (void)qr_udiv((uint32_t)x, 3u, &r3); return r3 == 0u;
    case 3: (void)qr_udiv((uint32_t)(x + y), 3u, &r3); return r3 == 0u;
    case 4: return (((y >> 1) + (int)qr_udiv((uint32_t)x, 3u, NULL)) & 1) == 0;
    case 5: (void)qr_udiv((uint32_t)(x * y), 3u, &r3); return (((x * y) & 1) + (int)r3) == 0;
    case 6: (void)qr_udiv((uint32_t)(x * y), 3u, &r3); return ((((x * y) & 1) + (int)r3) & 1) == 0;
    default: (void)qr_udiv((uint32_t)(x * y), 3u, &r3); return ((((x + y) & 1) + (int)r3) & 1) == 0;
    }
}

static int score_qr(const uint8_t *m, int sz)
{
    int pen = 0, x, y, dark = 0;

    /* Rule 1: adjacent runs >= 5 */
    for (y = 0; y < sz; y++) {
        int run = 1;
        for (x = 1; x < sz; x++) {
            if (m[y * sz + x] == m[y * sz + x - 1]) {
                run++;
                if (run == 5) pen += 3;
                else if (run > 5) pen += 1;
            } else {
                run = 1;
            }
        }
    }
    for (x = 0; x < sz; x++) {
        int run = 1;
        for (y = 1; y < sz; y++) {
            if (m[y * sz + x] == m[(y - 1) * sz + x]) {
                run++;
                if (run == 5) pen += 3;
                else if (run > 5) pen += 1;
            } else {
                run = 1;
            }
        }
    }

    /* Rule 2: 2x2 blocks */
    for (y = 0; y < sz - 1; y++) {
        for (x = 0; x < sz - 1; x++) {
            uint8_t c = m[y * sz + x];
            if (c == m[y * sz + x + 1] &&
                c == m[(y + 1) * sz + x] &&
                c == m[(y + 1) * sz + x + 1]) {
                pen += 3;
            }
        }
    }

    /* Rule 4: dark ratio */
    for (y = 0; y < sz * sz; y++)
        dark += m[y] ? 1 : 0;
    {
        int diff = dark * 20 - sz * sz * 10;
        if (diff < 0) diff = -diff;
        pen += (int)qr_udiv((uint32_t)diff, (uint32_t)(sz * sz), NULL) * 10;
    }
    return pen;
}

int a7r4_qr_encode(a7r4_qr_t *out, const uint8_t *data, size_t len)
{
    const struct qr_ver_info *vi = NULL;
    uint8_t codewords[176];
    uint8_t final_cw[176];
    uint8_t is_fn[A7R4_QR_MAX_SIZE * A7R4_QR_MAX_SIZE];
    uint8_t base_m[A7R4_QR_MAX_SIZE * A7R4_QR_MAX_SIZE];
    uint8_t cand_m[A7R4_QR_MAX_SIZE * A7R4_QR_MAX_SIZE];
    int i, bit_pos, sz, best_mask = 0, best_score = 0x7fffffff;

    if (!out || !data || len == 0u)
        return -1;

    /* Pick smallest version where 4-bit mode + 8-bit len + 8*len + 4-bit term fits */
    for (i = 0; i < 6; i++) {
        if ((int)len <= (int)k_qr_vers[i].data_cw - 2) {
            vi = &k_qr_vers[i];
            break;
        }
    }
    if (!vi)
        return -1;

    for (i = 0; i < 176; i++) {
        codewords[i] = 0u;
        final_cw[i] = 0u;
    }

    /* Pack bit stream: Mode=0100 (4b), Len (8b), Data bytes, Terminator 0000 */
    bit_pos = 0;
    {
        unsigned hdr_bits[12];
        int k;
        hdr_bits[0] = 0u; hdr_bits[1] = 1u; hdr_bits[2] = 0u; hdr_bits[3] = 0u;
        for (k = 0; k < 8; k++)
            hdr_bits[4 + k] = ((unsigned)len >> (7 - k)) & 1u;
        for (k = 0; k < 12; k++) {
            if (hdr_bits[k])
                codewords[bit_pos >> 3] |= (uint8_t)(1u << (7 - (bit_pos & 7)));
            bit_pos++;
        }
    }
    for (i = 0; i < (int)len; i++) {
        int b;
        for (b = 7; b >= 0; b--) {
            if ((data[i] >> b) & 1u)
                codewords[bit_pos >> 3] |= (uint8_t)(1u << (7 - (bit_pos & 7)));
            bit_pos++;
        }
    }
    /* Terminator (up to 4 zero bits) + pad to byte boundary */
    bit_pos += 4;
    if (bit_pos > (int)vi->data_cw * 8)
        bit_pos = (int)vi->data_cw * 8;
    while ((bit_pos & 7) != 0)
        bit_pos++;

    /* Pad bytes alternating 0xEC, 0x11 */
    {
        int byte_idx = bit_pos >> 3;
        int pad_idx = 0;
        while (byte_idx < (int)vi->data_cw) {
            codewords[byte_idx++] = (pad_idx & 1) ? 0x11u : 0xECu;
            pad_idx++;
        }
    }

    /* Compute RS ECC and interleave blocks (1 block for V1..V5, 2 equal blocks for V6) */
    {
        int nb = (int)vi->num_blks;
        int blk_d = (nb == 2) ? ((int)vi->data_cw >> 1) : (int)vi->data_cw;
        int ec = (int)vi->ec_per_blk;
        uint8_t ecc_buf[2][32];
        int b, k, out_idx = 0;

        for (b = 0; b < nb; b++)
            rs_compute_ecc(codewords + b * blk_d, blk_d, ecc_buf[b], ec);
        for (k = 0; k < blk_d; k++)
            for (b = 0; b < nb; b++)
                final_cw[out_idx++] = codewords[b * blk_d + k];
        for (k = 0; k < ec; k++)
            for (b = 0; b < nb; b++)
                final_cw[out_idx++] = ecc_buf[b][k];
    }

    sz = (int)vi->size;
    for (i = 0; i < sz * sz; i++) {
        base_m[i] = 0u;
        is_fn[i] = 0u;
    }

    /* Timing patterns */
    for (i = 0; i < sz; i++) {
        set_func_mod(base_m, is_fn, sz, 6, i, (i & 1) == 0);
        set_func_mod(base_m, is_fn, sz, i, 6, (i & 1) == 0);
    }
    /* Finder patterns */
    draw_finder(base_m, is_fn, sz, 3, 3);
    draw_finder(base_m, is_fn, sz, sz - 4, 3);
    draw_finder(base_m, is_fn, sz, 3, sz - 4);
    /* Alignment pattern (V2..V6 have 1 center at (align_pos, align_pos)) */
    if (vi->align_pos)
        draw_align(base_m, is_fn, sz, (int)vi->align_pos, (int)vi->align_pos);
    /* Reserve format info areas */
    draw_format_bits(base_m, is_fn, sz, 0);

    /* Place data + ECC bits in standard upward/downward zigzag */
    {
        int total_bits = (int)vi->total_cw * 8;
        int bi = 0;
        int right;
        for (right = sz - 1; right >= 1; right -= 2) {
            int vert;
            if (right == 6)
                right = 5;
            for (vert = 0; vert < sz; vert++) {
                int j;
                int upward = (((right + 1) & 2) == 0);
                int y = upward ? (sz - 1 - vert) : vert;
                for (j = 0; j < 2; j++) {
                    int x = right - j;
                    if (!is_fn[y * sz + x]) {
                        int dark = 0;
                        if (bi < total_bits) {
                            dark = (final_cw[bi >> 3] >> (7 - (bi & 7))) & 1u;
                            bi++;
                        }
                        base_m[y * sz + x] = (uint8_t)dark;
                    }
                }
            }
        }
    }

    /* Evaluate all 8 masks and pick the lowest penalty */
    for (i = 0; i < 8; i++) {
        int x, y, sc;
        for (y = 0; y < sz; y++) {
            for (x = 0; x < sz; x++) {
                uint8_t v = base_m[y * sz + x];
                if (!is_fn[y * sz + x] && mask_cond(i, x, y))
                    v ^= 1u;
                cand_m[y * sz + x] = v;
            }
        }
        draw_format_bits(cand_m, is_fn, sz, i);
        sc = score_qr(cand_m, sz);
        if (sc < best_score) {
            best_score = sc;
            best_mask = i;
            for (y = 0; y < sz * sz; y++)
                out->modules[y] = cand_m[y];
        }
    }

    (void)best_mask;
    out->size = sz;
    return 0;
}

/* =========================================================================
 * Minimal 5x7 ASCII bitmap font (32..126) for crisp RGBA4444 card labels
 * ========================================================================= */
static const uint8_t k_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},{0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02},{0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00},{0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},{0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40},{0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},{0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00},{0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},{0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C},{0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},{0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00},{0x10,0x08,0x08,0x10,0x08}
};

static void fb_fill_rect(uint16_t *fb, unsigned fw, unsigned fh,
                         int x0, int y0, int w, int h, uint16_t col)
{
    int x, y;
    int x1 = x0 + w, y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)fw) x1 = (int)fw;
    if (y1 > (int)fh) y1 = (int)fh;
    for (y = y0; y < y1; y++) {
        uint16_t *row = fb + (unsigned)y * fw;
        for (x = x0; x < x1; x++)
            row[x] = col;
    }
}

static void fb_draw_text(uint16_t *fb, unsigned fw, unsigned fh,
                         int x, int y, int scale, const char *s, uint16_t col)
{
    if (!s) return;
    while (*s) {
        unsigned char ch = (unsigned char)*s++;
        if (ch < 32u || ch > 126u) ch = '?';
        const uint8_t *g = k_font5x7[ch - 32u];
        int cx, cy;
        for (cx = 0; cx < 5; cx++) {
            uint8_t bits = g[cx];
            for (cy = 0; cy < 7; cy++) {
                if (bits & (1u << cy))
                    fb_fill_rect(fb, fw, fh, x + cx * scale, y + cy * scale, scale, scale, col);
            }
        }
        x += 6 * scale;
    }
}

static void fb_draw_qr(uint16_t *fb, unsigned fw, unsigned fh,
                       int cx, int cy, int box_px, const a7r4_qr_t *qr)
{
    int sz = qr->size;
    int quiet = 3;
    int total = sz + quiet * 2;
    int cell = (int)qr_udiv((uint32_t)box_px, (uint32_t)total, NULL);
    int draw_px, x0, y0, mx, my;
    uint16_t col_white = QR_RGBA(15, 15, 15, 15);
    uint16_t col_black = QR_RGBA(0, 0, 0, 15);

    if (cell < 2) cell = 2;
    draw_px = total * cell;
    x0 = cx - draw_px / 2;
    y0 = cy - draw_px / 2;

    fb_fill_rect(fb, fw, fh, x0, y0, draw_px, draw_px, col_white);
    for (my = 0; my < sz; my++) {
        for (mx = 0; mx < sz; mx++) {
            if (qr->modules[my * sz + mx]) {
                fb_fill_rect(fb, fw, fh,
                             x0 + (mx + quiet) * cell,
                             y0 + (my + quiet) * cell,
                             cell, cell, col_black);
            }
        }
    }
}

void a7r4_qr_render_card_ram(uint16_t *dst, unsigned w, unsigned h,
                             const a7r4_qr_card_t *card)
{
    uint16_t col_bg     = QR_RGBA(1, 1, 2, 15);
    uint16_t col_panel  = QR_RGBA(2, 2, 3, 15);
    uint16_t col_border = QR_RGBA(4, 10, 15, 15);
    uint16_t col_hdr    = QR_RGBA(2, 5, 8, 15);
    uint16_t col_white  = QR_RGBA(15, 15, 15, 15);
    uint16_t col_accent = QR_RGBA(6, 14, 15, 15);
    uint16_t col_green  = QR_RGBA(5, 15, 8, 15);
    uint16_t col_amber  = QR_RGBA(15, 12, 4, 15);
    uint16_t col_muted  = QR_RGBA(11, 12, 13, 15);

    if (!dst || !card)
        return;

    /* Crisp 2px outer border + dark backdrop + header */
    fb_fill_rect(dst, w, h, 0, 0, (int)w, (int)h, col_border);
    fb_fill_rect(dst, w, h, 2, 2, (int)w - 4, (int)h - 4, col_bg);
    fb_fill_rect(dst, w, h, 2, 2, (int)w - 4, 36, col_hdr);

    fb_draw_text(dst, w, h, 14, 12, 2, "A7R4 WIFI ALBUM V3.0", col_white);
    {
        const char *badge = (card->band_mode == 1) ? "[5GHz AP]" :
                            (card->band_mode == 2) ? "[2.4G AP]" :
                            (card->band_mode == 3) ? "[LAN/NET]" : "[STARTING]";
        uint16_t bcol = (card->band_mode == 1) ? col_green :
                        (card->band_mode == 2) ? col_accent :
                        (card->band_mode == 3) ? col_amber : col_muted;
        fb_draw_text(dst, w, h, (int)w - 126, 12, 2, badge, bcol);
    }

    if (card->has_qr_wifi && card->has_qr_url) {
        fb_fill_rect(dst, w, h, 14, 46, 260, 266, col_panel);
        fb_fill_rect(dst, w, h, 286, 46, 260, 266, col_panel);

        fb_draw_text(dst, w, h, 44, 54, 2, "1. SCAN WIFI", col_accent);
        fb_draw_qr(dst, w, h, 144, 168, 186, &card->qr_wifi);
        fb_draw_text(dst, w, h, 24, 266, 2, card->ssid, col_white);
        fb_draw_text(dst, w, h, 24, 288, 2, card->pass, col_amber);

        fb_draw_text(dst, w, h, 312, 54, 2, "2. OPEN ALBUM", col_green);
        fb_draw_qr(dst, w, h, 416, 168, 186, &card->qr_url);
        {
            char url_short[40];
            unsigned i = 0u;
            const char *p = card->ip;
            while (*p && i + 1u < sizeof(url_short)) url_short[i++] = *p++;
            p = ":8080";
            while (*p && i + 1u < sizeof(url_short)) url_short[i++] = *p++;
            url_short[i] = '\0';
            fb_draw_text(dst, w, h, 296, 266, 2, url_short, col_white);
        }
        if (card->pin_enabled && card->pin[0]) {
            char pin_line[28];
            unsigned i = 0u;
            const char *p = "PIN: ";
            while (*p) pin_line[i++] = *p++;
            p = card->pin;
            while (*p && i + 1u < sizeof(pin_line)) pin_line[i++] = *p++;
            pin_line[i] = '\0';
            fb_draw_text(dst, w, h, 296, 288, 2, pin_line, col_amber);
        } else {
            fb_draw_text(dst, w, h, 296, 288, 2, "NO PIN (OPEN)", col_muted);
        }
    } else if (card->has_qr_url) {
        fb_fill_rect(dst, w, h, 70, 46, 420, 266, col_panel);
        fb_draw_text(dst, w, h, 140, 54, 2, "SCAN TO OPEN ALBUM", col_green);
        fb_draw_qr(dst, w, h, 280, 174, 196, &card->qr_url);
        fb_draw_text(dst, w, h, 150, 284, 2, card->ip, col_white);
    } else {
        fb_fill_rect(dst, w, h, 18, 52, (int)w - 36, 254, col_panel);
        fb_draw_text(dst, w, h, 36, 130, 2, card->status, col_amber);
        fb_draw_text(dst, w, h, 36, 170, 2, "Starting Wi-Fi (3-6 sec)...", col_muted);
    }

    /* Bottom status bar */
    fb_fill_rect(dst, w, h, 2, (int)h - 40, (int)w - 4, 38, col_hdr);
    fb_draw_text(dst, w, h, 14, (int)h - 32, 1, card->status, col_white);
    fb_draw_text(dst, w, h, 14, (int)h - 18, 1,
                 "PRESS MENU / ARROWS TO HIDE QR (Wi-Fi stays ON)", col_amber);
}
