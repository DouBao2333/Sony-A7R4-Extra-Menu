#include "a7r4_bulb.h"
#include "a7r3_input.h"
#include "a7r3_sys.h"
#include <stdint.h>

extern void *dlsym(void *, const char *);

/* ---------------- /dev/mem 半字读写（与 A7R3 定时B门/bulb14 相同方式） ---------------- */
static int g_mem_fd = -1;

static int mem_fd_get(void)
{
    if (g_mem_fd < 0)
        g_mem_fd = a7r3_open("/dev/mem", A7R3_O_RDWR_SYNC, 0);
    return g_mem_fd;
}

static int mem_rd16(unsigned pa, uint16_t *out)
{
    long r;
    int fd = mem_fd_get();
    if (fd < 0)
        return -1;
    r = a7r3_sys4(180, fd, (long)(uintptr_t)out, 2, 0, (long)pa, 0);
    return (r == 2) ? 0 : -1;
}

static int mem_wr16(unsigned pa, uint16_t v)
{
    long r;
    int fd = mem_fd_get();
    if (fd < 0)
        return -1;
    r = a7r3_sys4(181, fd, (long)(uintptr_t)&v, 2, 0, (long)pa, 0);
    return (r == 2) ? 0 : -1;
}

/* ---------------- 长曝 14-bit RAW 补丁 ----------------
 * A7R4 v1.20 av-cam.bin 文件 0x346126 -> VA 0x6390c126 -> PA 0x0390c126
 *
 * 这里对应 A7R3 bulb14 补丁里“用 [r4+0x1b8]==0 绕过 12-bit 门控”的逻辑。
 * 原代码：
 *   0x346126  ldrb.w r3,[r4,#0x812]   ; 12-bit 标志
 *   0x34612a  cbnz   r3, exit
 *   0x34612c  add.w  r3,r4,#0x6700
 *   0x346130  ldr.w  r3,[r3,#0xd8]    ; 由 0x812 派生的长曝 12-bit 状态（也常为1）
 *   0x346134  cbnz   r3, exit
 *   0x346136  ldr.w  r0,[r4,#0x504]   ; 进入 14-bit 状态转换
 *   0x34613a  bl     0x396914
 *
 * 只清 0x812 不够，因为 0x67d8 这个派生状态已经是 1，仍会退出。
 * 直接把 0x346126 的半字改成 16-bit 无条件跳转：
 *   06 e0 = b 0x346136
 * 一次跳过两个 12-bit 门控，进入状态转换；不改 0x812 本身，
 * 避免影响其它模块（强改生产者会导致拍完卡在拍摄界面）。
 * 关菜单时恢复原半字 0xf894 (94 f8 12 38 = ldrb.w r3,[r4,#0x812])。
 */
typedef struct {
    unsigned pa;
    uint16_t orig;
    uint16_t patch;
} b14_half_t;

static const b14_half_t g_b14_sites[] = {
    { 0x0390c126u, 0xf894u, 0xe006u }, /* ldrb.w -> b 0x346136 */
};
#define B14_SITE_NUM (sizeof(g_b14_sites) / sizeof(g_b14_sites[0]))

static volatile int g_b14_on = 0;
static volatile int g_b14_patched = 0;
static volatile int g_b14_err = 0;

static int b14_read_all(uint16_t *v)
{
    unsigned i;
    for (i = 0; i < B14_SITE_NUM; i++) {
        if (mem_rd16(g_b14_sites[i].pa, &v[i]) != 0)
            return -1;
    }
    return 0;
}

static int b14_all_are(const uint16_t *v, int patched)
{
    unsigned i;
    for (i = 0; i < B14_SITE_NUM; i++) {
        uint16_t want = patched ? g_b14_sites[i].patch : g_b14_sites[i].orig;
        if (v[i] != want)
            return 0;
    }
    return 1;
}

static int b14_apply(int on)
{
    uint16_t v[B14_SITE_NUM];
    unsigned i;
    if (b14_read_all(v) != 0) {
        g_b14_err = 1;
        a7r3_log_hex("A7R4_B14_RDERR=", 1UL);
        return -1;
    }
    a7r3_log_hex("A7R4_B14_CUR=", (unsigned long)v[0]);
    if (on) {
        if (b14_all_are(v, 1)) {
            g_b14_patched = 1;
            g_b14_err = 0;
            return 0;
        }
        if (!b14_all_are(v, 0)) {
            g_b14_err = 2;
            a7r3_log_hex("A7R4_B14_MISMATCH=", (unsigned long)v[0]);
            return -2;
        }
        for (i = 0; i < B14_SITE_NUM; i++) {
            if (mem_wr16(g_b14_sites[i].pa, g_b14_sites[i].patch) != 0) {
                g_b14_err = 3;
                goto rollback_orig;
            }
        }
        a7r3_dsb();
        if (b14_read_all(v) != 0 || !b14_all_are(v, 1)) {
            g_b14_err = 4;
            goto rollback_orig;
        }
        g_b14_patched = 1;
        g_b14_err = 0;
        a7r3_log_hex("A7R4_B14_APPLY=", 1UL);
        return 0;
rollback_orig:
        for (i = 0; i < B14_SITE_NUM; i++)
            (void)mem_wr16(g_b14_sites[i].pa, g_b14_sites[i].orig);
        return (g_b14_err == 4) ? -4 : -3;
    } else {
        if (b14_all_are(v, 0)) {
            g_b14_patched = 0;
            g_b14_err = 0;
            return 0;
        }
        if (!b14_all_are(v, 1)) {
            g_b14_err = 2;
            return -2;
        }
        for (i = 0; i < B14_SITE_NUM; i++) {
            if (mem_wr16(g_b14_sites[i].pa, g_b14_sites[i].orig) != 0) {
                g_b14_err = 5;
                return -5;
            }
        }
        a7r3_dsb();
        if (b14_read_all(v) != 0 || !b14_all_are(v, 0)) {
            g_b14_err = 6;
            return -6;
        }
        g_b14_patched = 0;
        g_b14_err = 0;
        a7r3_log_hex("A7R4_B14_APPLY=", 0UL);
        return 0;
    }
}

int a7r4_b14_get_enabled(void) { return g_b14_on; }
int a7r4_b14_last_err(void) { return g_b14_err; }

void a7r4_b14_set_enabled(int on)
{
    if (on) {
        int rc = b14_apply(1);
        g_b14_on = (rc == 0) ? 1 : 0;
        a7r3_log_hex("A7R4_B14_SET=", (unsigned long)((rc == 0) ? 1 : 0) | ((unsigned long)(rc & 0xff) << 8));
    } else {
        (void)b14_apply(0);
        g_b14_on = 0;
        a7r3_log_hex("A7R4_B14_SET=", 0UL);
    }
}

void a7r4_b14_reset(void)
{
    if (g_b14_on || g_b14_patched)
        (void)b14_apply(0);
    g_b14_on = 0;
}

/* ---------------- 定时 B 门 ----------------
 * 机制（与 A7R3 定时B门一致）：
 *  - 轮询 M 档+BULB 状态（viewUnified2 导出符号 getExposureModeActVal / getShutterSpeed）
 *  - 在 M+BULB 且启用时，对 av-cam.bin 的 S2_OFF 处理分支打补丁：
 *      PA 0x038cfde0: b9bc(cbnz) -> e017(b.n 跳过释放包)，使松开实体快门不会结束 B 门曝光
 *  - 物理快门按下事件来自 a7r3_input 的 OSAL 输入 hook；设定秒数到后恢复补丁，
 *    向 RTOS 释放队列 0x00040193 发送 12 字节释放包，并注入 S2 抬起事件
 */
#define TB_PRESETS_NUM   8u
#define TB_S2OFF_PA      0x038cfde0u
#define TB_S2OFF_ORIG    0xb9bcu
#define TB_S2OFF_PATCH   0xe017u

#define TB_QID_RTOS_REL  0x00040193u
#define TB_KEY_S2        0x00a7u
#define TB_KEY_REMOTE_S2 0x1a00000fu
#define TB_START_TIMEOUT 120000u

enum {
    TB_ST_OFF = 0,
    TB_ST_WAIT = 1,
    TB_ST_ARMED = 2,
    TB_ST_EXPOSING = 3,
    TB_ST_RELEASING = 4
};

static const unsigned g_tb_presets[TB_PRESETS_NUM] = {
    45u, 60u, 90u, 120u, 180u, 240u, 300u, 600u
};
static const unsigned g_tb_customs[A7R4_TB_CUSTOM_NUM] = {
    1u, 2u, 3u, 4u, 5u, 6u, 8u, 10u, 12u, 15u,
    20u, 25u, 30u, 35u, 40u, 45u, 50u, 60u, 75u, 90u,
    105u, 120u, 150u, 180u, 210u, 240u, 270u, 300u, 360u, 420u,
    480u, 540u, 600u
};
static const uint8_t g_tb_release_pkt[12] = { 5u, 0u, 0x0fu, 0xd0u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0u };

typedef int (*fn_void_t)(void);
typedef int  (*fn_int_t)(int);

static fn_void_t g_fn_expmode;
static fn_void_t g_fn_shutter;
static fn_void_t g_fn_shutter_den;
static fn_void_t g_fn_capstatus;
static fn_int_t  g_fn_stopcap;
static int g_sym_tried;

static volatile int g_tb_opt = A7R4_TB_OPT_OFF;
static volatile int g_tb_cidx = A7R4_TB_CUSTOM_DEF;
static volatile int g_tb_state = TB_ST_OFF;
static volatile int g_tb_patched = 0;
static volatile int g_tb_err = 0;
static volatile int g_tb_press_evt = 0;
static volatile int g_tb_cancel_evt = 0;
static volatile unsigned g_tb_t0 = 0u;
static volatile unsigned g_tb_rel_t = 0u;
static volatile int g_tb_rel_try = 0;
static volatile int g_tb_rel_stage = 0;
static volatile unsigned g_tb_next_poll = 0u;
static volatile unsigned g_tb_last_probe = 0u;
static volatile int g_tb_key_installed = 0;

static unsigned tb_resolve_seconds(void)
{
    int opt = g_tb_opt;
    int idx = g_tb_cidx;
    if (opt <= 0 || opt >= A7R4_TB_OPT_COUNT)
        return 0u;
    if (opt == A7R4_TB_OPT_CUSTOM)
        return (idx >= 0 && idx < (int)A7R4_TB_CUSTOM_NUM) ? g_tb_customs[idx] : 0u;
    return g_tb_presets[opt - 1];
}

static void tb_resolve_syms(void)
{
    if (g_sym_tried)
        return;
    g_sym_tried = 1;
    g_fn_expmode = (fn_void_t)dlsym(0, "_ZN33CmnViewModelWrpCameraExposureMode21getExposureModeActValEv");
    g_fn_shutter = (fn_void_t)dlsym(0, "_ZN28CmnViewModelWrpCameraShutter15getShutterSpeedEv");
    g_fn_shutter_den = (fn_void_t)dlsym(0, "_ZN28CmnViewModelWrpCameraShutter20getShutterSpeedDenomEv");
    g_fn_capstatus = (fn_void_t)dlsym(0, "_ZN28CmnViewModelWrpStlRecCapture13captureStatusEv");
    g_fn_stopcap = (fn_int_t)dlsym(0, "_ZN28CmnViewModelWrpStlRecCapture11stopCaptureEi");
    if (!g_fn_expmode || !g_fn_shutter || !g_fn_capstatus || !g_fn_stopcap) {
        unsigned long vbase = a7r3_mod_base("/viewUnified2.so");
        if (vbase) {
            if (!g_fn_expmode)
                g_fn_expmode = (fn_void_t)(uintptr_t)(vbase + 0x35f351ul);
            if (!g_fn_shutter)
                g_fn_shutter = (fn_void_t)(uintptr_t)(vbase + 0x55deedul);
            if (!g_fn_shutter_den)
                g_fn_shutter_den = (fn_void_t)(uintptr_t)(vbase + 0x55df37ul);
            if (!g_fn_capstatus)
                g_fn_capstatus = (fn_void_t)(uintptr_t)(vbase + 0x4f0039ul);
            if (!g_fn_stopcap)
                g_fn_stopcap = (fn_int_t)(uintptr_t)(vbase + 0x4efed1ul);
        }
    }
    a7r3_log_hex("A7R4_TB_SYM_EXP=", (unsigned long)(uintptr_t)g_fn_expmode);
    a7r3_log_hex("A7R4_TB_SYM_SH=", (unsigned long)(uintptr_t)g_fn_shutter);
    a7r3_log_hex("A7R4_TB_SYM_CS=", (unsigned long)(uintptr_t)g_fn_capstatus);
    a7r3_log_hex("A7R4_TB_SYM_SD=", (unsigned long)(uintptr_t)g_fn_shutter_den);
}

/* 返回：1=当前为 M 档 + BULB；0=不是；-1=符号缺失或未就绪 */
static int tb_bulb_ready(void)
{
    int mode, sh;
    if (!g_fn_expmode || !g_fn_shutter)
        return -1;
    mode = g_fn_expmode();
    if (mode != 4)
        return 0;
    sh = g_fn_shutter();
    /* BULB 快门分子为 0xffff */
    return (sh == 0xffff) ? 1 : 0;
}

static int tb_s2off_apply(int on)
{
    uint16_t cur = 0u, rb = 0u;
    if (mem_rd16(TB_S2OFF_PA, &cur) != 0) {
        g_tb_err = 0x10;
        return -1;
    }
    if (on) {
        if (cur == TB_S2OFF_PATCH) {
            g_tb_patched = 1;
            g_tb_err = 0;
            return 0;
        }
        if (cur != TB_S2OFF_ORIG) {
            g_tb_err = 0x11;
            a7r3_log_hex("A7R4_TB_PT_MISMATCH=", (unsigned long)cur);
            return -2;
        }
        if (mem_wr16(TB_S2OFF_PA, TB_S2OFF_PATCH) != 0) {
            g_tb_err = 0x12;
            return -3;
        }
        a7r3_dsb();
        if (mem_rd16(TB_S2OFF_PA, &rb) != 0 || rb != TB_S2OFF_PATCH) {
            (void)mem_wr16(TB_S2OFF_PA, TB_S2OFF_ORIG);
            g_tb_err = 0x13;
            return -4;
        }
        g_tb_patched = 1;
        g_tb_err = 0;
        a7r3_log_hex("A7R4_TB_PATCH=", 1UL);
        return 0;
    } else {
        if (cur == TB_S2OFF_ORIG) {
            g_tb_patched = 0;
            return 0;
        }
        if (cur != TB_S2OFF_PATCH) {
            g_tb_err = 0x11;
            return -2;
        }
        if (mem_wr16(TB_S2OFF_PA, TB_S2OFF_ORIG) != 0) {
            g_tb_err = 0x14;
            return -5;
        }
        a7r3_dsb();
        if (mem_rd16(TB_S2OFF_PA, &rb) != 0 || rb != TB_S2OFF_ORIG) {
            g_tb_err = 0x15;
            return -6;
        }
        g_tb_patched = 0;
        a7r3_log_hex("A7R4_TB_PATCH=", 0UL);
        return 0;
    }
}

static int tb_key_cb(unsigned code, unsigned status)
{
    int st = status ? 1 : 0;
    int state = g_tb_state;
    if (g_tb_opt <= 0 || g_tb_opt >= A7R4_TB_OPT_COUNT)
        return 0;
    if (code != TB_KEY_S2)
        return 0;
    if (state == TB_ST_ARMED) {
        if (st) {
            /* 让 S2 按下送入机身启动曝光 */
            g_tb_press_evt = 1;
            a7r3_log_hex("A7R4_TB_KEYDN=", (unsigned long)code);
            return 0;
        }
        /* 吃掉抬起事件：不让机身结束 B 门曝光 */
        a7r3_log_hex("A7R4_TB_EAT_UP=", (unsigned long)code);
        return 1;
    }
    if (state == TB_ST_EXPOSING) {
        if (st) {
            /* 曝光中再按一次：取消，提前结束 */
            g_tb_cancel_evt = 1;
        }
        return 1;
    }
    if (state == TB_ST_RELEASING)
        return 1;
    return 0;
}

static void tb_send_release(void)
{
    int rrc, krc;
    rrc = a7r3_input_send_raw_msg(TB_QID_RTOS_REL, g_tb_release_pkt, 12u, 100u);
    krc = a7r3_input_send_ev(TB_KEY_S2, 0u, A7R3_INPUT_PASS_TAG);
    a7r3_log_hex("A7R4_TB_REL=", ((unsigned long)(rrc & 0xff) << 8) | (unsigned long)(krc & 0xff));
}

static void tb_cleanup_patch(void)
{
    if (g_tb_patched)
        (void)tb_s2off_apply(0);
}

static void tb_set_state(int st)
{
    g_tb_state = st;
    a7r3_log_hex("A7R4_TB_STATE=", (unsigned long)st);
}

int a7r4_bulb_get_opt(void) { return g_tb_opt; }
int a7r4_bulb_get_custom_idx(void) { return g_tb_cidx; }
int a7r4_bulb_state(void) { return g_tb_state; }
int a7r4_bulb_last_err(void) { return g_tb_err; }
int a7r4_bulb_dbg_mode(void) { tb_resolve_syms(); return g_fn_expmode ? g_fn_expmode() : -1; }
int a7r4_bulb_dbg_shutter(void) { tb_resolve_syms(); return g_fn_shutter ? g_fn_shutter() : -1; }

unsigned a7r4_bulb_current_seconds(void)
{
    return tb_resolve_seconds();
}

void a7r4_bulb_set_opt(int opt)
{
    if (opt < 0 || opt >= A7R4_TB_OPT_COUNT)
        opt = A7R4_TB_OPT_OFF;
    if (opt == A7R4_TB_OPT_OFF) {
        g_tb_opt = A7R4_TB_OPT_OFF;
        g_tb_press_evt = 0;
        g_tb_cancel_evt = 0;
        tb_cleanup_patch();
        tb_set_state(TB_ST_OFF);
        g_tb_err = 0;
        a7r3_log_hex("A7R4_TB_OPT=", 0UL);
        return;
    }
    g_tb_opt = opt;
    g_tb_press_evt = 0;
    g_tb_cancel_evt = 0;
    g_tb_err = 0;
    tb_resolve_syms();
    if (!g_tb_key_installed) {
        a7r3_input_set_phys_key_cb(tb_key_cb);
        g_tb_key_installed = 1;
    }
    g_tb_next_poll = a7r3_now_ms();
    tb_set_state(TB_ST_WAIT);
    a7r3_log_hex("A7R4_TB_OPT=", (unsigned long)opt);
    a7r3_log_hex("A7R4_TB_SEC=", (unsigned long)tb_resolve_seconds());
}

void a7r4_bulb_set_custom_idx(int idx)
{
    if (idx < 0)
        idx = 0;
    if (idx >= (int)A7R4_TB_CUSTOM_NUM)
        idx = (int)A7R4_TB_CUSTOM_NUM - 1;
    g_tb_cidx = idx;
    a7r3_log_hex("A7R4_TB_CIDX=", (unsigned long)idx);
    a7r3_log_hex("A7R4_TB_CSEC=", (unsigned long)g_tb_customs[idx]);
}

void a7r4_bulb_reset(void)
{
    g_tb_opt = A7R4_TB_OPT_OFF;
    g_tb_press_evt = 0;
    g_tb_cancel_evt = 0;
    if (g_tb_patched)
        (void)tb_s2off_apply(0);
    tb_set_state(TB_ST_OFF);
    g_tb_err = 0;
}

void a7r4_bulb_tick(void)
{
    unsigned now;
    if (g_tb_opt <= 0 || g_tb_opt >= A7R4_TB_OPT_COUNT) {
        if (g_tb_state != TB_ST_OFF || g_tb_patched) {
            tb_cleanup_patch();
            tb_set_state(TB_ST_OFF);
        }
        return;
    }
    now = a7r3_now_ms();
    switch (g_tb_state) {
    case TB_ST_OFF:
        tb_set_state(TB_ST_WAIT);
        g_tb_next_poll = now;
        break;
    case TB_ST_WAIT: {
        int r;
        if ((unsigned)(now - g_tb_next_poll) < 50u)
            break;
        g_tb_next_poll = now;
        r = tb_bulb_ready();
        if (r != 1 && (unsigned)(now - g_tb_last_probe) >= 1000u) {
            int pm = g_fn_expmode ? g_fn_expmode() : -1;
            int ps = g_fn_shutter ? g_fn_shutter() : -1;
            int pd = g_fn_shutter_den ? g_fn_shutter_den() : -1;
            g_tb_last_probe = now;
            a7r3_log_hex("A7R4_TB_PROBE_M=", (unsigned long)(pm & 0xffffffff));
            a7r3_log_hex("A7R4_TB_PROBE_S=", (unsigned long)(ps & 0xffffffff));
            a7r3_log_hex("A7R4_TB_PROBE_D=", (unsigned long)(pd & 0xffffffff));
        }
        if (r == 1) {
            int cs = g_fn_capstatus ? g_fn_capstatus() : 0;
            if (cs != 0) {
                /* 上一次拍摄/写入还没结束，绝不能提前重新打 S2_OFF 补丁 */
                g_tb_next_poll = now + 150u;
                break;
            }
            if (!g_tb_patched) {
                int pr = tb_s2off_apply(1);
                a7r3_log_hex("A7R4_TB_ARM_PATCH=", (unsigned long)(pr & 0xff));
                if (pr != 0) {
                    g_tb_err = (-pr) & 0xff;
                    break;
                }
            }
            g_tb_press_evt = 0;
            g_tb_cancel_evt = 0;
            tb_set_state(TB_ST_ARMED);
        } else if (r == 0) {
            if (g_tb_patched)
                (void)tb_s2off_apply(0);
        }
        break;
    }
    case TB_ST_ARMED:
        if ((unsigned)(now - g_tb_next_poll) >= 250u) {
            int r;
            g_tb_next_poll = now;
            r = tb_bulb_ready();
            if (r == 0) {
                (void)tb_s2off_apply(0);
                tb_set_state(TB_ST_WAIT);
                g_tb_next_poll = now;
                break;
            }
        }
        if (g_tb_press_evt) {
            g_tb_press_evt = 0;
            g_tb_t0 = now;
            tb_set_state(TB_ST_EXPOSING);
            a7r3_log_hex("A7R4_TB_START=", (unsigned long)tb_resolve_seconds());
        }
        break;
    case TB_ST_EXPOSING: {
        unsigned sec = tb_resolve_seconds();
        if (g_tb_cancel_evt) {
            g_tb_cancel_evt = 0;
            a7r3_log_hex("A7R4_TB_CANCEL=", (unsigned long)sec);
            g_tb_rel_try = 0;
            g_tb_rel_stage = 0;
            tb_set_state(TB_ST_RELEASING);
            break;
        }
        if ((unsigned)(now - g_tb_t0) >= TB_START_TIMEOUT) {
            a7r3_log_hex("A7R4_TB_TIMEOUT=", (unsigned long)(now - g_tb_t0));
            g_tb_rel_try = 0;
            g_tb_rel_stage = 0;
            tb_set_state(TB_ST_RELEASING);
            break;
        }
        if (sec > 0u && (unsigned)(now - g_tb_t0) >= sec * 1000u) {
            a7r3_log_hex("A7R4_TB_EXPIRE=", (unsigned long)(now - g_tb_t0));
            g_tb_rel_try = 0;
            g_tb_rel_stage = 0;
            tb_set_state(TB_ST_RELEASING);
        }
        break;
    }
    case TB_ST_RELEASING: {
        int cs;
        if (g_tb_rel_try == 0) {
            tb_cleanup_patch();
            g_tb_rel_stage = 0;
            tb_send_release();
            g_tb_rel_try = 1;
            g_tb_rel_t = now;
            break;
        }
        if (g_tb_rel_stage == 0) {
            if ((unsigned)(now - g_tb_rel_t) < 80u)
                break;
            cs = g_fn_capstatus ? g_fn_capstatus() : 0;
            if (cs == 0) {
                a7r3_log_hex("A7R4_TB_REL_DONE=", 0UL);
                g_tb_next_poll = now + 200u;
                tb_set_state(TB_ST_WAIT);
                break;
            }
            if (cs != 3) {
                if (g_fn_stopcap)
                    (void)g_fn_stopcap(1);
                g_tb_rel_stage = 1;
                g_tb_rel_t = now;
                a7r3_log_hex("A7R4_TB_STOP1=", (unsigned long)cs);
                break;
            }
            /* cs==3：相机正在处理/写入长曝 RAW，等它自己回到 0，不能重布防 */
            g_tb_rel_try = 1;
            g_tb_rel_t = now; /* 复用为重试/超时计时点 */
            g_tb_rel_stage = 3;
            break;
        }
        if (g_tb_rel_stage == 1) {
            if ((unsigned)(now - g_tb_rel_t) < 30u)
                break;
            if (g_fn_stopcap)
                (void)g_fn_stopcap(0);
            g_tb_rel_stage = 2;
            g_tb_rel_t = now;
            break;
        }
        if (g_tb_rel_stage == 2) {
            if ((unsigned)(now - g_tb_rel_t) < 30u)
                break;
            if (g_fn_stopcap)
                (void)g_fn_stopcap(4);
            g_tb_rel_stage = 4;
            g_tb_rel_t = now;
            break;
        }
        /* stage 3（cs==3 等处理完成）或 stage 4（兜底停止后等状态归零） */
        cs = g_fn_capstatus ? g_fn_capstatus() : 0;
        if (cs == 0) {
            a7r3_log_hex("A7R4_TB_REL_DONE=", (unsigned long)g_tb_rel_stage);
            g_tb_next_poll = now + 200u;
            tb_set_state(TB_ST_WAIT);
            break;
        }
        {
            unsigned sec = tb_resolve_seconds();
            unsigned lim = (sec ? sec : 60u) * 1000u + 60000u;
            if ((unsigned)(now - g_tb_rel_t) >= lim) {
                a7r3_log_hex("A7R4_TB_REL_TIMEOUT=", (unsigned long)cs);
                g_tb_next_poll = now + 1000u;
                tb_set_state(TB_ST_WAIT);
            }
        }
        break;
    }
    default:
        tb_set_state(TB_ST_OFF);
        break;
    }
}
