#ifndef A7R4_DE_FS_H
#define A7R4_DE_FS_H

/* a7r4_de_fs — 双重曝光用的相机 SD 卡文件访问层（走固件 FSYS/PrFILE/pf2 API）。
 *
 * A7R4 的 SD 卡不会以 POSIX 路径（/mnt）暴露，只能用 libInfraFsys.so 的
 * FSYS/PrFILE 接口按盘符路径（如 "E:\\DCIM\\100MSDCF\\DSC01234.JPG"）访问。
 * 这里的用法与 a7r3_shutter_sfx.c 中已真机验证过的读 SD 流程一致。
 */

#include <stdint.h>

#define A7R4_DE_FS_PATH_MAX 72

typedef struct {
    int num;                        /* 从 DSC01234.JPG 解析出的编号 */
    unsigned int size;              /* 目录项里的文件大小（FAT 簇表项） */
    char path[A7R4_DE_FS_PATH_MAX]; /* "E:\\DCIM\\100MSDCF\\DSC01234.JPG" */
} a7r4_de_ent_t;

/* 扫描统计（供上层打日志） */
extern int  a7r4_de_fs_dirs;
extern int  a7r4_de_fs_jpg;
extern int  a7r4_de_fs_oth;
extern char a7r4_de_fs_sample[32];
extern int  a7r4_de_fs_raw;       /* DCIM 里 DSC*.ARW 总数 */
extern int  a7r4_de_fs_rawnew;    /* 编号超过基线的 ARW 数（基线扫描时=0） */
extern char a7r4_de_fs_rawsample[32];

/* 解析符号，返回 0 成功 */
int a7r4_de_fs_init(void);

/* 扫描 SD 卡 DCIM：
 *   build_base=1：记录每个 DCIM 子目录的最大编号作为基线（不收集候选）
 *   build_base=0：收集编号 > 各自基线（或新目录）的 JPG，按 num 升序保留最大 cap 个
 * 返回 0 表示找到已挂载且带 DCIM 的存储卡；-1 表示没找到（卡未挂载等）。 */
int a7r4_de_fs_scan(int build_base, a7r4_de_ent_t *out, int cap,
                    int *out_cnt, int *out_max);

/* 记录当前有效的物理盘符/PrFILE 盘符（"B" / "E"），供诊断日志用 */
void a7r4_de_fs_get_letters(char *phys, char *pf);

/* 文件接口（句柄为小整数下标，<0 表示失败） */
int  a7r4_de_fs_open_rd(const char *path);
int  a7r4_de_fs_open_wr(const char *path);
long a7r4_de_fs_read(int fd, void *buf, long n);
long a7r4_de_fs_seek(int fd, long off);
long a7r4_de_fs_write(int fd, const void *buf, long n);
int  a7r4_de_fs_close(int fd);
/* 已写入某写句柄的字节数（total + 缓冲中未落盘），用于补零对齐原图大小 */
long a7r4_de_fs_written(int fd);

int  a7r4_de_fs_rename(const char *from, const char *to);
int  a7r4_de_fs_remove(const char *path);

/* 持久化事件日志：同时写 /mnt/A7DE.TXT 与 SD 卡根 A7DE.TXT（卡死重启后仍可查看） */
void a7r4_de_fs_jrn_begin(void);
void a7r4_de_fs_jrn(const char *s);

/* IO 统计（诊断合成耗时用） */
extern unsigned long a7r4_de_fs_rd_calls, a7r4_de_fs_rd_bytes;
extern unsigned long a7r4_de_fs_wr_calls, a7r4_de_fs_wr_bytes;
extern unsigned long a7r4_de_fs_locks;

#endif /* A7R4_DE_FS_H */