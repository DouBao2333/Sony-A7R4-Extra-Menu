#define BUILD "20240101"
#define INLINE __inline__ __attribute__((always_inline))
#define THREAD_LOCAL
#define PACKAGE_NAME "libjpeg-turbo"
#define VERSION "2.1.5.1"
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 8
#define SIZEOF_SIZE_T 8
#else
#define SIZEOF_SIZE_T 4
#endif
#if defined(__GNUC__)
#define HAVE_BUILTIN_CTZL 1
#endif
#define FALLTHROUGH __attribute__((fallthrough));
