#ifndef A7R4_DE_SYNC_H
#define A7R4_DE_SYNC_H

/* pthread 的最小声明（freestanding 构建没有 pthread.h）。
 * 相机 libpthread-2.11.2.so 与宿主测试的 pthread 实现 ABI 一致：
 * pthread_t = unsigned long，互斥量/条件变量/属性对象用不透明对齐缓冲。 */

extern int pthread_create(unsigned long *tid, const void *attr,
                          void *(*fn)(void *), void *arg) __attribute__((weak));
extern int pthread_join(unsigned long tid, void **ret) __attribute__((weak));
extern int pthread_mutex_init(void *m, const void *attr) __attribute__((weak));
extern int pthread_mutex_lock(void *m) __attribute__((weak));
extern int pthread_mutex_unlock(void *m) __attribute__((weak));
extern int pthread_mutex_destroy(void *m) __attribute__((weak));
extern int pthread_cond_init(void *c, const void *attr) __attribute__((weak));
extern int pthread_cond_wait(void *c, void *m) __attribute__((weak));
extern int pthread_cond_broadcast(void *c) __attribute__((weak));
extern int pthread_cond_destroy(void *c) __attribute__((weak));
extern int pthread_attr_init(void *a) __attribute__((weak));
extern int pthread_attr_setstacksize(void *a, unsigned long sz) __attribute__((weak));
extern int pthread_attr_destroy(void *a) __attribute__((weak));

#define A7R_DE_MUTEX_BYTES 128
#define A7R_DE_COND_BYTES  128
#define A7R_DE_ATTR_BYTES  128
#define A7R_DE_TH_STACK    (256u * 1024u)

#endif
