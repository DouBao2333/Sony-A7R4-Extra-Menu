/*
 * a7r4_wifi_share.c — Sony A7R4 (ILCE-7RM4 FW 1.20) Pure-RAM 5GHz Wi-Fi AP,
 *                     Dual-Slot Media Indexer, HTTP Photo Gallery (:8080),
 *                     and Dual-QR Framebuffer Overlay.
 *
 * Strictly zero flash/NVRAM writes: all temp files live in /tmp/a7r4_net.
 * Designed for freestanding ARM32 (-nostdlib -ffreestanding -fno-builtin) linked
 * against A7R4's stock libc-2.11.2.so, libdl-2.11.2.so, libpthread-2.11.2.so.
 */
#include "a7r4_wifi_share.h"
#include "a7r4_qr.h"
#include "a7r4_share_web.h"
#include "a7r4_fb.h"
#include "a7r3_input.h"
#include "a7r3_sys.h"

#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * Minimal freestanding POSIX / Linux ARM32 ABI declarations
 * ========================================================================= */
#define AF_UNIX        1
#define AF_INET        2
#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOL_SOCKET     1
#define IPPROTO_TCP    6
#define TCP_NODELAY    1
#define SO_REUSEADDR   2
#define SO_SNDBUF      7
#define SO_RCVTIMEO    20
#define SO_SNDTIMEO    21
#define MSG_DONTWAIT   0x40
#define MSG_NOSIGNAL   0x4000
#define SHUT_RDWR      2

#define POLLIN         0x0001
#define POLLOUT        0x0004
#define EINTR          4
#define EAGAIN         11
#define EWOULDBLOCK    11
#define F_OK           0
#define X_OK           1
#define SEEK_SET       0
#define SEEK_END       2
#define WNOHANG        1
#define SIGTERM        15
#define SIGKILL        9
#define O_NONBLOCK     04000
#define O_DIRECTORY    040000

#define IFNAMSIZ       16
#define IFF_UP         0x1
#define IFF_RUNNING    0x40
#define SIOCGIFFLAGS   0x8913UL
#define SIOCSIFFLAGS   0x8914UL
#define SIOCGIFADDR    0x8915UL
#define SIOCSIFADDR    0x8916UL
#define SIOCSIFNETMASK 0x891cUL

#define SYS_ARM_INIT_MODULE    128L
#define SYS_ARM_DELETE_MODULE  129L
#define SYS_ARM_GETDENTS64     217L

struct a7_in_addr { uint32_t s_addr; };
struct a7_sockaddr { uint16_t sa_family; char sa_data[14]; };
struct a7_sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    struct a7_in_addr sin_addr;
    uint8_t sin_zero[8];
};
struct a7_sockaddr_un {
    uint16_t sun_family;
    char sun_path[108];
};
struct a7_ifreq {
    char ifr_name[IFNAMSIZ];
    union {
        struct a7_sockaddr ifru_addr;
        int16_t ifru_flags;
        uint8_t pad[24];
    } ifr_ifru;
};
struct a7_pollfd {
    int fd;
    int16_t events;
    int16_t revents;
};
struct a7_timeval {
    long tv_sec;
    long tv_usec;
};
struct a7_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[1];
};

/* glibc 2.11 pthread_mutex_t on ARM32 is 24 bytes (6 words), zero-initialized;
 * pthread_attr_t on ARM32 is 36 bytes (9 words). */
typedef struct { uint32_t opaque[6]; } a7_mutex_t;
typedef struct { uint32_t opaque[9]; } a7_pthread_attr_t;

extern int   *__errno_location(void);
extern void  *dlsym(void *handle, const char *symbol);
extern int    socket(int domain, int type, int protocol);
extern int    bind(int fd, const struct a7_sockaddr *addr, uint32_t len);
extern int    listen(int fd, int backlog);
extern int    accept(int fd, struct a7_sockaddr *addr, uint32_t *len);
extern int    connect(int fd, const struct a7_sockaddr *addr, uint32_t len);
extern int    setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen);
extern long   recv(int fd, void *buf, size_t len, int flags);
extern long   send(int fd, const void *buf, size_t len, int flags);
extern int    shutdown(int fd, int how);
extern int    poll(struct a7_pollfd *fds, unsigned long nfds, int timeout);
extern int    open(const char *path, int flags, ...);
extern long   read(int fd, void *buf, size_t len);
extern long   write(int fd, const void *buf, size_t len);
extern long   lseek(int fd, long off, int whence);
extern int    close(int fd);
extern int    mkdir(const char *path, uint32_t mode);
extern int    unlink(const char *path);
extern int    access(const char *path, int mode);
extern int    ioctl(int fd, unsigned long req, ...);
extern int    fork(void);
extern int    execv(const char *path, char *const argv[]);
extern int    waitpid(int pid, int *status, int options);
extern int    kill(int pid, int sig);
extern int    dup2(int oldfd, int newfd);
extern int    setsid(void);
extern int    getpid(void);
extern void   _exit(int status);
extern int    usleep(unsigned usec);
extern void  *malloc(size_t n);
extern void  *calloc(size_t nmemb, size_t size);
extern void   free(void *p);
extern void   qsort(void *base, size_t nmemb, size_t size,
                    int (*compar)(const void *, const void *));
extern int    snprintf(char *buf, size_t size, const char *fmt, ...);
extern int    strcmp(const char *a, const char *b);
extern int    strncmp(const char *a, const char *b, size_t n);
extern char  *strstr(const char *hay, const char *needle);
extern char  *strchr(const char *s, int c);
extern size_t strlen(const char *s);
extern void  *memcpy(void *dst, const void *src, size_t n);
extern void  *memset(void *dst, int c, size_t n);
extern void  *memmove(void *dst, const void *src, size_t n);
extern uint32_t inet_addr(const char *cp);
extern char  *inet_ntoa(struct a7_in_addr in);
extern uint16_t htons(uint16_t hostshort);
extern long   syscall(long number, ...);
extern int    pthread_create(unsigned long *tid, const void *attr,
                             void *(*fn)(void *), void *arg);
extern int    pthread_detach(unsigned long tid);
extern int    pthread_attr_init(a7_pthread_attr_t *attr);
extern int    pthread_attr_setstacksize(a7_pthread_attr_t *attr, size_t stacksize);
extern int    pthread_attr_destroy(a7_pthread_attr_t *attr);
extern int    pthread_mutex_lock(a7_mutex_t *m);
extern int    pthread_mutex_unlock(a7_mutex_t *m);

/* =========================================================================
 * Camera native symbol prototypes (resolved dynamically via dlsym(NULL, ...))
 * ========================================================================= */
typedef int (*fn_init_wlan_t)(void);
typedef int (*fn_start_wlan_t)(uint8_t mfg_mode, uint8_t pwr_mode, uint8_t flag);
typedef int (*fn_stop_wlan_t)(uint8_t test_mode);
typedef int (*fn_port_start_bcm_t)(void);
typedef int (*fn_port_stop_bcm_t)(void);
typedef int (*fn_load_drv_bcm_t)(uint8_t mfg_mode, uint8_t pwr_mode, uint8_t flag);
typedef int (*fn_unload_drv_bcm_t)(void);
typedef int (*fn_get_bcmdhd_args_t)(uint8_t pwr_mode, char *out_buf,
                                    uint8_t mfg_mode, char flag4, uint8_t flag5);
typedef int (*fn_wlan_max_perf_t)(void);

typedef uint32_t (*fn_fsys_mounts_t)(void);
typedef int      (*fn_fsys_find_first_t)(const char *pattern, uint32_t attr_mask, void *find_info);
typedef int      (*fn_fsys_find_next_t)(void *find_info);
typedef int      (*fn_fsys_open_t)(const char *path, int *out_fh, uint32_t mode);
typedef int      (*fn_fsys_read_t)(int fh, void *buf, uint32_t size);
typedef int      (*fn_fsys_seek_t)(int fh, int64_t offset, int whence, int64_t *out_pos);
typedef int      (*fn_fsys_close_t)(int fh);

typedef int (*fn_upm_gen_id_t)(uint32_t owner_id, uint32_t *out_id);
typedef int (*fn_upm_rel_id_t)(uint32_t id);
typedef int (*fn_upm_set_dis_apo_t)(uint32_t id);
typedef int (*fn_upm_clr_dis_apo_t)(uint32_t id);

/* =========================================================================
 * Constants & state
 * ========================================================================= */
#define NET_RUN_DIR       "/tmp/a7r4_net"
#define NET_WPA_RUN_DIR   "/tmp/a7r4_net/run"
#define NET_WPA_CONF      "/tmp/a7r4_net/wpa.conf"
#define NET_WPA_LOG       "/tmp/a7r4_net/wpa.log"
#define NET_DHCPD_CONF    "/tmp/a7r4_net/dhcpd.conf"
#define NET_DHCPD_LEASES  "/tmp/a7r4_net/dhcpd.leases"
#define NET_DHCPD_PID     "/tmp/a7r4_net/dhcpd.pid"
#define NET_DHCPD_LOG     "/tmp/a7r4_net/dhcpd.log"
#define NET_WL_LOG        "/tmp/a7r4_net/wl.log"

#define SHARE_SSID        "A7R4-Share"
#define SHARE_PASS        "12345678"
#define SHARE_AP_IP       "192.168.43.1"
#define SHARE_HTTP_PORT   8080

#define MEDIA_MAX_ITEMS   2048u
#define MEDIA_KIND_JPG    1u
#define MEDIA_KIND_ARW    2u
#define MEDIA_KIND_MP4    3u

typedef struct {
    uint32_t id;
    uint8_t  kind;     /* 1=jpg, 2=arw, 3=mp4 */
    uint8_t  slot;     /* 1=Slot1(B:), 2=Slot2(A:) */
    uint16_t year;
    uint8_t  month, day, hour, min, sec;
    uint64_t size;
    char     name[32];
    char     path[80];
} share_media_t;

static a7_mutex_t g_ctl_mtx;
static a7_mutex_t g_req_mtx;
static a7_mutex_t g_ov_mtx;
static a7_mutex_t g_fs_mtx;
static a7_mutex_t g_media_mtx;
static a7_mutex_t g_card_mtx;
static a7_mutex_t g_http_mtx;

static volatile int g_inited;
static volatile int g_want_mode;
static volatile int g_active_mode;
static volatile unsigned g_req_gen;
static volatile int g_worker_running;
static volatile int g_qr_visible;
static volatile int g_pin_enabled;
static volatile int g_worker_cancel;
static volatile int g_worker_busy;
static volatile int g_http_running;
static volatile unsigned g_http_gen;
static volatile int g_http_clients;
static volatile int g_http_file_streams;
static volatile int g_listen_fd = -1;
static volatile int g_rescan_req;
static volatile unsigned g_qr_shown_ms;
static volatile unsigned g_qr_act_seq;
static uint16_t g_card_ram[A7R4_QR_CARD_W * A7R4_QR_CARD_H] __attribute__((aligned(8)));

static int  g_wpa_pid = -1;
static int  g_dhcpd_pid = -1;
static int  g_hw_owned;
static int  g_hw_opmode2;
static int  g_hw_used_stock_start;
static int  g_ap_started;
static uint32_t g_upm_id;
static int  g_upm_locked;

static char g_ip_str[24];
static char g_band_str[16];
static char g_pin_str[8];
static char g_status_menu[48];
static char g_cred_menu[48];
static a7r4_qr_card_t g_card;

static share_media_t *g_media;
static uint32_t g_media_cnt;

/* Cached Fsys pointers */
static fn_fsys_mounts_t     g_fs_mounts;
static fn_fsys_find_first_t g_fs_first;
static fn_fsys_find_next_t  g_fs_next;
static fn_fsys_open_t       g_fs_open;
static fn_fsys_read_t       g_fs_read;
static fn_fsys_seek_t       g_fs_seek;
static fn_fsys_close_t      g_fs_close;

/* =========================================================================
 * Small utilities
 * ========================================================================= */
static void log_msg(const char *tag, const char *msg)
{
    a7r3_log_str("A7R4_WIFI ");
    a7r3_log_str(tag);
    if (msg) {
        a7r3_log_str(" ");
        a7r3_log_str(msg);
    }
    a7r3_log_str("\n");
}

static char to_lower_c(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t sl = strlen(s), fl = strlen(suf), i;
    if (sl < fl) return 0;
    for (i = 0u; i < fl; i++) {
        if (to_lower_c(s[sl - fl + i]) != to_lower_c(suf[i]))
            return 0;
    }
    return 1;
}

static int write_text_file(const char *path, const char *s)
{
    int fd = open(path, A7R3_O_WRONLY | A7R3_O_CREAT | A7R3_O_TRUNC, 0644);
    size_t len, off = 0u;
    if (fd < 0) return -1;
    len = strlen(s);
    while (off < len) {
        long w = write(fd, s + off, len - off);
        if (w <= 0) { close(fd); return -1; }
        off += (size_t)w;
    }
    close(fd);
    return 0;
}

static int file_has_substr(const char *path, const char *needle)
{
    int fd = open(path, A7R3_O_RDONLY, 0);
    char buf[2048];
    size_t keep = 0u;
    long n;
    int found = 0;
    if (fd < 0) return 0;
    while ((n = read(fd, buf + keep, sizeof(buf) - 1u - keep)) > 0) {
        size_t tot = keep + (size_t)n;
        buf[tot] = '\0';
        if (strstr(buf, needle)) { found = 1; break; }
        keep = (tot > 64u) ? 64u : tot;
        if (keep > 0u) memmove(buf, buf + tot - keep, keep);
    }
    close(fd);
    return found;
}

static const char *find_bin(const char *const *cands, size_t n)
{
    size_t i;
    for (i = 0u; i < n; i++) {
        if (access(cands[i], X_OK) == 0)
            return cands[i];
    }
    return NULL;
}

static void close_inherited_fds(void)
{
    int dfd = open("/proc/self/fd", A7R3_O_RDONLY | O_DIRECTORY, 0);
    if (dfd >= 0) {
        char buf[1024];
        for (;;) {
            long nr = syscall(SYS_ARM_GETDENTS64, dfd, buf, (long)sizeof(buf));
            long pos = 0;
            if (nr <= 0) break;
            while (pos < nr) {
                const struct a7_dirent64 *d = (const struct a7_dirent64 *)(buf + pos);
                if (d->d_reclen == 0u) break;
                if (d->d_name[0] >= '0' && d->d_name[0] <= '9') {
                    int fd = 0, ok = 1;
                    const char *p = d->d_name;
                    while (*p) {
                        if (*p < '0' || *p > '9') { ok = 0; break; }
                        fd = fd * 10 + (*p - '0');
                        p++;
                    }
                    if (ok && fd > 2 && fd != dfd)
                        (void)close(fd);
                }
                pos += (long)d->d_reclen;
            }
        }
        close(dfd);
        return;
    }
    {
        int fd;
        for (fd = 3; fd < 256; fd++)
            (void)close(fd);
    }
}

static int spawn_bg(const char *const argv[], const char *log_path, int *out_pid)
{
    int pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int fd, dn;
        (void)setsid();
        fd = open(log_path ? log_path : "/dev/null",
                  A7R3_O_WRONLY | A7R3_O_CREAT | A7R3_O_TRUNC, 0644);
        if (fd >= 0) {
            (void)dup2(fd, 1);
            (void)dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        dn = open("/dev/null", A7R3_O_RDONLY, 0);
        if (dn >= 0) {
            (void)dup2(dn, 0);
            if (dn > 2) close(dn);
        }
        close_inherited_fds();
        (void)execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (out_pid) *out_pid = pid;
    return 0;
}

static int pid_alive(int pid)
{
    int st = 0, w;
    if (pid <= 1) return 0;
    w = waitpid(pid, &st, WNOHANG);
    if (w == pid) return 0;
    if (w == 0) return 1;
    return (kill(pid, 0) == 0);
}

static int run_wait(const char *const argv[], const char *log_path, int timeout_ms)
{
    int pid = -1, elapsed = 0, st = 0;
    if (spawn_bg(argv, log_path, &pid) != 0)
        return -1;
    while (elapsed < timeout_ms) {
        int w;
        if (g_worker_cancel) {
            (void)kill(pid, SIGTERM);
            usleep(80000u);
            if (pid_alive(pid)) (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &st, WNOHANG);
            return -2;
        }
        w = waitpid(pid, &st, WNOHANG);
        if (w == pid) return ((st & 0x7f) == 0) ? ((st >> 8) & 0xff) : -3;
        if (w < 0) {
            if (kill(pid, 0) != 0) return 0;
        }
        usleep(40000u);
        elapsed += 40;
    }
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &st, WNOHANG);
    return -4;
}

static void kill_proc(int *ppid)
{
    int pid, i;
    if (!ppid || *ppid <= 1) return;
    pid = *ppid;
    *ppid = -1;
    if (!pid_alive(pid)) return;
    (void)kill(pid, SIGTERM);
    for (i = 0; i < 10; i++) {
        usleep(50000u);
        if (!pid_alive(pid)) return;
    }
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, NULL, WNOHANG);
}

/* =========================================================================
 * UPM auto-power-off inhibition
 * ========================================================================= */
static void upm_acquire(void)
{
    /* Deliberately no-op: do not lock UPM power-off state machine so physical
     * power switch always shuts down the camera cleanly without battery pull. */
    (void)g_upm_id;
    (void)g_upm_locked;
}

static void upm_release(void)
{
    g_upm_locked = 0;
    g_upm_id = 0u;
}

/* =========================================================================
 * Network interface & BCM4339 hardware control
 * ========================================================================= */
static int has_net_if(const char *ifname)
{
    char p[64];
    snprintf(p, sizeof(p), "/sys/class/net/%s/address", ifname);
    return access(p, F_OK) == 0;
}

static int get_if_ipv4(const char *ifname, char *out_ip, size_t cap)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct a7_ifreq ifr;
    int ok = 0;
    if (s < 0) return 0;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifname);
    if (ioctl(s, SIOCGIFADDR, &ifr) == 0) {
        struct a7_sockaddr_in *sin = (struct a7_sockaddr_in *)&ifr.ifr_ifru.ifru_addr;
        const char *ip = inet_ntoa(sin->sin_addr);
        if (ip && ip[0] && strcmp(ip, "0.0.0.0") != 0) {
            snprintf(out_ip, cap, "%s", ip);
            ok = 1;
        }
    }
    close(s);
    return ok;
}

static int set_if_ipv4_up(const char *ifname, const char *ip_str, const char *mask_str)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct a7_ifreq ifr;
    struct a7_sockaddr_in *sin;
    if (s < 0) return -1;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifname);
    sin = (struct a7_sockaddr_in *)&ifr.ifr_ifru.ifru_addr;
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = inet_addr(ip_str);
    if (ioctl(s, SIOCSIFADDR, &ifr) != 0) { close(s); return -2; }
    sin->sin_addr.s_addr = inet_addr(mask_str);
    if (ioctl(s, SIOCSIFNETMASK, &ifr) != 0) { close(s); return -3; }
    if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
        ifr.ifr_ifru.ifru_flags = (int16_t)(ifr.ifr_ifru.ifru_flags | IFF_UP | IFF_RUNNING);
        (void)ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    close(s);
    return 0;
}

static void set_if_down(const char *ifname)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct a7_ifreq ifr;
    if (s < 0) return;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifname);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
        ifr.ifr_ifru.ifru_flags = (int16_t)(ifr.ifr_ifru.ifru_flags & ~IFF_UP);
        (void)ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    close(s);
}

static int insmod_file(const char *ko_path, const char *opts)
{
    int fd = open(ko_path, A7R3_O_RDONLY, 0);
    long sz, off = 0, rc;
    uint8_t *buf;
    if (fd < 0) return -1;
    sz = lseek(fd, 0, SEEK_END);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { close(fd); return -2; }
    (void)lseek(fd, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { close(fd); return -3; }
    while (off < sz) {
        long r = read(fd, buf + off, (size_t)(sz - off));
        if (r <= 0) { free(buf); close(fd); return -4; }
        off += r;
    }
    close(fd);
    rc = syscall(SYS_ARM_INIT_MODULE, buf, (unsigned long)sz, opts ? opts : "");
    free(buf);
    /* rc == 0 or already loaded (sysfs exists) */
    return (rc == 0) ? 0 : -5;
}

static void rmmod_retry(const char *mod, const char *sys_path)
{
    int i;
    if (access(sys_path, F_OK) != 0) return;
    for (i = 0; i < 10; i++) {
        if (syscall(SYS_ARM_DELETE_MODULE, mod, O_NONBLOCK) == 0 ||
            access(sys_path, F_OK) != 0)
            return;
        usleep(50000u);
    }
}

static int spawn_small_thread(void *(*fn)(void *), void *arg)
{
    a7_pthread_attr_t attr;
    unsigned long tid = 0u;
    int rc;
    if (pthread_attr_init(&attr) == 0) {
        (void)pthread_attr_setstacksize(&attr, 262144u);
        rc = pthread_create(&tid, &attr, fn, arg);
        (void)pthread_attr_destroy(&attr);
    } else {
        rc = pthread_create(&tid, NULL, fn, arg);
    }
    if (rc == 0)
        (void)pthread_detach(tid);
    return rc;
}

static void run_wl_preinit(void)
{
    if (access("/usr/bin/wl", X_OK) != 0) return;
    /* Single fork via /bin/sh:
     * 1) MUST set country CN via wl ioctl to unlock 5GHz Ch149/Ch36 AP beacon
     *    (camera has no crda daemon, so wpa.conf country= alone cannot unlock XR NVRAM).
     * 2) Cap 5GHz at 20/40MHz (bw_cap 5g 3) + dynamic_bw 0 + roam_off 1 + txbf 0
     *    for rock-solid 5GHz streaming without VHT 80MHz disconnects. */
    {
        const char *const argv[] = {
            "/bin/sh", "-c",
            "/usr/bin/wl -i wlan0 mpc 0;"
            "/usr/bin/wl -i wlan0 PM 0;"
            "/usr/bin/wl -i wlan0 country CN || /usr/bin/wl -i wlan0 country US;"
            "/usr/bin/wl -i wlan0 roam_off 1;"
            "/usr/bin/wl -i wlan0 dynamic_bw 0;"
            "/usr/bin/wl -i wlan0 bw_cap 5g 3;"
            "/usr/bin/wl -i wlan0 txbf 0;"
            "/usr/bin/wl -i wlan0 stbc_tx 0",
            NULL
        };
        (void)run_wait(argv, NET_WL_LOG, 2000);
    }
}

static void run_wl_post_ap(int is_5g)
{
    if (access("/usr/bin/wl", X_OK) != 0) return;
    {
        const char *cmd = is_5g
            ? "/usr/bin/wl -i wlan0 PM 0;"
              "/usr/bin/wl -i wlan0 mpc 0;"
              "/usr/bin/wl -i wlan0 frameburst 1;"
              "/usr/bin/wl -i wlan0 bcn_timeout 20;"
              "/usr/bin/wl -i wlan0 ampdu_rts 0;"
              "/usr/bin/wl -i wlan0 txpwr1 -1"
            : "/usr/bin/wl -i wlan0 PM 0;"
              "/usr/bin/wl -i wlan0 mpc 0;"
              "/usr/bin/wl -i wlan0 frameburst 1;"
              "/usr/bin/wl -i wlan0 bcn_timeout 20;"
              "/usr/bin/wl -i wlan0 txpwr1 -1";
        const char *const argv[] = { "/bin/sh", "-c", cmd, NULL };
        (void)run_wait(argv, NET_WL_LOG, 1500);
    }
}

static void upgrade_nvram_to_high_power(char *args_buf, size_t cap)
{
    /* Keep the exact per-unit region calibration index (_XX.txt) returned by
     * Sony's get_bcmdhd_insmod_args(), only upgrading L_L/L_H to H_H if present. */
    const char *p = strstr(args_buf, "bcm4339_");
    char idx[4];
    char cand[128];
    if (!p || strlen(p) < 18u) return;
    /* Match bcm4339_X_X_NN.txt */
    if (p[8] != 'H' && p[8] != 'L') return;
    if (p[9] != '_' || (p[10] != 'H' && p[10] != 'L') || p[11] != '_') return;
    if (p[12] < '0' || p[12] > '9' || p[13] < '0' || p[13] > '9') return;
    idx[0] = p[12];
    idx[1] = p[13];
    idx[2] = '\0';
    snprintf(cand, sizeof(cand),
             "/usr/share/network/nvram/2_4GHz_high_5GHz_high/bcm4339_H_H_%s.txt", idx);
    if (access(cand, F_OK) == 0 && access("/usr/wlan/bcm/bcm4339.bin", F_OK) == 0) {
        snprintf(args_buf, cap,
                 "firmware_path=/usr/wlan/bcm/bcm4339.bin nvram_path=%s", cand);
    }
}

static int load_bcm4339_kmods(fn_get_bcmdhd_args_t fn_args)
{
    char orig_args[192];
    char mod_args[256];
    int l2, l3, l4, l5, l6;

    orig_args[0] = '\0';
    if (fn_args) {
        if (fn_args(0u, orig_args, 0u, 0, 0u) != 0 || !orig_args[0])
            (void)fn_args(1u, orig_args, 0u, 0, 0u);
    }
    if (orig_args[0]) {
        upgrade_nvram_to_high_power(orig_args, sizeof(orig_args));
    } else {
        snprintf(orig_args, sizeof(orig_args),
                 "firmware_path=/usr/wlan/bcm/bcm4339.bin "
                 "nvram_path=/usr/share/network/nvram/2_4GHz_high_5GHz_high/bcm4339_H_H_09.txt");
    }
    /* op_mode=2 (SoftAP) + dhd_slpauto=0 (disable SDIO auto-sleep stalls on 5GHz) */
    snprintf(mod_args, sizeof(mod_args), "%s op_mode=2 dhd_slpauto=0", orig_args);

    l2 = (access("/sys/module/compat", F_OK) == 0) ? 0 : insmod_file("/usr/kmod/compat.ko", "");
    l3 = (access("/sys/module/cfg80211", F_OK) == 0) ? 0 : insmod_file("/usr/kmod/cfg80211.ko", "ieee80211_regdom=CN");
    l4 = (access("/sys/module/mmc_core", F_OK) == 0) ? 0 : insmod_file("/usr/kmod/mmc_core.ko", "");
    l5 = (access("/sys/module/mmcioWrapper", F_OK) == 0) ? 0 : insmod_file("/usr/kmod/mmcioWrapper.ko", "");
    l6 = (l5 == 0) ? ((access("/sys/module/bcmdhd", F_OK) == 0) ? 0 : insmod_file("/usr/kmod/bcmdhd.ko", mod_args)) : -1;
    a7r3_log_hex("A7R4_WIFI_KMODS=", (unsigned long)((l2 == 0) | ((l3 == 0) << 1) |
                                                     ((l4 == 0) << 2) | ((l5 == 0) << 3) |
                                                     ((l6 == 0) << 4)));
    return (l2 == 0 && l3 == 0 && l4 == 0 && l5 == 0 && l6 == 0) ? 0 : -1;
}

static int hw_power_up_ap(void)
{
    fn_init_wlan_t fn_init;
    fn_start_wlan_t fn_start;
    fn_stop_wlan_t fn_stop;
    fn_port_start_bcm_t fn_port;
    fn_port_stop_bcm_t fn_pstop;
    fn_load_drv_bcm_t fn_ld;
    fn_unload_drv_bcm_t fn_unld;
    fn_get_bcmdhd_args_t fn_args;
    fn_wlan_max_perf_t fn_maxperf;
    int i;

    /* Hot-switch fast path: BCM4339 is already up in op_mode=2!
     * Never unload/reload bcmdhd kmods when switching 5GHz <-> 2.4GHz. */
    if (has_net_if("wlan0") && g_hw_opmode2) {
        run_wl_preinit();
        return 0;
    }

    if (has_net_if("wlan0")) {
        run_wl_preinit();
        return 0;
    }

    fn_init    = (fn_init_wlan_t)dlsym(NULL, "_Z14initializeWlanv");
    fn_start   = (fn_start_wlan_t)dlsym(NULL, "_Z9startWlanbhh");
    fn_stop    = (fn_stop_wlan_t)dlsym(NULL, "_Z8stopWlanb");
    fn_port    = (fn_port_start_bcm_t)dlsym(NULL, "_Z26setPortToStartWlan_bcm4339v");
    fn_pstop   = (fn_port_stop_bcm_t)dlsym(NULL, "_Z25setPortToStopWlan_bcm4339v");
    fn_ld      = (fn_load_drv_bcm_t)dlsym(NULL, "_Z27loadWlanHostDrivers_bcm4339bhh");
    fn_unld    = (fn_unload_drv_bcm_t)dlsym(NULL, "_Z29unloadWlanHostDrivers_bcm4339v");
    fn_args    = (fn_get_bcmdhd_args_t)dlsym(NULL, "_Z22get_bcmdhd_insmod_argshPcbch");
    fn_maxperf = (fn_wlan_max_perf_t)dlsym(NULL, "_Z33WlanResourceSetMaxPerformanceModev");

    g_hw_owned = 1;
    g_hw_used_stock_start = 0;

    /* Fast path: port power-on + custom op_mode=2 kmods */
    if (fn_port) {
        if (fn_port() == 0 && load_bcm4339_kmods(fn_args) == 0) {
            for (i = 0; i < 60; i++) {
                if (g_worker_cancel) return -2;
                if (has_net_if("wlan0")) {
                    g_hw_opmode2 = 1;
                    if (fn_maxperf) (void)fn_maxperf();
                    run_wl_preinit();
                    return 0;
                }
                usleep(40000u);
            }
        }
        if (fn_unld) (void)fn_unld();
        if (fn_pstop) (void)fn_pstop();
        usleep(200000u);
    }

    /* Fallback path: stock startWlan -> stopWlan -> port + op_mode=2 */
    if (fn_start) {
        if (fn_start(0u, 1u, 0u) != 0 && fn_init) {
            (void)fn_init();
            (void)fn_start(0u, 1u, 0u);
        }
        g_hw_used_stock_start = 1;
    } else if (fn_port && fn_ld) {
        (void)fn_port();
        (void)fn_ld(0u, 1u, 0u);
    }

    for (i = 0; i < 40; i++) {
        if (g_worker_cancel) return -2;
        if (has_net_if("wlan0")) break;
        usleep(100000u);
    }
    if (!has_net_if("wlan0"))
        return -1;

    if (fn_stop && g_hw_used_stock_start) {
        (void)fn_stop(0u);
        g_hw_used_stock_start = 0;
    }
    if (access("/sys/module/bcmdhd", F_OK) == 0 && fn_unld) (void)fn_unld();
    if (fn_pstop) (void)fn_pstop();
    usleep(350000u);
    if (fn_port) (void)fn_port();
    usleep(100000u);

    if (load_bcm4339_kmods(fn_args) == 0) {
        for (i = 0; i < 40; i++) {
            if (g_worker_cancel) return -2;
            if (has_net_if("wlan0")) {
                g_hw_opmode2 = 1;
                if (fn_maxperf) (void)fn_maxperf();
                run_wl_preinit();
                return 0;
            }
            usleep(100000u);
        }
    }
    return -1;
}

static void hw_power_down_ap(void)
{
    fn_stop_wlan_t fn_stop;
    fn_port_stop_bcm_t fn_pstop;
    if (!g_hw_owned && !g_ap_started)
        return;
    if (has_net_if("wlan0")) {
        set_if_down("wlan0");
        usleep(150000u);
    }
    fn_stop  = (fn_stop_wlan_t)dlsym(NULL, "_Z8stopWlanb");
    fn_pstop = (fn_port_stop_bcm_t)dlsym(NULL, "_Z25setPortToStopWlan_bcm4339v");
    /* Only call Sony's stopWlan() if we actually started via startWlan();
     * calling stopWlan() on a custom-insmod session can deadlock WlanResource! */
    if (g_hw_used_stock_start && fn_stop)
        (void)fn_stop(0u);
    /* Unload only the SDIO/BCM4339 stack; keep cfg80211/compat resident to avoid
     * Linux 3.0.27-rt106 cfg80211 unregister deadlocks and speed up next start. */
    rmmod_retry("bcmdhd",       "/sys/module/bcmdhd");
    rmmod_retry("mmcioWrapper", "/sys/module/mmcioWrapper");
    rmmod_retry("mmc_core",     "/sys/module/mmc_core");
    if (fn_pstop) (void)fn_pstop();
    g_hw_owned = 0;
    g_hw_opmode2 = 0;
    g_hw_used_stock_start = 0;
    g_ap_started = 0;
}

static int wpa_ctrl_cmd(const char *sock_path, const char *cmd, char *rep, size_t cap)
{
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct a7_sockaddr_un loc, dst;
    long rn = -1;
    int t;
    if (s < 0) return -1;
    memset(&loc, 0, sizeof(loc));
    loc.sun_family = AF_UNIX;
    snprintf(loc.sun_path, sizeof(loc.sun_path), NET_RUN_DIR "/cli_%d", getpid());
    (void)unlink(loc.sun_path);
    if (bind(s, (const struct a7_sockaddr *)&loc, (uint32_t)sizeof(loc)) != 0) {
        close(s);
        return -1;
    }
    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    snprintf(dst.sun_path, sizeof(dst.sun_path), "%s", sock_path);
    if (connect(s, (const struct a7_sockaddr *)&dst, (uint32_t)sizeof(dst)) != 0) {
        close(s);
        (void)unlink(loc.sun_path);
        return -1;
    }
    if (send(s, cmd, strlen(cmd), 0) > 0) {
        for (t = 0; t < 20; t++) {
            rn = recv(s, rep, cap - 1u, MSG_DONTWAIT);
            if (rn >= 0) break;
            usleep(10000u);
        }
    }
    close(s);
    (void)unlink(loc.sun_path);
    if (rn <= 0) { rep[0] = '\0'; return -1; }
    rep[rn] = '\0';
    return 0;
}

static unsigned ch_to_freq(unsigned ch)
{
    if (ch >= 1u && ch <= 13u) return 2407u + ch * 5u;
    if (ch >= 36u && ch <= 165u) return 5000u + ch * 5u;
    return 2437u;
}

static int start_wifi_ap(int prefer_5g, char *out_band, size_t band_cap)
{
    static const char *const k_wpa[]   = { "/usr/bin/wpa_supplicant", "/usr/sbin/wpa_supplicant", "/sbin/wpa_supplicant" };
    static const char *const k_dhcpd[] = { "/usr/sbin/dhcpd", "/usr/bin/dhcpd", "/sbin/dhcpd" };
    const char *wpa   = find_bin(k_wpa, 3u);
    const char *dhcpd = find_bin(k_dhcpd, 3u);
    unsigned chs[3];
    size_t n_chs, c;
    int ap_ok = 0;
    unsigned active_ch = 6u;

    if (!wpa || !dhcpd) {
        log_msg("ERR", "missing wpa_supplicant or dhcpd");
        return -1;
    }
    (void)mkdir(NET_RUN_DIR, 0755u);
    (void)mkdir(NET_WPA_RUN_DIR, 0755u);

    if (hw_power_up_ap() != 0) {
        log_msg("ERR", "hw_power_up_ap failed");
        return -2;
    }

    if (prefer_5g) {
        chs[0] = 149u; chs[1] = 36u; chs[2] = 6u;
        n_chs = 3u;
    } else {
        chs[0] = 6u;
        n_chs = 1u;
    }

    for (c = 0u; c < n_chs; c++) {
        unsigned ch = chs[c];
        unsigned freq = ch_to_freq(ch);
        char conf[512];
        int i, failed = 0, ok = 0;

        if (g_worker_cancel) return -3;

        /* Use clean native SoftAP (mode=2) with A7R4-verified wpa_supplicant fields:
         * global: disable_scan_offload, disassoc_low_ack, max_num_sta, beacon_int, dtim_period
         * network block: ap_max_inactivity (strictly inside network={}) */
        snprintf(conf, sizeof(conf),
                 "ctrl_interface=%s\n"
                 "ap_scan=2\n"
                 "p2p_disabled=1\n"
                 "disable_scan_offload=1\n"
                 "disassoc_low_ack=0\n"
                 "max_num_sta=4\n"
                 "beacon_int=100\n"
                 "dtim_period=1\n"
                 "country=%s\n"
                 "network={\n"
                 "    ssid=\"%s\"\n"
                 "    mode=2\n"
                 "    frequency=%u\n"
                 "    ap_max_inactivity=300\n"
                 "    key_mgmt=WPA-PSK\n"
                 "    proto=RSN\n"
                 "    pairwise=CCMP\n"
                 "    group=CCMP\n"
                 "    psk=\"%s\"\n"
                 "}\n",
                 NET_WPA_RUN_DIR, (ch == 36u) ? "US" : "CN", SHARE_SSID, freq, SHARE_PASS);
        if (write_text_file(NET_WPA_CONF, conf) != 0)
            continue;
        (void)unlink(NET_WPA_LOG);
        (void)unlink(NET_WPA_RUN_DIR "/wlan0");

        {
            const char *const argv[] = {
                wpa, "-Dnl80211", "-iwlan0", "-c", NET_WPA_CONF, "-f", NET_WPA_LOG, NULL
            };
            if (spawn_bg(argv, "/dev/null", &g_wpa_pid) != 0)
                continue;
        }

        for (i = 0; i < 55; i++) {
            if (g_worker_cancel) {
                kill_proc(&g_wpa_pid);
                return -3;
            }
            if (!pid_alive(g_wpa_pid)) { g_wpa_pid = -1; failed = 1; break; }
            if (file_has_substr(NET_WPA_LOG, "Failed to start AP") ||
                file_has_substr(NET_WPA_LOG, "Failed to set channel")) {
                failed = 1;
                break;
            }
            if (access(NET_WPA_RUN_DIR "/wlan0", F_OK) == 0) {
                char st[384];
                if (wpa_ctrl_cmd(NET_WPA_RUN_DIR "/wlan0", "STATUS", st, sizeof(st)) == 0 &&
                    strstr(st, "wpa_state=COMPLETED")) {
                    ok = 1;
                    break;
                }
            }
            usleep(40000u);
        }
        if (ok && !failed && g_wpa_pid > 1) {
            active_ch = ch;
            ap_ok = 1;
            break;
        }
        kill_proc(&g_wpa_pid);
    }

    if (!ap_ok) {
        log_msg("ERR", "wpa AP failed all channels");
        return -4;
    }

    if (set_if_ipv4_up("wlan0", SHARE_AP_IP, "255.255.255.0") != 0) {
        log_msg("ERR", "set_if_ipv4_up failed");
        return -5;
    }

    {
        /* Deliberately omit 'option routers' & 'option domain-name-servers' so Android/HyperOS/iOS
         * keep cellular 5G data alive AND never disconnect this local camera Wi-Fi for "no internet"! */
        static const char k_dhcp[] =
            "authoritative;\n"
            "subnet 192.168.43.0 netmask 255.255.255.0 {\n"
            "    range 192.168.43.20 192.168.43.100;\n"
            "    option subnet-mask 255.255.255.0;\n"
            "    default-lease-time 86400;\n"
            "    max-lease-time 86400;\n"
            "    ping-timeout 0;\n"
            "}\n";
        const char *const argv_d[] = {
            dhcpd, "-f", "-cf", NET_DHCPD_CONF,
            "-lf", NET_DHCPD_LEASES, "-pf", NET_DHCPD_PID, "wlan0", NULL
        };
        (void)write_text_file(NET_DHCPD_CONF, k_dhcp);
        (void)write_text_file(NET_DHCPD_LEASES, "");
        if (spawn_bg(argv_d, NET_DHCPD_LOG, &g_dhcpd_pid) != 0) {
            log_msg("ERR", "dhcpd spawn failed");
            return -6;
        }
        usleep(120000u);
        if (!pid_alive(g_dhcpd_pid)) {
            g_dhcpd_pid = -1;
            log_msg("ERR", "dhcpd exited early");
            return -7;
        }
    }

    run_wl_post_ap(active_ch >= 36u ? 1 : 0);
    g_ap_started = 1;
    snprintf(out_band, band_cap, "%s Ch%u", (active_ch >= 36u) ? "5GHz" : "2.4GHz", active_ch);
    log_msg("AP_READY", out_band);
    return 0;
}

static int detect_existing_ip(char *out_ip, size_t cap)
{
    static const char *const k_ifs[] = { "wlan0", "p2p-p2p0-0", "p2p-p2p0-1", "p2p0" };
    size_t i;
    for (i = 0u; i < 4u; i++) {
        char ip[24];
        if (get_if_ipv4(k_ifs[i], ip, sizeof(ip))) {
            if (strcmp(ip, "127.0.0.1") != 0 && strncmp(ip, "169.254.", 8u) != 0) {
                snprintf(out_ip, cap, "%s", ip);
                return 1;
            }
        }
    }
    return 0;
}

static void stop_wifi_ap_daemons(void)
{
    /* Stop user-space AP daemons only, keeping bcmdhd/SDIO hardware alive for
     * instant tear-free 5GHz <-> 2.4GHz hot band switching. */
    kill_proc(&g_dhcpd_pid);
    kill_proc(&g_wpa_pid);
    if (has_net_if("wlan0")) {
        set_if_down("wlan0");
        usleep(120000u);
    }
    (void)unlink(NET_WPA_RUN_DIR "/wlan0");
    (void)unlink(NET_WPA_CONF);
    (void)unlink(NET_DHCPD_CONF);
    (void)unlink(NET_DHCPD_LEASES);
    (void)unlink(NET_DHCPD_PID);
    g_ap_started = 0;
}

static void stop_wifi_ap(void)
{
    stop_wifi_ap_daemons();
    hw_power_down_ap();
}

/* =========================================================================
 * Dual-slot SD card scanning & file I/O via libInfraFsys.so
 * ========================================================================= */
static void resolve_fsys_syms(void)
{
    if (!g_fs_mounts) g_fs_mounts = (fn_fsys_mounts_t)dlsym(NULL, "Fsys_GetMountDrives");
    if (!g_fs_first)  g_fs_first  = (fn_fsys_find_first_t)dlsym(NULL, "Fsys_FindFirst");
    if (!g_fs_next)   g_fs_next   = (fn_fsys_find_next_t)dlsym(NULL, "Fsys_FindNext");
    if (!g_fs_open)   g_fs_open   = (fn_fsys_open_t)dlsym(NULL, "Fsys_Open");
    if (!g_fs_read)   g_fs_read   = (fn_fsys_read_t)dlsym(NULL, "Fsys_Read");
    if (!g_fs_seek)   g_fs_seek   = (fn_fsys_seek_t)dlsym(NULL, "Fsys_Seek");
    if (!g_fs_close)  g_fs_close  = (fn_fsys_close_t)dlsym(NULL, "Fsys_Close");
}

static uint8_t classify_media(const char *name)
{
    if (ends_with_ci(name, ".jpg") || ends_with_ci(name, ".jpeg")) return MEDIA_KIND_JPG;
    if (ends_with_ci(name, ".arw")) return MEDIA_KIND_ARW;
    if (ends_with_ci(name, ".mp4")) return MEDIA_KIND_MP4;
    return 0u;
}

static int decode_fat_dt(uint16_t d, uint16_t t, share_media_t *m)
{
    unsigned yr = ((d >> 9) & 0x7fu) + 1980u;
    unsigned mo = (d >> 5) & 0x0fu;
    unsigned dy = d & 0x1fu;
    if (mo < 1u || mo > 12u || dy < 1u || dy > 31u) return 0;
    m->year  = (uint16_t)yr;
    m->month = (uint8_t)mo;
    m->day   = (uint8_t)dy;
    m->hour  = (uint8_t)((t >> 11) & 0x1fu);
    m->min   = (uint8_t)((t >> 5) & 0x3fu);
    m->sec   = (uint8_t)((t & 0x1fu) * 2u);
    return 1;
}

static int fsys_first_any(const char *dir, uint8_t *fi)
{
    static const char *const globs[2] = { "*.*", "*" };
    int g;
    for (g = 0; g < 2; g++) {
        char pat[96];
        snprintf(pat, sizeof(pat), "%s/%s", dir, globs[g]);
        memset(fi, 0, 2088u);
        if (g_fs_first(pat, 0x80u, fi) == 0)
            return 0;
    }
    return -1;
}

static int media_cmp_desc(const void *a, const void *b)
{
    const share_media_t *x = (const share_media_t *)a;
    const share_media_t *y = (const share_media_t *)b;
    uint32_t dx = ((uint32_t)x->year << 9) | ((uint32_t)x->month << 5) | x->day;
    uint32_t dy = ((uint32_t)y->year << 9) | ((uint32_t)y->month << 5) | y->day;
    if (dx != dy) return (dx < dy) ? 1 : -1;
    {
        uint32_t tx = ((uint32_t)x->hour << 12) | ((uint32_t)x->min << 6) | x->sec;
        uint32_t ty = ((uint32_t)y->hour << 12) | ((uint32_t)y->min << 6) | y->sec;
        if (tx != ty) return (tx < ty) ? 1 : -1;
    }
    return strcmp(y->name, x->name);
}

static void scan_dir_media(const char *dir, uint8_t slot, uint8_t *fi,
                           share_media_t *arr, uint32_t *cnt)
{
    if (*cnt >= MEDIA_MAX_ITEMS) return;
    if (fsys_first_any(dir, fi) != 0) return;
    do {
        const char *fname = NULL;
        uint8_t attr = fi[38u];
        uint8_t kind;
        uint64_t sz = 0u;
        uint16_t cd = 0u, ct = 0u, md = 0u, mt = 0u;
        share_media_t *m;

        memcpy(&fname, fi, sizeof(fname));
        if (!fname || !fname[0] || strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0)
            continue;
        if ((attr & 0x18u) != 0u) continue;
        kind = classify_media(fname);
        if (!kind) continue;
        memcpy(&sz, fi + 8u, 8u);
        if (sz == 0u) continue;

        m = &arr[*cnt];
        memset(m, 0, sizeof(*m));
        m->kind = kind;
        m->slot = slot;
        m->size = sz;
        snprintf(m->name, sizeof(m->name), "%s", fname);
        snprintf(m->path, sizeof(m->path), "%s/%s", dir, fname);
        memcpy(&cd, fi + 16u, 2u);
        memcpy(&ct, fi + 18u, 2u);
        memcpy(&md, fi + 20u, 2u);
        memcpy(&mt, fi + 22u, 2u);
        if (!decode_fat_dt(md, mt, m))
            (void)decode_fat_dt(cd, ct, m);
        (*cnt)++;
    } while (*cnt < MEDIA_MAX_ITEMS && g_fs_next(fi) == 0);
}

static void do_media_rescan(void)
{
    uint8_t *fi_dir, *fi_file;
    share_media_t *tmp;
    uint32_t cnt = 0u, drives, d, i;

    fi_dir  = (uint8_t *)calloc(1u, 2088u);
    fi_file = (uint8_t *)calloc(1u, 2088u);
    tmp     = (share_media_t *)calloc(MEDIA_MAX_ITEMS, sizeof(share_media_t));
    if (!fi_dir || !fi_file || !tmp) {
        free(fi_dir); free(fi_file); free(tmp);
        return;
    }

    pthread_mutex_lock(&g_fs_mtx);
    resolve_fsys_syms();
    drives = g_fs_mounts ? g_fs_mounts() : 0u;
    if (g_fs_first && g_fs_next) {
        for (d = 0u; d < 26u && cnt < MEDIA_MAX_ITEMS; d++) {
            char drv;
            uint8_t slot;
            char clip_dir[40], dcim_dir[24];
            char sub[48][32];
            uint32_t sub_cnt = 0u, s;

            if ((drives & (1u << d)) == 0u) continue;
            drv = (char)('A' + d);
            /* On Sony A7R4 (ILCE-7RM4), Fsys drive B: is physical Slot 1 and A: is Slot 2 */
            slot = (drv == 'A') ? 2u : 1u;

            snprintf(clip_dir, sizeof(clip_dir), "%c:/PRIVATE/M4ROOT/CLIP", drv);
            scan_dir_media(clip_dir, slot, fi_file, tmp, &cnt);

            snprintf(dcim_dir, sizeof(dcim_dir), "%c:/DCIM", drv);
            if (fsys_first_any(dcim_dir, fi_dir) == 0) {
                do {
                    const char *dn = NULL;
                    uint8_t attr = fi_dir[38u];
                    memcpy(&dn, fi_dir, sizeof(dn));
                    if (!dn || !dn[0] || strcmp(dn, ".") == 0 || strcmp(dn, "..") == 0) continue;
                    if ((attr & 0x10u) == 0u) continue;
                    if (sub_cnt < 48u) {
                        snprintf(sub[sub_cnt], sizeof(sub[sub_cnt]), "%s", dn);
                        sub_cnt++;
                    }
                } while (g_fs_next(fi_dir) == 0);
            }
            for (s = 0u; s < sub_cnt && cnt < MEDIA_MAX_ITEMS; s++) {
                char fdir[64];
                snprintf(fdir, sizeof(fdir), "%s/%s", dcim_dir, sub[s]);
                scan_dir_media(fdir, slot, fi_file, tmp, &cnt);
            }
        }
    }
    pthread_mutex_unlock(&g_fs_mtx);

    if (cnt > 1u)
        qsort(tmp, cnt, sizeof(share_media_t), media_cmp_desc);
    for (i = 0u; i < cnt; i++)
        tmp[i].id = i + 1u;

    pthread_mutex_lock(&g_media_mtx);
    free(g_media);
    g_media = tmp;
    g_media_cnt = cnt;
    pthread_mutex_unlock(&g_media_mtx);

    free(fi_dir);
    free(fi_file);
    a7r3_log_hex("A7R4_WIFI_MEDIA_CNT=", (unsigned long)cnt);
}

static int fsys_read_chunk(const char *path, uint64_t off, void *buf, uint32_t len, uint32_t *out_got)
{
    int fh = -1, rc = 0;
    int64_t pos = 0;
    uint32_t total = 0u;
    uint8_t *dst = (uint8_t *)buf;
    *out_got = 0u;
    pthread_mutex_lock(&g_fs_mtx);
    resolve_fsys_syms();
    if (!g_fs_open || !g_fs_read || !g_fs_close) {
        pthread_mutex_unlock(&g_fs_mtx);
        return -1;
    }
    rc = g_fs_open(path, &fh, 0u);
    if (rc != 0 || fh < 0) {
        pthread_mutex_unlock(&g_fs_mtx);
        return -2;
    }
    if (off > 0u && g_fs_seek)
        (void)g_fs_seek(fh, (int64_t)off, SEEK_SET, &pos);
    while (total < len) {
        uint32_t want = len - total;
        if (want > 65536u) want = 65536u;
        rc = g_fs_read(fh, dst + total, want);
        if (rc <= 0) break;
        total += (uint32_t)rc;
    }
    (void)g_fs_close(fh);
    pthread_mutex_unlock(&g_fs_mtx);
    *out_got = total;
    return (total > 0u || rc == 0) ? 0 : -3;
}

/* =========================================================================
 * HTTP server helpers (streaming, HTTP Range, EXIF/ARW thumbnail extraction)
 * ========================================================================= */
static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0u;
    int stalls = 0;
    while (off < len) {
        size_t chunk = len - off;
        long w;
        if (chunk > 16384u) chunk = 16384u;
        w = send(fd, p + off, chunk, MSG_NOSIGNAL);
        if (w > 0) {
            off += (size_t)w;
            stalls = 0;
            continue;
        }
        if (w < 0) {
            int err = *__errno_location();
            if (err == EINTR)
                continue;
            if ((err == EAGAIN || err == EWOULDBLOCK) && stalls < 16 && g_http_running) {
                struct a7_pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                (void)poll(&pfd, 1u, 400);
                stalls++;
                continue;
            }
        }
        return -1;
    }
    return 0;
}

static int parse_query_str(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    const char *p = q;
    if (!q || !cap) return 0;
    while (*p) {
        if (strncmp(p, key, kl) == 0 && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t i = 0u;
            while (v[i] && v[i] != '&' && v[i] != ' ' && i + 1u < cap) {
                out[i] = v[i];
                i++;
            }
            out[i] = '\0';
            return 1;
        }
        p = strchr(p, '&');
        if (!p) break;
        p++;
    }
    return 0;
}

static uint32_t parse_u32(const char *s)
{
    uint32_t v = 0u;
    while (s && *s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

static int find_embedded_jpeg(const uint8_t *buf, uint32_t len, uint32_t start_off,
                              uint32_t *out_pos, uint32_t *out_len)
{
    uint32_t i, s = 0u;
    int found_s = 0;
    for (i = start_off; i + 3u < len; i++) {
        if (buf[i] == 0xFFu && buf[i + 1u] == 0xD8u && buf[i + 2u] == 0xFFu &&
            (buf[i + 3u] == 0xDBu || buf[i + 3u] == 0xE0u ||
             buf[i + 3u] == 0xE1u || buf[i + 3u] == 0xC0u || buf[i + 3u] == 0xC4u)) {
            s = i;
            found_s = 1;
            break;
        }
    }
    if (!found_s) return 0;
    for (i = s + 4u; i + 1u < len; i++) {
        if (buf[i] == 0xFFu && buf[i + 1u] == 0xD9u) {
            uint32_t jl = i + 2u - s;
            if (jl >= 512u) {
                *out_pos = s;
                *out_len = jl;
                return 1;
            }
        }
    }
    return 0;
}

static void handle_api_list(int cfd, int rescan)
{
    char *json;
    size_t cap, off = 0u;
    uint32_t i;

    if (rescan) do_media_rescan();

    pthread_mutex_lock(&g_media_mtx);
    cap = 512u + (size_t)g_media_cnt * 128u;
    json = (char *)malloc(cap);
    if (!json) {
        pthread_mutex_unlock(&g_media_mtx);
        return;
    }
    off += (size_t)snprintf(json + off, cap - off,
                            "{\"band\":\"%s\",\"items\":[",
                            g_band_str[0] ? g_band_str : "Wi-Fi");
    for (i = 0u; i < g_media_cnt; i++) {
        const share_media_t *m = &g_media[i];
        const char *ks = (m->kind == MEDIA_KIND_ARW) ? "arw" :
                         (m->kind == MEDIA_KIND_MP4) ? "mp4" : "jpg";
        if (off + 160u >= cap) break;
        off += (size_t)snprintf(
            json + off, cap - off,
            "%s{\"id\":%u,\"name\":\"%s\",\"kind\":\"%s\",\"slot\":%u,"
            "\"size\":%llu,\"date\":\"%04u-%02u-%02u\",\"dt\":\"%04u-%02u-%02u %02u:%02u\"}",
            (i > 0u) ? "," : "",
            (unsigned)m->id, m->name, ks, (unsigned)m->slot,
            (unsigned long long)m->size,
            (unsigned)m->year, (unsigned)m->month, (unsigned)m->day,
            (unsigned)m->year, (unsigned)m->month, (unsigned)m->day,
            (unsigned)m->hour, (unsigned)m->min);
    }
    pthread_mutex_unlock(&g_media_mtx);
    off += (size_t)snprintf(json + off, cap - off, "]}");

    {
        char hdr[256];
        int hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\n"
                          "Content-Type: application/json; charset=utf-8\r\n"
                          "Content-Length: %u\r\n"
                          "Cache-Control: no-store\r\n"
                          "Connection: close\r\n\r\n",
                          (unsigned)off);
        if (send_all(cfd, hdr, (size_t)hl) == 0)
            (void)send_all(cfd, json, off);
    }
    free(json);
}

static int lookup_media_by_id(uint32_t id, share_media_t *out)
{
    int ok = 0;
    pthread_mutex_lock(&g_media_mtx);
    if (id >= 1u && id <= g_media_cnt && g_media) {
        *out = g_media[id - 1u];
        ok = 1;
    }
    pthread_mutex_unlock(&g_media_mtx);
    return ok;
}

static int fsys_thumb_stat_matches(const char *tpath, const share_media_t *m, uint64_t *out_sz)
{
    uint8_t *fi;
    int ok = 0;
    *out_sz = 0u;
    fi = (uint8_t *)calloc(1u, 2088u);
    if (!fi) return 0;
    pthread_mutex_lock(&g_fs_mtx);
    resolve_fsys_syms();
    if (g_fs_first && g_fs_first(tpath, 0x80u, fi) == 0) {
        uint64_t sz = 0u;
        memcpy(&sz, fi + 8u, 8u);
        *out_sz = sz;
        if (sz > 512u && sz <= 4u * 1024u * 1024u) {
            if (m->year < 1980u) {
                ok = 1;
            } else {
                share_media_t tm;
                uint16_t cd = 0u, ct = 0u, md = 0u, mt = 0u;
                memset(&tm, 0, sizeof(tm));
                memcpy(&cd, fi + 16u, 2u);
                memcpy(&ct, fi + 18u, 2u);
                memcpy(&md, fi + 20u, 2u);
                memcpy(&mt, fi + 22u, 2u);
                if (decode_fat_dt(md, mt, &tm) || decode_fat_dt(cd, ct, &tm)) {
                    long d1 = (long)m->year * 372L + (long)m->month * 31L + (long)m->day;
                    long d2 = (long)tm.year * 372L + (long)tm.month * 31L + (long)tm.day;
                    long dd = d1 - d2;
                    if (dd < 0L) dd = -dd;
                    if (dd <= 1L) {
                        long m1 = (d1 - d2) * 1440L + (long)m->hour * 60L + (long)m->min;
                        long m2 = (long)tm.hour * 60L + (long)tm.min;
                        long dm = m1 - m2;
                        if (dm < 0L) dm = -dm;
                        if (dm <= 90L) ok = 1;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_fs_mtx);
    free(fi);
    return ok;
}

static void handle_api_thumb(int cfd, uint32_t id, int has_ver)
{
    const char *cc = has_ver ? "private, max-age=300" : "no-store";
    share_media_t m;
    if (!lookup_media_by_id(id, &m)) {
        static const char k404[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)send_all(cfd, k404, sizeof(k404) - 1u);
        return;
    }

    if (m.kind == MEDIA_KIND_MP4) {
        /* Try Sony THMBNL sidecar: X:/PRIVATE/M4ROOT/THMBNL/<stem>T01.JPG
         * Stream the FULL file (T01.JPG on A7R4 is up to 200-500KB) so it is never truncated! */
        char tpath[96], stem[32];
        const char *dot = strchr(m.name, '.');
        size_t sl = dot ? (size_t)(dot - m.name) : strlen(m.name);
        uint64_t tsz = 0u;
        if (sl >= sizeof(stem)) sl = sizeof(stem) - 1u;
        memcpy(stem, m.name, sl);
        stem[sl] = '\0';
        snprintf(tpath, sizeof(tpath), "%c:/PRIVATE/M4ROOT/THMBNL/%sT01.JPG",
                 m.path[0], stem);
        if (fsys_thumb_stat_matches(tpath, &m, &tsz)) {
            uint8_t *chunk = (uint8_t *)malloc(32768u);
            if (chunk) {
                int fh = -1, nr = 0;
                pthread_mutex_lock(&g_fs_mtx);
                resolve_fsys_syms();
                if (g_fs_open && g_fs_read && g_fs_close &&
                    g_fs_open(tpath, &fh, 0u) == 0 && fh >= 0) {
                    nr = g_fs_read(fh, chunk, 32768u);
                    if (nr < 2 || chunk[0] != 0xFFu || chunk[1] != 0xD8u) {
                        (void)g_fs_close(fh);
                        fh = -1;
                    }
                }
                pthread_mutex_unlock(&g_fs_mtx);

                if (fh >= 0) {
                    char hdr[220];
                    int hl = snprintf(hdr, sizeof(hdr),
                                      "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\n"
                                      "Content-Length: %llu\r\nCache-Control: %s\r\n"
                                      "Connection: close\r\n\r\n",
                                      (unsigned long long)tsz, cc);
                    uint64_t sent = 0u;
                    int ok = (send_all(cfd, hdr, (size_t)hl) == 0);
                    if (ok && nr > 0) {
                        uint32_t to_send = ((uint64_t)nr > tsz) ? (uint32_t)tsz : (uint32_t)nr;
                        if (send_all(cfd, chunk, to_send) == 0)
                            sent += to_send;
                        else
                            ok = 0;
                    }
                    while (ok && sent < tsz && g_http_running) {
                        uint64_t rem = tsz - sent;
                        uint32_t want = (rem > 32768u) ? 32768u : (uint32_t)rem;
                        int r;
                        pthread_mutex_lock(&g_fs_mtx);
                        r = g_fs_read(fh, chunk, want);
                        pthread_mutex_unlock(&g_fs_mtx);
                        if (r <= 0) break;
                        if (send_all(cfd, chunk, (size_t)r) != 0) break;
                        sent += (uint64_t)r;
                    }
                    pthread_mutex_lock(&g_fs_mtx);
                    (void)g_fs_close(fh);
                    pthread_mutex_unlock(&g_fs_mtx);
                    free(chunk);
                    return;
                }
                free(chunk);
            }
        }
        /* No matching sidecar thumb -> return 404 so web UI extracts real frame from MP4 */
        {
            static const char k404[] =
                "HTTP/1.1 404 Not Found\r\nCache-Control: no-store\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            (void)send_all(cfd, k404, sizeof(k404) - 1u);
            return;
        }
    }

    /* JPG or ARW: read header buffer and extract embedded EXIF/preview JPEG */
    {
        uint32_t rlen = (m.kind == MEDIA_KIND_ARW) ? 262144u : 65536u;
        uint8_t *buf = (uint8_t *)malloc(rlen);
        uint32_t got = 0u, jpos = 0u, jlen = 0u;
        if (buf) {
            if (fsys_read_chunk(m.path, 0u, buf, rlen, &got) == 0 && got > 64u) {
                uint32_t scan_from = (m.kind == MEDIA_KIND_JPG) ? 16u : 0u;
                if (find_embedded_jpeg(buf, got, scan_from, &jpos, &jlen)) {
                    char hdr[220];
                    int hl = snprintf(hdr, sizeof(hdr),
                                      "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\n"
                                      "Content-Length: %u\r\nCache-Control: %s\r\n"
                                      "Connection: close\r\n\r\n", (unsigned)jlen, cc);
                    if (send_all(cfd, hdr, (size_t)hl) == 0)
                        (void)send_all(cfd, buf + jpos, jlen);
                    free(buf);
                    return;
                }
            }
            free(buf);
        }
    }

    /* Fallback SVG badge for ARW without early preview */
    if (m.kind == MEDIA_KIND_ARW) {
        static const char k_raw[] =
            "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 160 160'>"
            "<rect width='160' height='160' fill='#1c2331'/>"
            "<text x='80' y='88' text-anchor='middle' fill='#fbbf24' "
            "font-family='sans-serif' font-size='28' font-weight='700'>RAW</text></svg>";
        char hdr[220];
        int hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\nContent-Type: image/svg+xml\r\n"
                          "Content-Length: %u\r\nCache-Control: %s\r\n"
                          "Connection: close\r\n\r\n",
                          (unsigned)(sizeof(k_raw) - 1u), cc);
        if (send_all(cfd, hdr, (size_t)hl) == 0)
            (void)send_all(cfd, k_raw, sizeof(k_raw) - 1u);
        return;
    }

    /* Fallback for JPG without EXIF thumb: redirect to full file */
    {
        char hdr[200];
        int hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 302 Found\r\nLocation: /api/file?id=%u\r\n"
                          "Cache-Control: no-store\r\n"
                          "Content-Length: 0\r\nConnection: close\r\n\r\n", (unsigned)id);
        (void)send_all(cfd, hdr, (size_t)hl);
    }
}

static void handle_api_file(int cfd, uint32_t id, int is_dl, const char *req_hdrs, unsigned my_gen)
{
    share_media_t m;
    uint64_t r_start = 0u, r_end, remain;
    int has_range = 0;
    const char *rp;
    const char *ctype;
    int fh = -1, waited = 0;
    uint8_t *chunk;

    if (!lookup_media_by_id(id, &m) || m.size == 0u) {
        static const char k404[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)send_all(cfd, k404, sizeof(k404) - 1u);
        return;
    }

    for (;;) {
        int acquired = 0;
        if (!g_http_running || g_http_gen != my_gen) return;
        pthread_mutex_lock(&g_http_mtx);
        if (g_http_file_streams < 3) {
            g_http_file_streams++;
            acquired = 1;
        }
        pthread_mutex_unlock(&g_http_mtx);
        if (acquired) break;
        if (++waited > 200) return;
        usleep(50000u);
    }

    r_end = m.size - 1u;
    rp = strstr(req_hdrs, "Range: bytes=");
    if (!rp) rp = strstr(req_hdrs, "range: bytes=");
    if (rp) {
        const char *p = rp + 13;
        uint64_t s = 0u, e = 0u;
        int has_e = 0;
        while (*p >= '0' && *p <= '9') { s = s * 10u + (uint64_t)(*p - '0'); p++; }
        if (*p == '-') {
            p++;
            while (*p >= '0' && *p <= '9') { e = e * 10u + (uint64_t)(*p - '0'); p++; has_e = 1; }
            if (s < m.size) {
                r_start = s;
                if (has_e && e >= s && e < m.size) r_end = e;
                has_range = 1;
            }
        }
    }

    remain = r_end - r_start + 1u;
    ctype = (m.kind == MEDIA_KIND_JPG) ? "image/jpeg" :
            (m.kind == MEDIA_KIND_MP4) ? "video/mp4" : "application/octet-stream";

    chunk = (uint8_t *)malloc(32768u);
    if (!chunk) {
        pthread_mutex_lock(&g_http_mtx);
        if (g_http_file_streams > 0) g_http_file_streams--;
        pthread_mutex_unlock(&g_http_mtx);
        return;
    }

    pthread_mutex_lock(&g_fs_mtx);
    resolve_fsys_syms();
    if (!g_fs_open || !g_fs_read || !g_fs_close || g_fs_open(m.path, &fh, 0u) != 0 || fh < 0) {
        pthread_mutex_unlock(&g_fs_mtx);
        free(chunk);
        pthread_mutex_lock(&g_http_mtx);
        if (g_http_file_streams > 0) g_http_file_streams--;
        pthread_mutex_unlock(&g_http_mtx);
        return;
    }
    if (r_start > 0u && g_fs_seek) {
        int64_t pos = 0;
        (void)g_fs_seek(fh, (int64_t)r_start, SEEK_SET, &pos);
    }
    pthread_mutex_unlock(&g_fs_mtx);

    {
        char hdr[512];
        int hl;
        if (has_range) {
            hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 206 Partial Content\r\n"
                          "Content-Type: %s\r\n"
                          "Accept-Ranges: bytes\r\n"
                          "Content-Range: bytes %llu-%llu/%llu\r\n"
                          "Content-Length: %llu\r\n"
                          "Connection: close\r\n\r\n",
                          ctype, (unsigned long long)r_start,
                          (unsigned long long)r_end, (unsigned long long)m.size,
                          (unsigned long long)remain);
        } else {
            hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\n"
                          "Content-Type: %s\r\n"
                          "Accept-Ranges: bytes\r\n"
                          "%s%s%s"
                          "Content-Length: %llu\r\n"
                          "Connection: close\r\n\r\n",
                          ctype,
                          is_dl ? "Content-Disposition: attachment; filename=\"" : "",
                          is_dl ? m.name : "",
                          is_dl ? "\"\r\n" : "",
                          (unsigned long long)remain);
        }
        if (send_all(cfd, hdr, (size_t)hl) != 0)
            remain = 0u;
    }

    while (remain > 0u && g_http_running && g_http_gen == my_gen) {
        uint32_t want = (remain > 32768u) ? 32768u : (uint32_t)remain;
        int nr;
        pthread_mutex_lock(&g_fs_mtx);
        nr = g_fs_read(fh, chunk, want);
        pthread_mutex_unlock(&g_fs_mtx);
        if (nr <= 0) break;
        if (send_all(cfd, chunk, (size_t)nr) != 0) break;
        remain -= (uint64_t)nr;
    }

    pthread_mutex_lock(&g_fs_mtx);
    (void)g_fs_close(fh);
    pthread_mutex_unlock(&g_fs_mtx);
    free(chunk);

    pthread_mutex_lock(&g_http_mtx);
    if (g_http_file_streams > 0) g_http_file_streams--;
    pthread_mutex_unlock(&g_http_mtx);
}

static void http_client_release(void)
{
    pthread_mutex_lock(&g_http_mtx);
    if (g_http_clients > 0) g_http_clients--;
    pthread_mutex_unlock(&g_http_mtx);
}

static void *http_client_thread(void *arg)
{
    int cfd = (int)(intptr_t)arg;
    unsigned my_gen = g_http_gen;
    char req[2048];
    struct a7_timeval tv;
    int one = 1, sndbuf = 65536;
    long n;
    char path[256], query[256];
    const char *sp1, *sp2, *qm;

    (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, (uint32_t)sizeof(one));
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, (uint32_t)sizeof(sndbuf));
    tv.tv_sec = 4;
    tv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, (uint32_t)sizeof(tv));
    tv.tv_sec = 10;
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, (uint32_t)sizeof(tv));

    do {
        n = recv(cfd, req, sizeof(req) - 1u, 0);
    } while (n < 0 && *__errno_location() == EINTR && g_http_running && g_http_gen == my_gen);
    if (n <= 4) { close(cfd); http_client_release(); return NULL; }
    req[n] = '\0';

    sp1 = strchr(req, ' ');
    if (!sp1) { close(cfd); http_client_release(); return NULL; }
    sp1++;
    sp2 = strchr(sp1, ' ');
    if (!sp2) { close(cfd); http_client_release(); return NULL; }

    {
        size_t ulen = (size_t)(sp2 - sp1);
        if (ulen >= sizeof(path)) ulen = sizeof(path) - 1u;
        memcpy(path, sp1, ulen);
        path[ulen] = '\0';
    }
    query[0] = '\0';
    qm = strchr(path, '?');
    if (qm) {
        snprintf(query, sizeof(query), "%s", qm + 1);
        path[qm - path] = '\0';
    }

    /* Serve index HTML without PIN gate (HTML itself handles PIN prompt) */
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        char hdr[200];
        size_t blen = sizeof(k_a7r4_share_html) - 1u;
        int hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/html; charset=utf-8\r\n"
                          "Content-Length: %u\r\n"
                          "Cache-Control: no-store\r\n"
                          "Connection: close\r\n\r\n", (unsigned)blen);
        if (send_all(cfd, hdr, (size_t)hl) == 0)
            (void)send_all(cfd, k_a7r4_share_html, blen);
        close(cfd);
        http_client_release();
        return NULL;
    }

    /* Optional PIN check for /api endpoints */
    if (g_pin_enabled && g_pin_str[0]) {
        char got_pin[16];
        got_pin[0] = '\0';
        (void)parse_query_str(query, "pin", got_pin, sizeof(got_pin));
        if (strcmp(got_pin, g_pin_str) != 0) {
            static const char k401[] =
                "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\n"
                "Content-Length: 17\r\nConnection: close\r\n\r\n{\"error\":\"PIN\"}  ";
            (void)send_all(cfd, k401, sizeof(k401) - 1u);
            close(cfd);
            http_client_release();
            return NULL;
        }
    }

    if (strcmp(path, "/api/list") == 0) {
        char rs[8];
        int rescan = (parse_query_str(query, "rescan", rs, sizeof(rs)) && rs[0] == '1');
        handle_api_list(cfd, rescan);
    } else if (strcmp(path, "/api/thumb") == 0) {
        char ids[16], vs[64];
        uint32_t id = parse_query_str(query, "id", ids, sizeof(ids)) ? parse_u32(ids) : 0u;
        int has_ver = parse_query_str(query, "v", vs, sizeof(vs));
        handle_api_thumb(cfd, id, has_ver);
    } else if (strcmp(path, "/api/file") == 0) {
        char ids[16], dls[8];
        uint32_t id = parse_query_str(query, "id", ids, sizeof(ids)) ? parse_u32(ids) : 0u;
        int is_dl = (parse_query_str(query, "dl", dls, sizeof(dls)) && dls[0] == '1');
        handle_api_file(cfd, id, is_dl, req, my_gen);
    } else {
        static const char k404[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)send_all(cfd, k404, sizeof(k404) - 1u);
    }

    close(cfd);
    http_client_release();
    return NULL;
}

static void *http_accept_thread(void *arg)
{
    unsigned my_gen = (unsigned)(uintptr_t)arg;
    while (g_http_running && g_http_gen == my_gen && g_listen_fd >= 0) {
        struct a7_pollfd pfd;
        int busy;
        /* Allow up to 24 concurrent HTTP sockets so Safari preconnects never starve '/' */
        pthread_mutex_lock(&g_http_mtx);
        busy = (g_http_clients >= 24);
        pthread_mutex_unlock(&g_http_mtx);
        if (busy) {
            usleep(15000u);
            continue;
        }
        pfd.fd = g_listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1u, 150) > 0 && (pfd.revents & POLLIN)) {
            int cfd = accept(g_listen_fd, NULL, NULL);
            if (cfd >= 0) {
                pthread_mutex_lock(&g_http_mtx);
                g_http_clients++;
                pthread_mutex_unlock(&g_http_mtx);
                if (spawn_small_thread(http_client_thread, (void *)(intptr_t)cfd) != 0) {
                    close(cfd);
                    http_client_release();
                }
            }
        }
    }
    return NULL;
}

static int start_http_server(void)
{
    int s, one = 1;
    struct a7_sockaddr_in sa;
    unsigned gen;

    if (g_http_running && g_listen_fd >= 0)
        return 0;

    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, (uint32_t)sizeof(one));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(SHARE_HTTP_PORT);
    sa.sin_addr.s_addr = 0u; /* INADDR_ANY */
    if (bind(s, (const struct a7_sockaddr *)&sa, (uint32_t)sizeof(sa)) != 0 ||
        listen(s, 32) != 0) {
        close(s);
        return -2;
    }

    gen = ++g_http_gen;
    g_listen_fd = s;
    g_http_running = 1;
    if (spawn_small_thread(http_accept_thread, (void *)(uintptr_t)gen) != 0) {
        g_http_running = 0;
        close(s);
        g_listen_fd = -1;
        return -3;
    }
    log_msg("HTTP", "listening :8080");
    return 0;
}

static void stop_http_server(void)
{
    int fd = g_listen_fd;
    g_http_running = 0;
    g_http_gen++;
    g_listen_fd = -1;
    if (fd >= 0) {
        (void)shutdown(fd, SHUT_RDWR);
        close(fd);
    }
}

/* =========================================================================
 * QR Card & FB Overlay synchronization (offscreen RAM render + 32-bit blit)
 * ========================================================================= */
static void show_card_now(void)
{
    pthread_mutex_lock(&g_ov_mtx);
    pthread_mutex_lock(&g_card_mtx);
    a7r4_qr_render_card_ram(g_card_ram, A7R4_QR_CARD_W, A7R4_QR_CARD_H, &g_card);
    pthread_mutex_unlock(&g_card_mtx);

    g_qr_shown_ms = a7r3_now_ms();
    g_qr_act_seq = a7r3_input_nav_key_press_seq();
    (void)a7r4_fb_init();
    (void)a7r4_fb_install_ioctl_hook();
    a7r4_fb_rect_overlay_show(A7R4_QR_CARD_X, A7R4_QR_CARD_Y,
                              A7R4_QR_CARD_W, A7R4_QR_CARD_H, g_card_ram);
    pthread_mutex_unlock(&g_ov_mtx);
}

static void hide_card_now(void)
{
    pthread_mutex_lock(&g_ov_mtx);
    g_qr_visible = 0;
    a7r4_fb_rect_overlay_hide();
    pthread_mutex_unlock(&g_ov_mtx);
}

static void refresh_card_and_texts(int ready, int is_ap, const char *err_msg)
{
    char wifi_qr_str[96], url_qr_str[96];
    a7r4_qr_card_t next;

    memset(&next, 0, sizeof(next));
    next.active = (g_want_mode != A7R4_WIFI_MODE_OFF);
    next.band_mode = (g_want_mode == A7R4_WIFI_MODE_EXISTING) ? 3 :
                     (strstr(g_band_str, "5GHz") ? 1 : (ready ? 2 : 0));
    next.photo_count = (int)g_media_cnt;
    next.pin_enabled = g_pin_enabled ? 1 : 0;
    snprintf(next.ssid, sizeof(next.ssid), "%s", SHARE_SSID);
    snprintf(next.pass, sizeof(next.pass), "%s", SHARE_PASS);
    snprintf(next.ip, sizeof(next.ip), "%s", g_ip_str[0] ? g_ip_str : SHARE_AP_IP);
    snprintf(next.pin, sizeof(next.pin), "%s", g_pin_str);

    if (err_msg && err_msg[0]) {
        snprintf(next.status, sizeof(next.status), "ERR: %s", err_msg);
        snprintf(g_status_menu, sizeof(g_status_menu), "失败: %s", err_msg);
    } else if (!ready) {
        snprintf(next.status, sizeof(next.status), "Starting Wi-Fi & scanning...");
        snprintf(g_status_menu, sizeof(g_status_menu), "正在启动 Wi-Fi...");
    } else {
        snprintf(next.status, sizeof(next.status), "READY %s | %u files",
                 g_band_str, (unsigned)g_media_cnt);
        snprintf(g_status_menu, sizeof(g_status_menu), "%s %s:8080",
                 g_band_str, next.ip);

        if (is_ap) {
            snprintf(wifi_qr_str, sizeof(wifi_qr_str),
                     "WIFI:T:WPA;S:%s;P:%s;;", SHARE_SSID, SHARE_PASS);
            if (a7r4_qr_encode(&next.qr_wifi, (const uint8_t *)wifi_qr_str,
                               strlen(wifi_qr_str)) == 0) {
                next.has_qr_wifi = 1;
            }
        }
        if (g_pin_enabled && g_pin_str[0]) {
            snprintf(url_qr_str, sizeof(url_qr_str),
                     "http://%s:%d/?pin=%s", next.ip, SHARE_HTTP_PORT, g_pin_str);
        } else {
            snprintf(url_qr_str, sizeof(url_qr_str),
                     "http://%s:%d/", next.ip, SHARE_HTTP_PORT);
        }
        if (a7r4_qr_encode(&next.qr_url, (const uint8_t *)url_qr_str,
                           strlen(url_qr_str)) == 0) {
            next.has_qr_url = 1;
        }
    }

    if (g_pin_enabled && g_pin_str[0]) {
        snprintf(g_cred_menu, sizeof(g_cred_menu), "%s / %s PIN:%s",
                 SHARE_SSID, SHARE_PASS, g_pin_str);
    } else {
        snprintf(g_cred_menu, sizeof(g_cred_menu), "%s / 密码:%s",
                 SHARE_SSID, SHARE_PASS);
    }

    pthread_mutex_lock(&g_card_mtx);
    g_card = next;
    pthread_mutex_unlock(&g_card_mtx);

    if (g_qr_visible && next.active) {
        show_card_now();
    } else {
        hide_card_now();
    }
}

/* =========================================================================
 * Single coalescing async state transition worker
 * ========================================================================= */
static void apply_target_mode(int target)
{
    int is_ap_target = (target == A7R4_WIFI_MODE_AP_5G || target == A7R4_WIFI_MODE_AP_24G);
    int hot_band_switch = (is_ap_target && g_hw_opmode2 && has_net_if("wlan0"));

    if (target == A7R4_WIFI_MODE_OFF) {
        hide_card_now();
        stop_http_server();
        stop_wifi_ap();
        upm_release();
        g_active_mode = A7R4_WIFI_MODE_OFF;
        g_ip_str[0] = '\0';
        g_band_str[0] = '\0';
        snprintf(g_status_menu, sizeof(g_status_menu), "未开启 (待机)");
        g_card.active = 0;
        return;
    }

    /* Generate fresh 6-digit PIN if not yet set (avoid __aeabi_uidiv) */
    if (!g_pin_str[0]) {
        unsigned seed = a7r3_now_ms() ^ ((unsigned)getpid() * 2654435761u);
        unsigned pin_n = 100000u + (seed & 0x7ffffu); /* 100000..624287, always 6 digits */
        snprintf(g_pin_str, sizeof(g_pin_str), "%06u", pin_n);
    }

    upm_acquire();
    refresh_card_and_texts(0, is_ap_target, NULL);

    /* Stop HTTP server before reconfiguring network */
    stop_http_server();

    if (hot_band_switch) {
        /* Seamless 5GHz <-> 2.4GHz hot switch: NEVER rmmod bcmdhd or cut chip power! */
        log_msg("HOT_SWITCH", (target == A7R4_WIFI_MODE_AP_5G) ? "-> 5GHz" : "-> 2.4GHz");
        stop_wifi_ap_daemons();
    } else if (g_ap_started || g_hw_owned) {
        if (target == A7R4_WIFI_MODE_EXISTING) {
            /* Switching from AP to Existing-WiFi: stop AP daemons only */
            stop_wifi_ap_daemons();
        } else {
            stop_wifi_ap();
        }
    }

    if (g_worker_cancel)
        return;

    if (target == A7R4_WIFI_MODE_EXISTING) {
        if (!detect_existing_ip(g_ip_str, sizeof(g_ip_str))) {
            refresh_card_and_texts(0, 0, "No active Wi-Fi IP");
            g_active_mode = A7R4_WIFI_MODE_OFF;
            return;
        }
        snprintf(g_band_str, sizeof(g_band_str), "LAN");
    } else {
        int pref5g = (target == A7R4_WIFI_MODE_AP_5G) ? 1 : 0;
        int rc = start_wifi_ap(pref5g, g_band_str, sizeof(g_band_str));
        if (g_worker_cancel)
            return;
        if (rc != 0) {
            char em[32];
            snprintf(em, sizeof(em), "WiFi AP rc=%d", rc);
            stop_wifi_ap();
            upm_release();
            refresh_card_and_texts(0, 0, em);
            g_active_mode = A7R4_WIFI_MODE_OFF;
            return;
        }
        snprintf(g_ip_str, sizeof(g_ip_str), "%s", SHARE_AP_IP);
    }

    if (g_worker_cancel)
        return;

    /* Skip full SD rescan on hot band switch if we already have media indexed */
    if (!hot_band_switch || g_media_cnt == 0u)
        do_media_rescan();

    if (g_worker_cancel)
        return;

    if (start_http_server() != 0) {
        if (is_ap_target)
            stop_wifi_ap_daemons();
        upm_release();
        refresh_card_and_texts(0, 0, "HTTP bind :8080 fail");
        g_active_mode = A7R4_WIFI_MODE_OFF;
        return;
    }

    g_active_mode = target;
    refresh_card_and_texts(1, is_ap_target, NULL);
}

static void *wifi_worker_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_ctl_mtx);
    for (;;) {
        int target;
        unsigned gen;

        pthread_mutex_lock(&g_req_mtx);
        gen = g_req_gen;
        target = g_want_mode;
        g_worker_cancel = 0;
        g_worker_busy = 1;
        pthread_mutex_unlock(&g_req_mtx);

        if (target != g_active_mode || target == A7R4_WIFI_MODE_OFF) {
            apply_target_mode(target);
        } else if (g_qr_visible && target != A7R4_WIFI_MODE_OFF) {
            show_card_now();
        }

        pthread_mutex_lock(&g_req_mtx);
        if (g_req_gen == gen) {
            g_worker_busy = 0;
            g_worker_running = 0;
            pthread_mutex_unlock(&g_req_mtx);
            break;
        }
        /* Coalesce: immediately loop to process latest g_want_mode */
        pthread_mutex_unlock(&g_req_mtx);
    }
    pthread_mutex_unlock(&g_ctl_mtx);
    return NULL;
}

/* =========================================================================
 * Public API
 * ========================================================================= */
void a7r4_wifi_share_init(void)
{
    if (g_inited) return;
    g_inited = 1;
    g_want_mode = A7R4_WIFI_MODE_OFF;
    g_active_mode = A7R4_WIFI_MODE_OFF;
    g_qr_visible = 0;
    g_pin_enabled = 0;
    snprintf(g_status_menu, sizeof(g_status_menu), "未开启 (待机)");
    snprintf(g_cred_menu, sizeof(g_cred_menu), "%s / 密码:%s", SHARE_SSID, SHARE_PASS);
}

void a7r4_wifi_share_shutdown(void)
{
    pthread_mutex_lock(&g_req_mtx);
    g_want_mode = A7R4_WIFI_MODE_OFF;
    g_req_gen++;
    g_worker_cancel = 1;
    pthread_mutex_unlock(&g_req_mtx);

    hide_card_now();
    stop_http_server();
    pthread_mutex_lock(&g_ctl_mtx);
    stop_wifi_ap();
    upm_release();
    pthread_mutex_lock(&g_media_mtx);
    free(g_media);
    g_media = NULL;
    g_media_cnt = 0u;
    pthread_mutex_unlock(&g_media_mtx);
    g_active_mode = A7R4_WIFI_MODE_OFF;
    g_want_mode = A7R4_WIFI_MODE_OFF;
    pthread_mutex_unlock(&g_ctl_mtx);
}

void a7r4_wifi_share_set_mode(int mode)
{
    int need_spawn = 0;
    if (mode < A7R4_WIFI_MODE_OFF || mode > A7R4_WIFI_MODE_EXISTING)
        mode = A7R4_WIFI_MODE_OFF;
    if (!g_inited) a7r4_wifi_share_init();

    pthread_mutex_lock(&g_req_mtx);
    g_want_mode = mode;
    g_req_gen++;
    g_worker_cancel = 1;
    if (mode != A7R4_WIFI_MODE_OFF) {
        g_qr_visible = 1;
    }
    if (!g_worker_running) {
        g_worker_running = 1;
        need_spawn = 1;
    }
    pthread_mutex_unlock(&g_req_mtx);

    if (mode == A7R4_WIFI_MODE_OFF) {
        hide_card_now();
    }

    if (need_spawn) {
        if (spawn_small_thread(wifi_worker_thread, NULL) != 0) {
            pthread_mutex_lock(&g_req_mtx);
            g_worker_running = 0;
            pthread_mutex_unlock(&g_req_mtx);
        }
    }
}

int a7r4_wifi_share_get_mode(void)
{
    return g_want_mode;
}

void a7r4_wifi_share_set_qr_visible(int vis)
{
    g_qr_visible = vis ? 1 : 0;
    if (g_qr_visible && g_want_mode != A7R4_WIFI_MODE_OFF) {
        show_card_now();
    } else {
        hide_card_now();
    }
}

int a7r4_wifi_share_get_qr_visible(void)
{
    return g_qr_visible;
}

void a7r4_wifi_share_set_pin_enabled(int en)
{
    g_pin_enabled = en ? 1 : 0;
    if (g_active_mode != A7R4_WIFI_MODE_OFF)
        refresh_card_and_texts(1, g_active_mode != A7R4_WIFI_MODE_EXISTING, NULL);
}

int a7r4_wifi_share_get_pin_enabled(void)
{
    return g_pin_enabled;
}

void a7r4_wifi_share_rescan(void)
{
    g_rescan_req = 1;
}

void a7r4_wifi_share_tick(void)
{
    if (g_rescan_req && !g_worker_busy) {
        g_rescan_req = 0;
        do_media_rescan();
        if (g_active_mode != A7R4_WIFI_MODE_OFF)
            refresh_card_and_texts(1, g_active_mode != A7R4_WIFI_MODE_EXISTING, NULL);
    }
    /* Press MENU / Arrow / OK physical key (after 600ms debounce) to dismiss QR */
    if (g_qr_visible && a7r4_fb_rect_overlay_is_active()) {
        unsigned now = a7r3_now_ms();
        if ((unsigned)(now - g_qr_shown_ms) >= 600u &&
            a7r3_input_nav_key_press_seq() != g_qr_act_seq) {
            hide_card_now();
        }
    }
}

const char *a7r4_wifi_share_status_text(void)
{
    return g_status_menu[0] ? g_status_menu : "未开启";
}

const char *a7r4_wifi_share_cred_text(void)
{
    return g_cred_menu[0] ? g_cred_menu : SHARE_SSID " / " SHARE_PASS;
}
