#include "a7r4_persist.h"
#include "a7r3_sys.h"
#include "a7r3_input.h"
#include "a7r3_dual_hud.h"
#include "a7r3_pb_focus.h"
#include "a7r3_menu_touch.h"
#include "a7r3_shutter_sfx.h"
#include "a7r3_frame_mask.h"
#include "a7r4_lut.h"
#include "a7r4_focus_bracket.h"
#include "a7r4_tiny_ai.h"
#include "a7r4_double_exp.h"
#include "a7r4_bulb.h"

#define A7R4_CFG_PATH    "/log/a7r4_cfg.bin"
#define A7R4_CFG_MAGIC   0x32474352u /* 'RCG2' */
#define A7R4_CFG_VER_V2  2u
#define A7R4_CFG_VER_V3  3u
#define A7R4_CFG_VERSION 4u

struct a7r4_persist_cfg_v2 {
    uint32_t magic;
    uint32_t version;
    int32_t ev_shield;
    int32_t dual_hud;
    int32_t pb_focus;
    int32_t menu_touch;
    int32_t sfx_mode;
    int32_t sfx_vol;
    int32_t sfx_sel;
    int32_t mask_ratio;
    int32_t mask_style;
    int32_t lut_en;
    int32_t lut_pack;
    int32_t lut_sel;
    int32_t lut_str;
    int32_t lut_con;
    int32_t lut_sat;
    int32_t lut_fade;
    int32_t lut_hl;
    int32_t lut_sh;
    int32_t lut_mode;
    int32_t fbr_cnt;
    int32_t fbr_step;
    int32_t fbr_dir;
    uint32_t checksum;
};

struct a7r4_persist_cfg_v3 {
    uint32_t magic;
    uint32_t version;
    int32_t ev_shield;
    int32_t dual_hud;
    int32_t pb_focus;
    int32_t menu_touch;
    int32_t sfx_mode;
    int32_t sfx_vol;
    int32_t sfx_sel;
    int32_t mask_ratio;
    int32_t mask_style;
    int32_t lut_en;
    int32_t lut_pack;
    int32_t lut_sel;
    int32_t lut_str;
    int32_t lut_con;
    int32_t lut_sat;
    int32_t lut_fade;
    int32_t lut_hl;
    int32_t lut_sh;
    int32_t lut_mode;
    int32_t fbr_cnt;
    int32_t fbr_step;
    int32_t fbr_dir;
    int32_t ai_mode;
    int32_t ai_cls;
    int32_t ai_sens;
    int32_t ai_sahi;
    int32_t ai_model;
    uint32_t checksum;
};

struct a7r4_persist_cfg {
    uint32_t magic;
    uint32_t version;
    /* Page 1 */
    int32_t ev_shield;
    int32_t dual_hud;
    int32_t pb_focus;
    int32_t menu_touch;
    int32_t sfx_mode;
    int32_t sfx_vol;
    /* Page 2 */
    int32_t sfx_sel;
    int32_t mask_ratio;
    int32_t mask_style;
    /* Page 3-4 */
    int32_t lut_en;
    int32_t lut_pack;
    int32_t lut_sel;
    int32_t lut_str;
    int32_t lut_con;
    int32_t lut_sat;
    int32_t lut_fade;
    int32_t lut_hl;
    int32_t lut_sh;
    int32_t lut_mode;
    /* Page 5 */
    int32_t fbr_cnt;
    int32_t fbr_step;
    int32_t fbr_dir;
    /* Page 7 (Tiny AI) */
    int32_t ai_mode;
    int32_t ai_cls;
    int32_t ai_sens;
    int32_t ai_sahi;
    int32_t ai_model;
    /* Page 8 (Double Exposure) */
    int32_t de_mode;
    int32_t de_count;
    int32_t de_ghost;
    /* Page 9 (Timed Bulb + 14-bit Long Exp RAW) */
    int32_t bulb_opt;
    int32_t bulb_sec_idx;
    int32_t b14_en;
    uint32_t checksum;
};

static volatile int g_cfg_dirty;
static volatile unsigned g_cfg_dirty_ms;

static uint32_t fnv1a_bytes(const void *buf, unsigned n)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t h = 2166136261u;
    unsigned i;
    for (i = 0u; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t fnv1a_cfg(const struct a7r4_persist_cfg *c)
{
    return fnv1a_bytes(c, (unsigned)sizeof(*c) - 4u);
}

static void capture_cfg(struct a7r4_persist_cfg *c)
{
    c->magic      = A7R4_CFG_MAGIC;
    c->version    = A7R4_CFG_VERSION;
    c->ev_shield  = a7r3_input_get_ev_dial_shield();
    c->dual_hud   = a7r3_dual_hud_get_enabled();
    c->pb_focus   = a7r3_pb_focus_get_mode();
    c->menu_touch = a7r3_menu_touch_get_enabled();
    c->sfx_mode   = a7r3_shutter_sfx_get_mode();
    c->sfx_vol    = a7r3_shutter_sfx_get_volume();
    c->sfx_sel    = a7r3_shutter_sfx_get_selected();
    c->mask_ratio = a7r3_frame_mask_get_ratio();
    c->mask_style = a7r3_frame_mask_get_style();
    c->lut_en     = a7r4_lut_get_enabled();
    c->lut_pack   = a7r4_lut_pack_selected();
    c->lut_sel    = a7r4_lut_get_selected();
    c->lut_str    = a7r4_lut_get_strength();
    c->lut_con    = a7r4_lut_get_contrast();
    c->lut_sat    = a7r4_lut_get_sat();
    c->lut_fade   = a7r4_lut_get_fade();
    c->lut_hl     = a7r4_lut_get_highlights();
    c->lut_sh     = a7r4_lut_get_shadows();
    c->lut_mode   = a7r4_lut_get_mode();
    c->fbr_cnt    = a7r4_fbr_get_count();
    c->fbr_step   = a7r4_fbr_get_step();
    c->fbr_dir    = a7r4_fbr_get_dir();
    c->ai_mode    = a7r4_ai_get_mode();
    c->ai_cls     = a7r4_ai_get_target_cls();
    c->ai_sens    = a7r4_ai_get_sens();
    c->ai_sahi    = a7r4_ai_get_sahi_mode();
    c->ai_model   = a7r4_ai_get_selected_model();
    c->de_mode    = a7r4_de_get_mode();
    c->de_count   = a7r4_de_get_count();
    c->de_ghost   = a7r4_de_get_ghost();
    c->bulb_opt   = a7r4_bulb_get_opt();
    c->bulb_sec_idx = a7r4_bulb_get_custom_idx();
    c->b14_en     = a7r4_b14_get_enabled() ? 1 : 0;
    c->checksum   = fnv1a_cfg(c);
}

static void save_cfg_now(void)
{
    struct a7r4_persist_cfg c;
    int fd;
    long wr;

    capture_cfg(&c);
    fd = a7r3_open(A7R4_CFG_PATH, A7R3_O_WRONLY | A7R3_O_CREAT | A7R3_O_TRUNC, 0644);
    if (fd < 0) {
        a7r3_log_hex("A7R4_CFG_SAVE_ERR=", (unsigned long)(long)(-fd));
        return;
    }
    wr = a7r3_write(fd, &c, sizeof(c));
    a7r3_close(fd);
    a7r3_log_hex("A7R4_CFG_SAVED=", (wr == (long)sizeof(c)) ? 1UL : 0UL);
}

void a7r4_persist_mark_dirty(void)
{
    g_cfg_dirty_ms = a7r3_now_ms();
    a7r3_dsb();
    g_cfg_dirty = 1;
}

void a7r4_persist_tick(void)
{
    if (!g_cfg_dirty)
        return;
    if ((unsigned)(a7r3_now_ms() - g_cfg_dirty_ms) < 350u)
        return;
    g_cfg_dirty = 0;
    save_cfg_now();
}

void a7r4_persist_clear(void)
{
    g_cfg_dirty = 0;
    a7r3_unlink(A7R4_CFG_PATH);
    a7r3_log_str("A7R4_CFG_CLEARED=1\n");
}

int a7r4_persist_load_and_apply(int fallback_lut_enable)
{
    struct a7r4_persist_cfg c;
    int fd;
    long rd;

    int has_ai = 0;
    int has_v4 = 0;

    fd = a7r3_open(A7R4_CFG_PATH, A7R3_O_RDONLY, 0);
    if (fd < 0) {
        a7r3_log_str("A7R4_CFG_NONE=1\n");
        if (fallback_lut_enable) {
            a7r4_lut_set_enabled(1);
            a7r3_log_hex("A7R4_LUT_READY=",
                         ((unsigned long)(a7r4_lut_is_ready() ? 1 : 0) << 16) |
                         ((unsigned long)a7r4_lut_count() & 0xffffUL));
        }
        return 0;
    }
    rd = a7r3_read(fd, &c, sizeof(c));
    a7r3_close(fd);

    if (rd == (long)sizeof(c) && c.magic == A7R4_CFG_MAGIC &&
        c.version == A7R4_CFG_VERSION && fnv1a_cfg(&c) == c.checksum) {
        has_ai = 1;
        has_v4 = 1;
    } else if (rd == (long)sizeof(struct a7r4_persist_cfg_v3)) {
        const struct a7r4_persist_cfg_v3 *v3 = (const struct a7r4_persist_cfg_v3 *)&c;
        if (v3->magic != A7R4_CFG_MAGIC || v3->version != A7R4_CFG_VER_V3 ||
            fnv1a_bytes(v3, (unsigned)sizeof(*v3) - 4u) != v3->checksum) {
            a7r3_log_str("A7R4_CFG_BAD=1\n");
            if (fallback_lut_enable)
                a7r4_lut_set_enabled(1);
            return 0;
        }
        has_ai = 1;
    } else if (rd == (long)sizeof(struct a7r4_persist_cfg_v2)) {
        const struct a7r4_persist_cfg_v2 *v2 = (const struct a7r4_persist_cfg_v2 *)&c;
        if (v2->magic != A7R4_CFG_MAGIC || v2->version != A7R4_CFG_VER_V2 ||
            fnv1a_bytes(v2, (unsigned)sizeof(*v2) - 4u) != v2->checksum) {
            a7r3_log_str("A7R4_CFG_BAD=1\n");
            if (fallback_lut_enable)
                a7r4_lut_set_enabled(1);
            return 0;
        }
        has_ai = 0;
    } else {
        a7r3_log_str("A7R4_CFG_BAD=1\n");
        if (fallback_lut_enable)
            a7r4_lut_set_enabled(1);
        return 0;
    }

    /* Restore Page 1 */
    a7r3_input_set_ev_dial_shield(c.ev_shield ? 1 : 0);
    a7r3_dual_hud_set_enabled(c.dual_hud ? 1 : 0);
    a7r3_pb_focus_set_mode(c.pb_focus);
    a7r3_menu_touch_set_enabled(c.menu_touch ? 1 : 0);
    a7r3_shutter_sfx_set_mode(c.sfx_mode);
    a7r3_shutter_sfx_set_volume(c.sfx_vol);

    /* Restore Page 2 */
    if (c.sfx_sel > 0 && c.sfx_sel < a7r3_shutter_sfx_count())
        a7r3_shutter_sfx_select(c.sfx_sel);
    else if (c.sfx_sel == 0)
        a7r3_shutter_sfx_select(0);
    a7r3_frame_mask_set_ratio(c.mask_ratio);
    a7r3_frame_mask_set_style(c.mask_style);

    /* Restore Page 3-4 (LUT) */
    if (c.lut_en) {
        a7r4_lut_set_enabled(1);
        if (a7r4_lut_is_ready()) {
            if (c.lut_pack >= 0 && c.lut_pack < a7r4_lut_pack_count())
                (void)a7r4_lut_pack_select(c.lut_pack);
            a7r4_lut_set_mode(c.lut_mode);
            a7r4_lut_set_strength(c.lut_str);
            a7r4_lut_set_contrast(c.lut_con);
            a7r4_lut_set_sat(c.lut_sat);
            a7r4_lut_set_fade(c.lut_fade);
            a7r4_lut_set_highlights(c.lut_hl);
            a7r4_lut_set_shadows(c.lut_sh);
            if (c.lut_sel >= 0 && c.lut_sel < a7r4_lut_count())
                a7r4_lut_select(c.lut_sel);
        }
        a7r3_log_hex("A7R4_LUT_READY=",
                     ((unsigned long)(a7r4_lut_is_ready() ? 1 : 0) << 16) |
                     ((unsigned long)a7r4_lut_count() & 0xffffUL));
    }

    /* Restore Page 5 (Focus Bracket) */
    a7r4_fbr_set_count(c.fbr_cnt);
    a7r4_fbr_set_step(c.fbr_step);
    a7r4_fbr_set_dir(c.fbr_dir);

    /* Restore Page 7 (Tiny AI) */
    if (has_ai) {
        if (c.ai_model > 0) {
            (void)a7r4_ai_rescan_sd_sync();
            if (c.ai_model < a7r4_ai_model_count())
                a7r4_ai_select_model(c.ai_model);
        }
        a7r4_ai_set_sens(c.ai_sens);
        a7r4_ai_set_sahi_mode(c.ai_sahi);
        a7r4_ai_set_target_cls(c.ai_cls);
        a7r4_ai_set_mode(c.ai_mode);
    }

    /* Restore Page 8 (Double Exposure) & Page 9 (Timed Bulb + 14-bit RAW) */
    if (has_v4) {
        a7r4_de_set_mode(c.de_mode);
        a7r4_de_set_count(c.de_count);
        a7r4_de_set_ghost(c.de_ghost);
        a7r4_bulb_set_custom_idx(c.bulb_sec_idx);
        a7r4_bulb_set_opt(c.bulb_opt);
        if (c.b14_en)
            a7r4_b14_set_enabled(1);
    }

    a7r3_log_hex("A7R4_CFG_LOADED=",
                 ((unsigned long)(c.lut_en ? 1u : 0u) << 16) |
                 ((unsigned long)(c.lut_sel & 0xff) << 8) |
                 (unsigned long)(c.sfx_sel & 0xff));
    return 1;
}
