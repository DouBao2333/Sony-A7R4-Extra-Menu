#ifndef A7R4_DE_GHOST_H
#define A7R4_DE_GHOST_H

/* 双重曝光「残影」：把第一张 JPEG 解码成 320x240 级别的 RGB444 缩略图并
 * 交给 a7r4_fb 在实时取景上按透明度叠加（洋葱皮对位）。 */
int  a7r4_de_ghost_load(const char *path, int weight_0_15);
void a7r4_de_ghost_off(void);
void a7r4_de_ghost_pause(void);
int  a7r4_de_ghost_active(void);

#endif
