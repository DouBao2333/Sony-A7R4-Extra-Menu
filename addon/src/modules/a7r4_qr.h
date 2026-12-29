#ifndef A7R4_QR_H
#define A7R4_QR_H

#include <stddef.h>
#include <stdint.h>

/* Compact freestanding ISO/IEC 18004 QR encoder (Versions 1..6, Byte mode, ECC-L).
 * Capacity up to 134 bytes (plenty for Wi-Fi credentials and album URLs). */
#define A7R4_QR_MAX_SIZE 41 /* Version 6 = 41x41 modules */

typedef struct {
    int size; /* 21, 25, 29, 33, 37, or 41 */
    uint8_t modules[A7R4_QR_MAX_SIZE * A7R4_QR_MAX_SIZE]; /* 1 = dark, 0 = light */
} a7r4_qr_t;

/* Returns 0 on success, -1 if input too long or invalid. */
int a7r4_qr_encode(a7r4_qr_t *out, const uint8_t *data, size_t len);

/* Draw dual-QR Wi-Fi share overlay card directly into a 640x480 RGBA4444 buffer. */
typedef struct {
    int active;
    int band_mode;      /* 0=init, 1=5GHz, 2=2.4GHz, 3=LAN */
    int photo_count;
    int pin_enabled;
    char status[48];
    char ssid[40];
    char pass[32];
    char ip[24];
    char pin[12];
    a7r4_qr_t qr_wifi;
    a7r4_qr_t qr_url;
    int has_qr_wifi;
    int has_qr_url;
} a7r4_qr_card_t;

#define A7R4_QR_CARD_W 560u
#define A7R4_QR_CARD_H 360u
#define A7R4_QR_CARD_X 40u
#define A7R4_QR_CARD_Y 60u

/* Render the dual-QR card cleanly into a cached RAM RGBA4444 buffer (560x360). */
void a7r4_qr_render_card_ram(uint16_t *dst, unsigned w, unsigned h,
                             const a7r4_qr_card_t *card);

#endif /* A7R4_QR_H */
