#ifndef A7R4_TINY_AI_H
#define A7R4_TINY_AI_H

#include <stdint.h>

/*
 * A7R4 纯内存自训练轻量 AI 目标检测与自动追焦模块 (v3 小目标多核版)
 *
 * 1. 取景帧来源：零内核模块，通过 /proc/udm/dmm_units 动态定位索尼 ISP 原生
 *    4 缓冲实时取景金字塔（type=0x00030700）：
 *      - offset 0x000000: 640x426 UYVY（完整高分实时画面，支持 SAHI 2x/2.5x 局部裁剪）
 *      - offset 0x096000: 320x213 UYVY（硬件 1/2 缩放，兼容旧模型全图采样）
 * 2. 推理引擎：纯 C 无依赖、全定点 INT8/INT32（ARMv7 edsp SMLAD + 3 核并行池），
 *    支持 .a7ai v1/v2/v3，新增 OP_SPD2X 无损空域转通道与 OP_UPSAMPLE2X 微型 FPN
 *    高分辨率 stride-4 检测头，支持高达 160x112 输入与 192 KB 模型权重。
 * 3. 联动输出：实时取景 OSD 框选显示 + SAHI 小目标 ROI 锁定追踪 + 索尼原厂实时追焦
 *    CmnViewModelWrpCamTracking::doTrackingOn(osd_x, osd_y)。
 */

#define A7AI_MAGIC            0x49413741u /* "A7AI" */
#define A7AI_VERSION          3u
#define A7AI_MAX_CLASSES      8
#define A7AI_MAX_LAYERS       36
#define A7AI_MAX_SD_MODELS    15
#define A7AI_BUILTIN_CNT      1
#define A7AI_MAX_TOTAL_MODELS (A7AI_BUILTIN_CNT + A7AI_MAX_SD_MODELS)
#define A7AI_MODEL_BUF_CAP    196608u     /* 最大支持 192 KB 模型权重文件 */

/* AI 工作模式 */
enum {
    A7R4_AI_MODE_OFF   = 0, /* 关闭 */
    A7R4_AI_MODE_OSD   = 1, /* 仅 OSD 实时框选显示 */
    A7R4_AI_MODE_TRACK = 2, /* 框选 + 自动触发索尼实时追焦 */
    A7R4_AI_MODE_COUNT = 3
};

/* 检测灵敏度（置信度阈值） */
enum {
    A7R4_AI_SENS_LOW   = 0, /* 严格（高置信度 >= 72%） */
    A7R4_AI_SENS_MID   = 1, /* 标准（>= 58%） */
    A7R4_AI_SENS_HIGH  = 2, /* 灵敏（>= 45%） */
    A7R4_AI_SENS_COUNT = 3
};

/* 远距小目标增强（SAHI 双尺度高清局部裁剪） */
enum {
    A7R4_AI_SAHI_AUTO  = 0, /* 智能双尺度（全图 + 2x 高清 ROI 追踪/巡天） */
    A7R4_AI_SAHI_OFF   = 1, /* 仅全图（全视野最高帧率） */
    A7R4_AI_SAHI_ZOOM  = 2, /* 远距强巡航（全图 + 2.5x 高清分块巡检） */
    A7R4_AI_SAHI_COUNT = 3
};

/* .a7ai 模型文件二进制头（固定 176 字节，小端） */
struct a7ai_header {
    uint32_t magic;
    uint32_t version;
    uint32_t total_bytes;
    uint32_t crc32;
    uint16_t in_w;
    uint16_t in_h;
    uint8_t  in_c;
    uint8_t  num_classes;
    uint8_t  num_layers;
    uint8_t  flags;
    char     model_name[24];
    char     class_names[A7AI_MAX_CLASSES][16];
};

enum {
    A7AI_OP_CONV3X3    = 1, /* 标准 3x3 卷积 (pad=1, stride=1/2) */
    A7AI_OP_DW3X3      = 2, /* 深度可分离 3x3 卷积 (pad=1, stride=1/2) */
    A7AI_OP_PW1X1      = 3, /* 逐点 1x1 卷积 (stride=1) */
    A7AI_OP_SPD2X      = 4, /* Space-to-Depth 2x2 无损下采样 (H,W,C)->(H/2,W/2,4C) */
    A7AI_OP_UPSAMPLE2X = 5  /* 2x 最近邻上采样 (H,W,C)->(2H,2W,C)，可融合 FPN 旁路 */
};

/* 层扩展标志（位于 a7ai_layer_desc.ext_flags，v1 模型为 0，完全向下兼容） */
#define A7AI_LF_SAVE_SKIP     0x01u /* 层输出备份到残差跳连缓冲 g_act_skip */
#define A7AI_LF_ADD_SKIP      0x02u /* PW1X1 量化至有符号 [-127..127] 后与 g_act_skip 相加 */
#define A7AI_LF_SAVE_FPN      0x04u /* 层输出备份到高分 FPN 旁路缓冲 g_act_fpn */
#define A7AI_LF_ADD_FPN       0x08u /* UPSAMPLE2X/PW1X1 输出与 g_act_fpn 同尺度饱和相加 */
#define A7AI_LF_CAT_FPN       0x10u /* UPSAMPLE2X 输出按通道拼接 g_act_fpn (out_c = in_c + fpn_c) */

struct a7ai_layer_desc {
    uint8_t  op;
    uint8_t  stride;
    uint8_t  relu;        /* 0=linear(clamp -127..127), 1=relu(clamp 0..127) */
    uint8_t  ext_flags;   /* A7AI_LF_* 残差 / FPN 跳连控制位 */
    uint16_t in_c;
    uint16_t out_c;
    uint32_t w_off;       /* 相对 header+layer_descs 之后的 payload 偏移 */
    uint32_t b_off;       /* int32_t bias[out_c] */
    uint32_t m_off;       /* int32_t mult[out_c] (定点数 >> 24) */
};

/* 生命周期与后台线程 */
int  a7r4_ai_install(void);
void a7r4_ai_remove(void);
void a7r4_ai_main_tick(void); /* 由输入主线程代跑 doTrackingOn / getObjectTrackingStatus */

/* 用户配置项（Tab 7 Page 8） */
int  a7r4_ai_get_mode(void);
void a7r4_ai_set_mode(int mode);

int  a7r4_ai_get_target_cls(void);     /* 0 = 全部前景类别, 1..(C-1) = 指定类别 */
void a7r4_ai_set_target_cls(int cls);
int  a7r4_ai_target_cls_count(void);   /* 当前模型可选条目数 (= num_classes) */
const char *a7r4_ai_target_cls_label(int idx);

int  a7r4_ai_get_sens(void);
void a7r4_ai_set_sens(int sens);

int  a7r4_ai_get_sahi_mode(void);
void a7r4_ai_set_sahi_mode(int sahi);
const char *a7r4_ai_sahi_label(int sahi);

int  a7r4_ai_get_selected_model(void);
void a7r4_ai_select_model(int idx);
int  a7r4_ai_model_count(void);
int  a7r4_ai_sd_model_count(void);
const char *a7r4_ai_model_name(int idx);
int  a7r4_ai_rescan_sd_sync(void);

const char *a7r4_ai_mode_label(int mode);
const char *a7r4_ai_sens_label(int sens);

/* 状态诊断（供菜单提示行与日志） */
unsigned a7r4_ai_last_inf_ms(void);
int      a7r4_ai_last_det_cls(void);
int      a7r4_ai_last_det_conf(void);
unsigned a7r4_ai_frames_run(void);
void     a7r4_ai_reset(void);

/* 供 a7r4_fb.c 在实时取景下安全控制 AI 框选叠加层 */
int  a7r4_ai_allow_osd_stamp(void);

#endif /* A7R4_TINY_AI_H */
