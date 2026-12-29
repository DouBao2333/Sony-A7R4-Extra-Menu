#!/usr/bin/env python3
"""Generate camera-compatible 24kHz 16-bit mono PCM WAV shutter sound effects
for Sony A7R4-Addon (/SHUTTER_SFX/).

Specs from addon/src/modules/a7r3_shutter_sfx.c:
  - Format: standard PCM WAV (audio_fmt == 1), 16-bit, mono
  - Native sample rate: TARGET_RATE_HZ = 24000 Hz
  - Max raw file size: 262144 bytes; max duration ~1.30s
"""
from __future__ import annotations

import math
import random
import struct
import wave
from pathlib import Path

SR = 24000


def biquad_bandpass(samples: list[float], freq: float, q: float) -> list[float]:
    w0 = 2.0 * math.pi * freq / SR
    alpha = math.sin(w0) / (2.0 * q)
    b0 = alpha
    b1 = 0.0
    b2 = -alpha
    a0 = 1.0 + alpha
    a1 = -2.0 * math.cos(w0)
    a2 = 1.0 - alpha
    b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0
    out = [0.0] * len(samples)
    x1 = x2 = y1 = y2 = 0.0
    for i, x0 in enumerate(samples):
        y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        out[i] = y0
        x2, x1 = x1, x0
        y2, y1 = y1, y0
    return out


def biquad_lowpass(samples: list[float], freq: float, q: float = 0.707) -> list[float]:
    w0 = 2.0 * math.pi * freq / SR
    cw = math.cos(w0)
    alpha = math.sin(w0) / (2.0 * q)
    b0 = (1.0 - cw) / 2.0
    b1 = 1.0 - cw
    b2 = (1.0 - cw) / 2.0
    a0 = 1.0 + alpha
    a1 = -2.0 * cw
    a2 = 1.0 - alpha
    b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0
    out = [0.0] * len(samples)
    x1 = x2 = y1 = y2 = 0.0
    for i, x0 in enumerate(samples):
        y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        out[i] = y0
        x2, x1 = x1, x0
        y2, y1 = y1, y0
    return out


def add_burst(
    buf: list[float],
    start_ms: float,
    dur_ms: float,
    rng: random.Random,
    tones: list[tuple[float, float, float]],  # (freq_hz, decay_ms, amp)
    noise_amp: float = 0.0,
    noise_bp_hz: float = 2400.0,
    noise_q: float = 1.4,
    noise_decay_ms: float = 8.0,
    attack_ms: float = 0.6,
) -> None:
    s0 = int(start_ms * SR / 1000.0)
    n = int(dur_ms * SR / 1000.0)
    if s0 >= len(buf) or n <= 0:
        return
    n = min(n, len(buf) - s0)

    raw_noise = [rng.uniform(-1.0, 1.0) for _ in range(n)] if noise_amp > 0 else []
    if raw_noise:
        raw_noise = biquad_bandpass(raw_noise, noise_bp_hz, noise_q)

    att_samp = max(1.0, attack_ms * SR / 1000.0)
    for i in range(n):
        t_ms = i * 1000.0 / SR
        att = min(1.0, i / att_samp)
        val = 0.0
        for freq, dec, amp in tones:
            env = att * math.exp(-t_ms / max(dec, 0.2))
            val += amp * env * math.sin(2.0 * math.pi * freq * (i / SR))
        if raw_noise:
            nenv = att * math.exp(-t_ms / max(noise_decay_ms, 0.2))
            val += noise_amp * nenv * raw_noise[i]
        buf[s0 + i] += val


def finalize_and_write(path: Path, buf: list[float], lp_hz: float = 9500.0, peak_dbfs: float = -1.5) -> int:
    # Remove DC offset + smooth high-end for camera speaker clarity
    mean = sum(buf) / max(len(buf), 1)
    buf = [x - mean for x in buf]
    buf = biquad_lowpass(buf, lp_hz, 0.707)

    # Fade-out tail 10ms to avoid clicks
    fade = min(len(buf), int(0.010 * SR))
    for i in range(fade):
        buf[len(buf) - 1 - i] *= (i / fade)

    peak = max((abs(x) for x in buf), default=1.0)
    target = 32767.0 * (10.0 ** (peak_dbfs / 20.0))
    scale = target / peak if peak > 1e-9 else 0.0
    pcm = [max(-32767, min(32767, int(round(x * scale)))) for x in buf]

    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(SR)
        wf.writeframes(struct.pack(f"<{len(pcm)}h", *pcm))
    return path.stat().st_size


def build_all(out_dir: Path) -> list[tuple[str, int, float]]:
    rng = random.Random(20261230)
    created: list[tuple[str, int, float]] = []

    def make(name: str, dur_ms: float, fn, lp_hz: float = 9000.0):
        buf = [0.0] * int(dur_ms * SR / 1000.0)
        fn(buf, rng)
        sz = finalize_and_write(out_dir / name, buf, lp_hz=lp_hz)
        created.append((name, sz, dur_ms / 1000.0))

    # 1. Leica M Cloth Curtain — soft, muted, refined double-tap
    def leica_m(b, r):
        add_burst(b, 2, 40, r, [(240, 12, 0.85), (520, 7, 0.35), (1450, 4, 0.18)],
                  noise_amp=0.55, noise_bp_hz=1400, noise_q=1.2, noise_decay_ms=7.0, attack_ms=1.0)
        add_burst(b, 28, 48, r, [(195, 16, 0.72), (430, 9, 0.28), (1180, 5, 0.12)],
                  noise_amp=0.45, noise_bp_hz=1100, noise_q=1.3, noise_decay_ms=10.0, attack_ms=1.2)
    make("01_Leica_M_Cloth.wav", 150, leica_m, lp_hz=6500)

    # 2. Nikon FM2 Titanium — crisp metallic double snap
    def nikon_fm2(b, r):
        add_burst(b, 1, 55, r, [(310, 14, 0.7), (1680, 12, 0.55), (3420, 8, 0.42), (5100, 5, 0.25)],
                  noise_amp=0.95, noise_bp_hz=3200, noise_q=1.1, noise_decay_ms=9.0, attack_ms=0.4)
        add_burst(b, 32, 65, r, [(260, 18, 0.85), (1420, 15, 0.48), (2880, 10, 0.36)],
                  noise_amp=0.85, noise_bp_hz=2600, noise_q=1.2, noise_decay_ms=12.0, attack_ms=0.5)
    make("02_Nikon_FM2_Titan.wav", 190, nikon_fm2, lp_hz=9500)

    # 3. Hasselblad Leaf Shutter — tight, punchy mid-frequency click
    def hasselblad(b, r):
        add_burst(b, 2, 35, r, [(420, 9, 0.78), (1150, 7, 0.55), (2650, 5, 0.35)],
                  noise_amp=0.85, noise_bp_hz=2100, noise_q=1.6, noise_decay_ms=6.5, attack_ms=0.4)
        add_burst(b, 18, 45, r, [(320, 13, 0.65), (920, 9, 0.42), (2100, 6, 0.22)],
                  noise_amp=0.65, noise_bp_hz=1700, noise_q=1.5, noise_decay_ms=8.5, attack_ms=0.6)
    make("03_Hasselblad_Leaf.wav", 140, hasselblad, lp_hz=8500)

    # 4. Pro DSLR Mirror Slap — deep authoritative body thump + fast return
    def dslr_pro(b, r):
        add_burst(b, 1, 50, r, [(155, 18, 1.0), (360, 12, 0.65), (1850, 7, 0.4)],
                  noise_amp=1.0, noise_bp_hz=2200, noise_q=0.9, noise_decay_ms=10.0, attack_ms=0.5)
        add_burst(b, 42, 75, r, [(135, 22, 0.95), (310, 14, 0.55), (1420, 8, 0.32), (2950, 5, 0.2)],
                  noise_amp=0.9, noise_bp_hz=1900, noise_q=1.0, noise_decay_ms=13.0, attack_ms=0.6)
    make("04_Pro_DSLR_Slap.wav", 210, dslr_pro, lp_hz=8000)

    # 5. Contax G2 Titanium — crisp shutter + subtle precision micro-whir
    def contax_g2(b, r):
        add_burst(b, 2, 40, r, [(480, 10, 0.7), (2200, 9, 0.5), (4100, 6, 0.3)],
                  noise_amp=0.85, noise_bp_hz=3000, noise_q=1.4, noise_decay_ms=7.0, attack_ms=0.4)
        add_burst(b, 26, 40, r, [(390, 11, 0.55), (1750, 8, 0.35)],
                  noise_amp=0.6, noise_bp_hz=2300, noise_q=1.3, noise_decay_ms=8.0, attack_ms=0.5)
        # Brief high-precision motor whir (75ms..185ms)
        add_burst(b, 75, 115, r, [(680, 65, 0.22), (1360, 55, 0.16), (2040, 45, 0.08)],
                  noise_amp=0.25, noise_bp_hz=1800, noise_q=2.0, noise_decay_ms=55.0, attack_ms=12.0)
    make("05_Contax_G2_Snap.wav", 260, contax_g2, lp_hz=9000)

    # 6. Ricoh GR Quiet Street Tick — subtle discreet tactile click
    def ricoh_quiet(b, r):
        add_burst(b, 2, 26, r, [(880, 5, 0.5), (2400, 3.5, 0.38)],
                  noise_amp=0.5, noise_bp_hz=2800, noise_q=2.0, noise_decay_ms=4.0, attack_ms=0.3)
        add_burst(b, 16, 24, r, [(640, 6, 0.32)],
                  noise_amp=0.28, noise_bp_hz=2000, noise_q=1.8, noise_decay_ms=4.5, attack_ms=0.4)
    make("06_Ricoh_GR_Quiet.wav", 100, ricoh_quiet, lp_hz=7500)

    # 7. Rangefinder Crisp Metal — bright precision mechanical tick
    def rf_crisp(b, r):
        add_burst(b, 1, 35, r, [(620, 8, 0.65), (2950, 9, 0.55), (4700, 6, 0.32)],
                  noise_amp=0.75, noise_bp_hz=3600, noise_q=1.5, noise_decay_ms=6.0, attack_ms=0.3)
        add_burst(b, 24, 42, r, [(470, 10, 0.55), (2350, 8, 0.38)],
                  noise_amp=0.55, noise_bp_hz=2900, noise_q=1.5, noise_decay_ms=7.5, attack_ms=0.4)
    make("07_Rangefinder_Crisp.wav", 140, rf_crisp, lp_hz=9500)

    # 8. Classic Film Click + Ratchet Wind — mechanical click followed by 3-tooth film advance
    def film_wind(b, r):
        add_burst(b, 2, 42, r, [(250, 14, 0.85), (1520, 9, 0.45), (3100, 6, 0.28)],
                  noise_amp=0.85, noise_bp_hz=2500, noise_q=1.2, noise_decay_ms=8.0, attack_ms=0.4)
        add_burst(b, 30, 46, r, [(210, 15, 0.72), (1250, 10, 0.35)],
                  noise_amp=0.65, noise_bp_hz=1900, noise_q=1.3, noise_decay_ms=9.0, attack_ms=0.5)
        for k, t_ms in enumerate((120, 165, 212, 260)):
            add_burst(b, t_ms, 30, r, [(980 + k * 90, 6, 0.28), (2750, 4, 0.22)],
                      noise_amp=0.42, noise_bp_hz=3200, noise_q=2.2, noise_decay_ms=6.0, attack_ms=0.8)
    make("08_Film_Click_Wind.wav", 360, film_wind, lp_hz=9000)

    return created


def main() -> int:
    out_dir = Path(__file__).resolve().parent.parent / "sd_pack" / "SHUTTER_SFX"
    items = build_all(out_dir)
    print(f"[+] Generated {len(items)} WAV shutter sounds in {out_dir}:")
    for name, sz, dur in items:
        print(f"    {name:26s} {sz:6d} bytes  ({dur:.2f}s, 24kHz 16-bit mono)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
