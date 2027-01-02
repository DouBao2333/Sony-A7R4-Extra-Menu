[简体中文](README.md) | **English**

# Sony A7R4 Extra Menu Enhanced · V3.3.0 (Double Exposure + Timed Bulb/14-bit RAW + INT8 AI + 5GHz Gallery + 38 Film LUTs)

An enhanced pure-RAM extension menu suite for **Sony A7R4 (`ILCE-7RM4`, Firmware 1.20)**, built on [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) and [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE).

> **Safety First**: All extension code runs strictly in volatile RAM (`/tmp_bt` tmpfs) and temporary Wi-Fi configs reside in `/tmp/a7r4_net`, without flashing or modifying firmware partitions or NVRAM. Powering off returns the camera to 100% factory stock.

---

## What's New in V3.3.0 (Latest)

Integrated upstream [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) v73 modules, expanding Tab 7 to **9 pages** with `/log/a7r4_cfg.bin` v4 auto-persistence (backward-compatible with v2/v3):

### Page 8: In-Camera Double Exposure (Full 60MP JPEG Compositing)
- **Capabilities** ([`a7r4_double_exp.c`](addon/src/modules/a7r4_double_exp.c) · [`a7r4_de_core.c`](addon/src/modules/a7r4_de_core.c)):
  - **5 blend modes**: Screen / Lighten / Average / Add / Darken, **2–4 exposures**;
  - **Live-view ghost overlay**: Off / 25% / 40% / 60% (mutually exclusive with the Page 6 Wi-Fi QR card);
  - Full-resolution 60MP streaming decode/encode via embedded ARM NEON `libjpeg-turbo`, preserving Sony XMP/MPF & 1616×1080 preview for native playback.
- **How It Works (Workflow)**:
  1. **Prerequisite**: File format must include **JPEG** (`JPEG` or `RAW+JPEG`; RAW-only will not trigger).
  2. **Arm**: Choose mode, shot count, and ghost opacity on Page 8, select **Start → Start Now**, then press `MENU` to return to live view (it does **not** auto-fire the shutter; it waits in the background for new JPEGs).
  3. **Shot 1 (Ghost Overlay)**: Press the shutter manually for shot 1; after ~1s, shot 1 appears as a semi-transparent ghost overlay in live view for alignment (pauses automatically if you enter playback, resumes when returning to live view).
  4. **Remaining Shots (Auto-Compose)**: Frame and shoot the remaining 1–3 frames manually; once complete, the ghost clears and the camera composites all frames in-camera, **overwriting the last JPEG** (earlier individual shots remain on the SD card).
  5. **Continuous Mode & Stopping**: **It does NOT auto-exit after one group**—it automatically resets the baseline and waits for the next double-exposure group. When finished, return to Page 8 and select **Stop Double Exposure** to exit.

### Page 9: Timed Bulb + Long-Exposure 14-bit RAW
- **Timed Bulb** ([`a7r4_bulb.c`](addon/src/modules/a7r4_bulb.c)): Off / 45–600s presets / Custom (1–600s, 33 steps). In **M mode at `BULB`**, press the shutter once and release—the camera holds exposure for the target duration and releases automatically (press again to stop early).
- **Long-Exposure 14-bit RAW**: Pure-RAM 4-byte runtime patch to `av-cam.bin` keeping true 14-bit RAW during Bulb/long exposures (recommended: Uncompressed RAW, Silent Shooting Off, Long Exp. NR Off; verify `stride=1` with [`toolkit/tools/check_arw_bit.py`](toolkit/tools/check_arw_bit.py)).

---

## V3.2.3 Playback AF Focus Reticle Fixes

- **Fixed Playback AF Focus Reticle Remaining Visible While Zoomed** ([`a7r4_pbctx.c`](addon/src/modules/a7r4_pbctx.c) · [`a7r4_pb_focus.c`](addon/src/modules/a7r4_pb_focus.c)):
  - Hooked `viewUnified2.so`'s `ViewZoomPb` vtable (view ID `0x25`) so playback zoom entered via physical button, dial, or touch pinch immediately hides the focus reticle, keeps it hidden while panning or switching photos in zoom mode, and restores it automatically upon exiting zoom.
- **Fixed Single-Photo Dial-Turn Color-Block Artifacts & Reticle Clipping** ([`a7r4_fb.c`](addon/src/modules/a7r4_fb.c)):
  - Expanded integrity sampling from 2 endpoints to 9 evenly-spaced points, switched stamping to dirty-write-only (zero uncached writes when intact, instant single-pixel self-healing), and prevented reticle colors from poisoning the saved `orig` background pixels.

---

## V3.2.2 On-Camera INT8 AI Detection & Tracking (Page 7)

- **New Page 7: On-Camera Pure-RAM INT8 AI Detection & Real-Time Tracking** ([`a7r4_tiny_ai.c`](addon/src/modules/a7r4_tiny_ai.c), ported & optimized from [BlackMaple1203/A7R4-Enhanced](https://github.com/BlackMaple1203/A7R4-Enhanced)):
  - **Zero Kernel Module, Pure RAM**: Reads Sony ISP live-view pyramid buffers directly from `/proc/udm/dmm_units` (hardware `L1 320×213` for full-frame + `L0 640×426` for SAHI 2×/2.5× crops), runs 3-core parallel INT8 inference with live OSD reticle & automatic Sony Real-Time Tracking (`doTrackingOn`), coexisting cleanly with the Page 6 QR card.
  - **Cortex-A5 Speed Optimizations**: 32-bit word-aligned uncached reads with adjacent-pixel reuse, hardware `L1` full-frame capture, pipelined ARMv7-A `sxtb16`/`smlad` `PW1x1` microkernel compiled with **`-mcpu=cortex_a5 -O3`**, zero-syscall intra-frame thread barrier, fast background softmax pruning, and 2px OSD reticle deadzone.
  - **Public `Fsys_*` SD Model Scanner & Persistence v3**: Scans `/AI_MODELS/*.a7ai` reliably across FAT32/exFAT dual slots (filtering macOS `._*` files) and persists AI settings in `/log/a7r4_cfg.bin` (backward-compatible with v2).
- **Bird Recall & Speed Calibration Pack** ([`tools/tune_bird_models.py`](tools/tune_bird_models.py) · [`sd_pack/AI_MODELS/`](sd_pack/AI_MODELS/)):
  - Recalibrated suppressed bird-class biases (`03_sky_air_bird` +1.05, `04_bcp_univ_v3` +0.75, `05_wildlife_pets` +0.85) and added two fast bird models: **`09_bird_eco80_fast.a7ai`** (`80×56`, `4.56M MACs`, **4.3× faster** than `03`) and **`08_bird_fast_v2.a7ai`** (`96×64`, `6.67M MACs`, **3× faster** than `03`). Ships 10 SD `.a7ai` models total + built-in aircraft model.

---

## V3.1.3 Sony ISP-Native Color-Calibrated Film LUTs

- **Sony ISP-Native Color-Calibrated Film LUTs — Zero Color Cast** ([`tools/build_film_pack.py`](tools/build_film_pack.py)):
  - Fixed the V3.1.2 purple/orange color casts and dull ~82% white point caused by unconstrained 3×3 fitting to darkroom-print `.cube` files. Rebuilt all film looks with Sony ISP-native relative 3×3 linear matrices + 96-pt gamma curves backed by automated colorimetric guardrails (`|tint| <= 0.052`, crisp highlights `g[79] >= 975`, clean shadows `g[15] >= 210`).
- **38 Calibrated Film Simulation LUTs Split into 3 Brand Packs** (`sd_pack/LUT/`):
  - [`Fujifilm_Pack.zplook`](sd_pack/LUT/Fujifilm_Pack.zplook) (15 looks: Classic Neg, Classic Chrome, Nostalgic Neg, Eterna, Pro 400H, C200, Superia 400/800/1600, Provia 100F, Velvia 50/100, Astia 100F, FP-100c, Acros 100)
  - [`Kodak_Pack.zplook`](sd_pack/LUT/Kodak_Pack.zplook) (13 looks: Portra 160/400/800, Gold 200, UltraMax 400, Ektar 100, Ektachrome E100, Kodachrome 64/200, Vision3 250D/500T, Tri-X 400, T-Max 400)
  - [`Classic_Films_Pack.zplook`](sd_pack/LUT/Classic_Films_Pack.zplook) (10 looks: CineStill 800T, Ricoh Positive, Leica Natural, Cine Teal-Orange, Agfa Vista 200, Agfa Precisa 100, Polaroid 669, Ilford HP5 Plus 400, Ilford Delta 400, Rollei Retro 80S)

---

## V3.1.2 SD Card LUT Refresh Reliability

- **Rock-Solid SD Card LUT Refresh & Auto-Rescan** ([`a7r4_lut.c`](addon/src/modules/a7r4_lut.c) · [`a7r3_native_tab7.c`](addon/src/modules/a7r3_native_tab7.c)):
  - Switched primary SD LUT scanning and reading to verified public `libInfraFsys.so` `Fsys_*` APIs (works seamlessly on both **FAT32 & exFAT** across Slot 1 `B:` and Slot 2 `A:`), reading packs in a full loop until EOF, ignoring macOS `._*` files, and fixing the legacy path-index bug.
  - Opening **Select LUT Pack** on Page 3 now silently refreshes the SD pack list (~10ms without interrupting the active LUT), and manual rescan displays both discovered pack count and look count.

---

## V3.1 Wi-Fi Stability & Compatibility Upgrades

- **Freeze-Free Hot 5GHz ↔ 2.4GHz Switching**: Switching bands now restarts only user-space AP daemons (~1s hot switch without unloading `bcmdhd` or power-cycling BCM4339); replaced multi-thread mode changes with a single coalescing worker state machine and mutex-guarded framebuffer overlay updates.
- **Hardened 5GHz Link & HTTP Transfer Stability**: Caps BCM4339 5GHz SoftAP to stable 20/40MHz (`bw_cap 5g 3`, `dynamic_bw 0`, `roam_off 1`, `txbf 0`, `disassoc_low_ack=0`, `dhd_slpauto=0`) using per-unit high-power NVRAM calibration; adds full `EINTR`/`EAGAIN` retry in `send_all()`, expands HTTP concurrency to 24 sockets (with 3-stream cap only on `/api/file`) so iOS Safari / Android preconnects never starve the gallery UI.
- **Accurate Dual-Slot Mapping & Full-Stream Video Covers**: Fixed A7R4 physical SD slot mapping (`B:` = Slot 1, `A:` = Slot 2); streams complete MP4 `THMBNL` JPEGs in 32KB chunks (eliminating gray truncated bottoms), validates FAT timestamps against stale orphan covers, and appends per-file cache fingerprints (`&v=...`) plus automatic retry & MB/s speed display in the web gallery.

---

## Core V3.0 Highlight (Page 6: 5GHz QR Wi-Fi Photo Gallery)

1. **In-Camera 5GHz QR Wi-Fi HTTP Photo Gallery** ([`a7r4_wifi_share.c`](addon/src/modules/a7r4_wifi_share.c) · [`a7r4_qr.c`](addon/src/modules/a7r4_qr.c) · [`a7r4_share_web.h`](addon/src/modules/a7r4_share_web.h))
   - **Native BCM4339 5GHz High-Power SoftAP**: Launches a clean pure SoftAP (`A7R4-Share` / `12345678`, 5GHz `Ch149 → Ch36 → Ch6` fallback) using dual high-power NVRAM with chip power-saving disabled (`PM=0`, `mpc=0`, `frameburst=1`) in ~2 seconds; also supports `2.4GHz` and `Web-Only (Existing Wi-Fi)` modes.
   - **No-Internet Disconnect Immunity**: DHCP intentionally omits `option routers`, so Android/HyperOS/iOS treat the camera AP as a local direct link—no "No Internet" drop prompts and your phone keeps cellular 5G internet active while transferring photos.
   - **Tear-Free Offscreen Dual-QR Overlay**: Freestanding ISO/IEC 18004 QR encoder rendered offscreen in cached RAM and blitted via 32-bit aligned row copy (zero flicker/tearing). Scan left QR to join Wi-Fi, right QR to open the album; press physical `MENU` / Arrow keys to cleanly dismiss the QR card (immune to EVF eye-sensor/touch noise) while the server keeps running in the background.
   - **Safe Shutdown/Suspend Hooks**: Hooked into Sony's `onStopping` / `onSuspending` lifecycle to stop HTTP/DHCP/WPA and power down `bcmdhd` cleanly even if you flip the power switch while Wi-Fi is active.
   - **App-Free Mobile Web Gallery (`http://192.168.43.1:8080`)**:
     - Scans **both SD card slots (Slot 1 / Slot 2)**, grouped by date with `All / JPG / RAW (ARW) / MP4 / Slot 1 / Slot 2` filters;
     - Fast EXIF thumbnail / ARW embedded preview / MP4 `THMBNL` cover extraction;
     - Full **HTTP Range** seeking for inline 4K MP4 playback + `TCP_NODELAY` & 64KB balanced `SO_SNDBUF` streaming downloads for 122MB uncompressed ARWs;
     - Multi-select client-side **STORE-mode single `.zip` download** and optional random 6-digit access PIN.

---

## Core Features (V2.0 + V3.3.0)

- **Full Settings Auto-Persistence (v4)** ([`a7r4_persist.c`](addon/src/modules/a7r4_persist.c)): Persists Pages 1–5 + Page 7 AI + Page 8 Double Exposure + Page 9 Timed Bulb/14-bit RAW settings with magic header + FNV-1a checksum to isolated `/log/a7r4_cfg.bin` (backward-compatible with v2/v3; survives battery swaps, reboots, and SD formatting).
- **Rootless Native Android USB-OTG Injector V3.3.0** ([`android_app/`](android_app/)): Inject in 3–5 seconds with a USB-C cable—no PC, no Root, no Termux required. Bundles V3.3.0 `.so` and 38 color-calibrated film simulation LUTs.
- **Windows Compatibility Fixes**: Auto-loads `libusb-package` DLL, handles `CreateFile` permission errors, and fixes multi-MB `PID 0x0336` USB ZLP framing.
- **Full Companion Toolchain** ([`tools/`](tools/) & [`sd_pack/`](sd_pack/)): Read-only NVRAM & `/dev/nflasha*` flash backup scripts, S-Log3 `.cube` → `.zplook` direct-out converter, 16-look film LUT generator, and 8 synthesized mechanical shutter WAVs.

---

## Quick Start

### Prerequisites
- Camera: **Sony A7R4 (`ILCE-7RM4`, NOT A7R4A)** on official **Firmware 1.20**.
- Camera USB mode: `MENU → Setup → USB Connection → Mass Storage`, battery ≥ 40%.

### Option A: Rootless Android Injection (Recommended)
1. Download **`A7R4-Injector-V3.3.0.apk`** from [Releases](https://github.com/DouBao2333/Sony-A7R4-Extra-Menu/releases) (or build locally with `python android_app/build_apk.py`).
2. Connect your phone and A7R4 via USB-C data cable, open **A7R4 注入器 V3.3.0**, tap **Inject**, approve the USB prompts, and unplug once finished.
3. Open `MENU` → Tab 7 (**Extra Menu**, 9 pages) → **Page 6** (5GHz QR Wi-Fi Gallery), **Page 7** (INT8 AI Detection & Tracking), **Page 8** (Double Exposure), or **Page 9** (Timed Bulb & 14-bit Long-Exposure RAW).

### Option B: Windows One-Click Injection
1. Install Python 3.10+ dependencies: `python -m pip install -r requirements.txt`
2. On first run, install **WinUSB** via [Zadig](https://zadig.akeo.ie/) for `054C:0CCA` and `054C:0336`.
3. Double-click **`A7R4_Push_Win.bat`** (or run `python push_a7r4.py`).

### Option C: Rebuild V3.1 `addon_a7r4_stage2.so` from Source
Place `libc-2.11.2.so`, `libdl-2.11.2.so`, and `libpthread-2.11.2.so` extracted from your own A7R4 FW 1.20 firmware into `fw_lib/`:
```powershell
python -m pip install ziglang pyelftools
python tools/build_v3_addon.py
```

---

## Disclaimer & Credits

- For research and educational purposes only; not affiliated with Sony Corporation. Use at your own risk and only on **ILCE-7RM4 FW 1.20**.
- Built upon [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon), [BlackMaple1203/A7R4-Enhanced](https://github.com/BlackMaple1203/A7R4-Enhanced) (on-camera INT8 AI detection/tracking & `.a7ai` models), [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) (MIT), inspired by [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin), and the Sony Alpha open-source community.
