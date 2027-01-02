#ifndef A7R4_COMPAT_STDLIB_H
#define A7R4_COMPAT_STDLIB_H
#ifdef __cplusplus
extern "C" {
#endif
typedef __SIZE_TYPE__ size_t;
#ifndef NULL
#ifdef __cplusplus
#define NULL 0
#else
#define NULL ((void*)0)
#endif
#endif
void *malloc(size_t n);
void *calloc(size_t n, size_t sz);
void *realloc(void *p, size_t n);
void free(void *p);
int abs(int x);
#endif
#ifdef __cplusplus
}
#endif
