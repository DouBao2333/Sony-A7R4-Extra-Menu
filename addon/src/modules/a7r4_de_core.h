#ifndef A7R4_DE_CORE_H
#define A7R4_DE_CORE_H

/* 双重曝光机内合成引擎（路线A）：流式解码 N 张 JPEG -> 按模式混合 -> 编码输出。
 *
 * 设计目标：低内存（约 1MB 峰值，逐 MCU 行处理，不整张解码），
 * 适用于 A7R4 相机仅 ~125MB 总内存（空闲 ~3.4MB + 62MB page cache）。
 */

#include <stddef.h>
#include <stdint.h>

#define A7R4_DE_MODE_AVERAGE   0   /* 平均 */
#define A7R4_DE_MODE_ADD       1   /* 加法（截断到 255） */
#define A7R4_DE_MODE_LIGHTEN   2   /* 变亮（逐通道 max） */
#define A7R4_DE_MODE_DARKEN    3   /* 变暗（逐通道 min） */
#define A7R4_DE_MODE_SCREEN    4   /* 滤色 */
#define A7R4_DE_MODE_COUNT     5

#define A7R4_DE_MIN_IMG        2
#define A7R4_DE_MAX_IMG        4

#define A7R4_DE_ERR_OK           0
#define A7R4_DE_ERR_PARAM       -1
#define A7R4_DE_ERR_OPEN        -2
#define A7R4_DE_ERR_DECODE      -3
#define A7R4_DE_ERR_NOMEM       -4
#define A7R4_DE_ERR_ENCODE      -5
#define A7R4_DE_ERR_MISMATCH    -6
#define A7R4_DE_ERR_IO          -7

/* I/O 抽象：相机端用裸 syscall，宿主机测试用标准 C */
typedef struct a7r4_de_io {
    void *ctx;
    long (*read)(void *ctx, int fd, void *buf, long n);
    int  (*open_rd)(void *ctx, const char *path);
    /* flags: 0 = 创建/截断写; 1 = 追加写 */
    int  (*open_wr)(void *ctx, const char *path, int flags);
    int  (*close)(void *ctx, int fd);
    long (*write)(void *ctx, int fd, const void *buf, long n);
    /* 可选：阶段追踪钩子（tag 为短标识，v 为附带数值），用于诊断卡死位置 */
    void (*trace)(void *ctx, const char *tag, long v);
    /* 可选：每处理完一个 MCU 行让出 CPU（给相机主线程透气），可为 NULL */
    void (*idle)(void *ctx);
} a7r4_de_io_t;

/* 进度回调（可选），stage: 0=解码混合中(0..1000)，1=编码中(0..1000) */
typedef void (*a7r4_de_progress_fn)(void *ctx, int stage, int permille);

/* 合成 N 张 JPEG 到 out_path。
 * params: n=2..4; mode 见 A7R4_DE_MODE_*; quality=JPEG 质量(1..100)；
 * exif_src_path: 从这个 JPEG 源文件里复制 APP1(EXIF) 段插进输出（可为 NULL）。
 * 返回 A7R4_DE_ERR_*。
 */
int a7r4_de_compose(const a7r4_de_io_t *io,
                    const char *const *in_paths, int n,
                    int mode, int quality,
                    const char *exif_src_path,
                    const char *out_path,
                    a7r4_de_progress_fn prog, void *prog_ctx);

/* 读取 JPEG 头里的宽/高（不完整解码），返回 0 成功；用于拍照后校验。 */
int a7r4_de_probe_dims(const a7r4_de_io_t *io, const char *path,
                       int *out_w, int *out_h);

/* v50：合成主图实际写出的字节数（不含之后补的零），供上层构造 MPF 封装。 */
extern unsigned long a7r4_de_core_out_bytes;

/* v50：从合成主图生成 1616x1080 的内嵌预览 JPEG（返回 malloc 的缓冲区，调用方 free；带 SOI/EOI）。 */
int a7r4_de_make_preview(const a7r4_de_io_t *io, const char *main_path,
                         unsigned char **out_buf, long *out_len);

#endif /* A7R4_DE_CORE_H */