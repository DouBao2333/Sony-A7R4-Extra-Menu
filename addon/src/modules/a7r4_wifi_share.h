#ifndef A7R4_WIFI_SHARE_H
#define A7R4_WIFI_SHARE_H

#include <stdint.h>

/* Sony A7R4 (ILCE-7RM4 FW 1.20) pure-RAM Wi-Fi HTTP Photo Gallery & QR Share.
 * Zero flash/NVRAM writes: all runtime configs live in /tmp/a7r4_net (tmpfs). */

#define A7R4_WIFI_MODE_OFF       0 /* Stopped, Wi-Fi powered down */
#define A7R4_WIFI_MODE_AP_5G     1 /* 5GHz priority AP (Ch149 -> Ch36 -> Ch6) + HTTP :8080 */
#define A7R4_WIFI_MODE_AP_24G    2 /* 2.4GHz compatible AP (Ch6) + HTTP :8080 */
#define A7R4_WIFI_MODE_EXISTING  3 /* HTTP :8080 only on existing camera Wi-Fi IP */

void a7r4_wifi_share_init(void);
void a7r4_wifi_share_shutdown(void);
void a7r4_wifi_share_tick(void);

/* Mode control (async worker thread; never blocks UI thread) */
void a7r4_wifi_share_set_mode(int mode);
int  a7r4_wifi_share_get_mode(void);

/* QR overlay visibility toggle (keeps HTTP server running in background when hidden) */
void a7r4_wifi_share_set_qr_visible(int vis);
int  a7r4_wifi_share_get_qr_visible(void);

/* Optional 6-digit access PIN (0 = open on WPA2 AP, 1 = random 6-digit PIN) */
void a7r4_wifi_share_set_pin_enabled(int en);
int  a7r4_wifi_share_get_pin_enabled(void);

/* Trigger manual dual-slot media rescan */
void a7r4_wifi_share_rescan(void);

/* Dynamic strings for Tab 7 Page 6 menu rows */
const char *a7r4_wifi_share_status_text(void);
const char *a7r4_wifi_share_cred_text(void);

#endif /* A7R4_WIFI_SHARE_H */
