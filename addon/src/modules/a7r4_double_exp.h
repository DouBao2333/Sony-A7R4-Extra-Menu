#ifndef A7R4_DOUBLE_EXP_H
#define A7R4_DOUBLE_EXP_H

/* 双重曝光（机内 JPEG 合成，路线A）
 * 菜单（tab7 第 6 页）通过下面的 get/set/start/stop 接口读写；
 * a7r4_de_tick() 由 stage2 主循环 ~每 15ms 调用一次。
 */

#define A7R4_DE_IMG_MIN      2
#define A7R4_DE_IMG_MAX      4
#define A7R4_DE_IMG_DEFAULT  2
#define A7R4_DE_IMG_NUM      (A7R4_DE_IMG_MAX - A7R4_DE_IMG_MIN + 1)

#define A7R4_DE_MODE_AVERAGE  0
#define A7R4_DE_MODE_ADD      1
#define A7R4_DE_MODE_LIGHTEN  2
#define A7R4_DE_MODE_DARKEN   3
#define A7R4_DE_MODE_SCREEN   4   /* 滤色 */
#define A7R4_DE_MODE_COUNT    5

#define A7R4_DE_SW_OFF        0   /* 关闭（正常拍 JPG 绝不触发） */
#define A7R4_DE_SW_SINGLE     1   /* 单次开启（拍完 1 组自动关闭） */
#define A7R4_DE_SW_CONTINUOUS 2   /* 连续开启（拍完继续下一组，手动关闭） */

int  a7r4_de_get_mode(void);
void a7r4_de_set_mode(int m);
int  a7r4_de_get_count(void);
void a7r4_de_set_count(int n);
int  a7r4_de_get_ghost(void);      /* 0=关闭 1=25% 2=40% 3=60% */
void a7r4_de_set_ghost(int sel);
int  a7r4_de_get_switch(void);     /* 0=关闭 1=单次开启 2=连续开启 */
void a7r4_de_set_switch(int sw);
int  a7r4_de_is_running(void);
int  a7r4_de_shots_done(void);
int  a7r4_de_fail_code(void);
int  a7r4_de_last_ok(void);
void a7r4_de_start(void);
void a7r4_de_stop(void);
void a7r4_de_reset(void);
void a7r4_de_tick(void);
const char *a7r4_de_mode_name(int m);

#endif /* A7R4_DOUBLE_EXP_H */