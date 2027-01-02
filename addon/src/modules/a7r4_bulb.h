#ifndef A7R4_BULB_H
#define A7R4_BULB_H

/* A7R4 长曝功能：
 *  - 定时B门：M 档 BULB 下按一次快门，保持设定秒数后自动释放（1..600s）
 *  - 长曝14位RAW：打开后对 av-cam.bin 运行期代码做 4 字节补丁，B门/长曝保持 14-bit RAW
 * 菜单（tab7 第 6 页）通过 get/set 接口读写；a7r4_bulb_tick() 由 stage2 主循环调用。
 */

#define A7R4_TB_OPT_OFF     0
#define A7R4_TB_OPT_CUSTOM  9
#define A7R4_TB_OPT_COUNT   10
#define A7R4_TB_CUSTOM_NUM  33
#define A7R4_TB_CUSTOM_DEF  12   /* 默认 30 秒 */

int  a7r4_bulb_get_opt(void);
void a7r4_bulb_set_opt(int opt);
int  a7r4_bulb_get_custom_idx(void);
void a7r4_bulb_set_custom_idx(int idx);
unsigned a7r4_bulb_current_seconds(void);
int  a7r4_bulb_state(void);          /* 0=关 1=等待布防 2=已布防 3=曝光中 4=释放中 */
int  a7r4_bulb_last_err(void);
int  a7r4_bulb_dbg_mode(void);
int  a7r4_bulb_dbg_shutter(void);
void a7r4_bulb_reset(void);
void a7r4_bulb_tick(void);

int  a7r4_b14_get_enabled(void);
int  a7r4_b14_last_err(void);
void a7r4_b14_set_enabled(int on);
void a7r4_b14_reset(void);

#endif /* A7R4_BULB_H */
