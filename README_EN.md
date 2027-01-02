[简体中文](README.md) | **English**

# Sony A7R4 Extra Menu Enhanced · V3.3.1 (Double Exposure + Timed Bulb/14-bit RAW + INT8 AI + 5GHz Gallery + 38 Film LUTs)

An enhanced pure-RAM extension menu suite for **Sony A7R4 (`ILCE-7RM4`, Firmware 1.20)**, built on [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) and [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE).

> **Safety First**: All extension code runs strictly in volatile RAM (`/tmp_bt` tmpfs) and temporary Wi-Fi configs reside in `/tmp/a7r4_net`, without flashing or modifying firmware partitions or NVRAM. Powering off returns the camera to 100% factory stock with zero brick risk.

---

## 📖 Step-by-Step User Guide (Start Here)

> **How It Works in One Sentence**: This project does **NOT** flash firmware. It loads the extension menu into your camera's temporary RAM over USB in 3–5 seconds. When you power off or swap batteries, the camera returns to 100% stock; just plug in your phone for 5 seconds next time—all your extension settings are automatically remembered.

### 0. Check These 3 Things First
1. **Camera Model & Firmware**: Strictly for **Sony A7R4 (`ILCE-7RM4`, NOT A7R4A)** on official **`Firmware Ver. 1.20`**.
   - Check on camera: `MENU → Setup (Toolbox) → Version` → must show **`Body Ver. 1.20`**.
2. **Battery ≥ 40%**.
3. **Use a Data-Capable USB Cable**: A USB-C to USB-C data cable (for Android) or USB-A to USB-C data cable (for PC). *Charge-only cables will not detect the camera.*

---

### Step 1: One-Time Camera Setup
1. Power on the camera, go to `MENU → Setup (Toolbox) → USB Connection`, and set it to **`Mass Storage`**.
2. Exit the menu and leave the camera powered on.

---

### Step 2: Inject the Extra Menu (Choose Option A or B)

#### Option A: Rootless Android Phone Injection (Recommended · No PC · 5 Seconds)
1. **Install the App**: Go to [**Releases**](https://github.com/DouBao2333/Sony-A7R4-Extra-Menu/releases), download **`A7R4-Injector-V3.3.1.apk`**, and install it on your Android phone.
2. **Enable OTG (if needed)**: On Xiaomi / OPPO / vivo / OnePlus phones, search **`OTG`** in Android Settings and turn it on if the camera is not detected.
3. **Connect**: Plug your Android phone into the A7R4 with a USB-C data cable while the camera is turned on.
4. **One-Tap Inject**:
   - Open **A7R4 注入器 V3.3.1** and tap **Allow / OK** on the USB permission popup;
   - Tap the green **Inject** button;
   - *The camera switches into Service Mode midway and triggers a **second** USB permission popup—tap **OK** again*;
   - After 3–5 seconds, once the log shows success, **unplug the cable**.
5. **Done!**: Press `MENU` on the camera and scroll all the way right to find the new **7th green tab (Extra Menu, 9 pages)**.

#### Option B: Windows PC USB Injection
1. **Download & Install Python Dependencies**: Download/clone this repo (Python 3.10+ required) and run:
   ```powershell
   python -m pip install -r requirements.txt
   ```
2. **One-Time WinUSB Driver Setup (First Time Only)**:
   - Open [Zadig](https://zadig.akeo.ie/) → `Options → List All Devices`;
   - Connect the powered-on A7R4, select **`ILCE-7RM4`** (`054C:0CCA`), choose **`WinUSB`**, and click **`Replace Driver`**;
   - On the first injection, the camera switches to `Sony USB Device` (`054C:0336`)—replace its driver with **`WinUSB`** in Zadig as well.
   - *Note: With WinUSB installed, Windows won't mount the camera as a USB drive; use a card reader or Page 6's 5GHz Wi-Fi Gallery to transfer photos.*
3. **Inject**: Double-click **`A7R4_Push_Win.bat`** (or run `python push_a7r4.py`), then unplug once finished.

---

### Step 3: Copy Film LUTs / AI Models / Shutter Sounds to SD Card (Optional, Recommended)

Basic features work out of the box (the APK bundles 38 fallback film LUTs and 1 built-in aircraft AI model), and copying [`sd_pack/`](sd_pack/) to your SD card unlocks everything:

Copy the three folders from [`sd_pack/`](sd_pack/) directly to the **root of your SD card** (**Slot 1 or Slot 2 both work**):

```text
SD Card Root/
├── LUT/                  ← 38 Color-Calibrated Film LUTs (Fujifilm 15 + Kodak 13 + Classic 10)
│   ├── Fujifilm_Pack.zplook
│   ├── Kodak_Pack.zplook
│   └── Classic_Films_Pack.zplook
├── AI_MODELS/            ← 10 On-Camera INT8 AI Models (Birds / Aircraft / Wildlife / Vehicles)
│   ├── 09_bird_eco80_fast.a7ai   (Fastest birding model)
│   ├── 08_bird_fast_v2.a7ai      (Balanced high-recall birding)
│   └── ...
└── SHUTTER_SFX/          ← Custom mechanical/fun shutter .wav files
```

> Insert the SD card back into the camera and tap **Refresh** on the corresponding Extra Menu page.

---

### Step 4: Quick Guide to All 9 Pages of the Extra Menu

Press `MENU` and navigate to Tab 7 (**Extra Menu**):

| Page | Feature | How to Use |
| :---: | :--- | :--- |
| **Page 1** | Core Toggles & Playback AF Point | Enable **EV Dial Lock**, **Playback AF Focus Reticle** (shows where AF locked in playback; auto-hides when zoomed), **Menu Touch**, and **Shutter SFX On/Volume**. |
| **Page 2** | Shutter SFX / Aspect Mask / Reset | Pick & preview custom shutter sounds; enable **2.35:1 / 16:9 / 4:3 / 1:1 frame masks**; one-tap **Reset All Settings** at the bottom. |
| **Page 3** | In-Camera Film LUTs | Turn **LUT On** → **Select LUT Pack** (Fujifilm / Kodak / Classic) → **Select LUT** for live view & direct JPEG output. |
| **Page 4** | Live LUT Fine-Tuning | Adjust **Strength, Contrast, Saturation, Fade, Highlights, and Shadows** in real time. |
| **Page 5** | Focus Bracketing | Set shot count, step size, and direction → **Start** to auto-shoot focus stacks for macro/landscape. |
| **Page 6** | **5GHz QR Wi-Fi Photo Gallery** | Select **`On (5GHz First)`** to show dual QR codes:<br>① Scan the **left QR** with your phone to join the camera's Wi-Fi (your phone keeps cellular 5G internet active!);<br>② Scan the **right QR** to open the web gallery and download full-res JPG / ARW / 4K MP4 or multi-select `.zip`;<br>③ Press `MENU` or Arrow keys to hide the QR overlay while transfers continue in the background. Switch to `2.4GHz` if needed. |
| **Page 7** | **On-Camera INT8 AI Tracking** | After copying `/AI_MODELS/`, select a model (for birds: **`09_bird_eco80_fast.a7ai`** or **`08_bird_fast_v2.a7ai`** with **Full-Frame Fast** mode) and turn it on for live detection boxes + automatic Sony Real-Time Tracking. |
| **Page 8** | **In-Camera Double Exposure** | ① Set file format to **JPEG** or **RAW+JPEG** (RAW-only won't trigger);<br>② Top **Double Exposure Switch** defaults to **Off** to prevent accidental triggers—pick **Single** (auto-turns Off after 1 group, recommended) or **Continuous**, then press `MENU` to return to live view;<br>③ Press the shutter manually for Shot 1 (ghost overlay appears after ~1s);<br>④ Shoot the remaining frames to auto-composite and **overwrite the last JPEG**; Single mode turns Off automatically, or switch back to **Off** anytime to stop immediately. |
| **Page 9** | **Timed Bulb + 14-bit Long-Exp RAW** | Set mode dial to **M** and shutter speed to **`BULB`**. Pick a duration on Page 9, press the shutter once and release—exposure stops automatically (press again to stop early). Toggle **Long-Exp 14-bit RAW** (use Uncompressed RAW, Silent Shooting Off, Long Exp. NR Off). |

---

### Step 5: FAQ

- **Q1: Why did Tab 7 disappear after turning the camera off?**
  - **Completely normal!** Pure-RAM execution never modifies camera firmware. Just reconnect your phone and tap Inject (5 seconds)—all your saved settings automatically reload. *(Sleep/standby keeps the menu active; only full power-off or battery removal clears RAM.)*
- **Q2: My Android phone doesn't detect the camera.**
  - Check: ① Camera `USB Connection` is set to **`Mass Storage`**; ② Use a data-capable USB cable (not charge-only); ③ Enable **`OTG`** in Android Settings.
- **Q3: Is this safe? Can it brick my camera?**
  - Zero firmware or bootloader writes. Pulling the battery restores 100% factory state.
- **Q4: Does this work on A7R4A (`ILCE-7RM4A`) or other firmware versions?**
  - **No.** Memory offsets are strictly for **`ILCE-7RM4` FW 1.20**.

---

## Changelog & Technical Highlights

### What's New in V3.3.1 (Latest)
- **Independent Double Exposure Switch & Single-Shot Auto-Off** ([`a7r4_double_exp.c`](addon/src/modules/a7r4_double_exp.c) · [`a7r3_native_tab7.c`](addon/src/modules/a7r3_native_tab7.c)):
  - Reorganized Page 8 into **4 clean rows** with a top **Double Exposure Switch** (`Off` / `Single` / `Continuous`), replacing the separate Start/Stop actions;
  - Always defaults to **`Off`** on boot (never auto-armed) so normal JPEG shooting never triggers double exposure accidentally;
  - **`Single`** mode automatically switches back to **`Off`** after compositing one group, while switching to **`Off`** mid-sequence cancels immediately (or safely defers if compositing is in progress).

### V3.3.0: Double Exposure & Timed Bulb / 14-bit RAW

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

## Core Features (V2.0 + V3.3.1)

- **Full Settings Auto-Persistence (v4)** ([`a7r4_persist.c`](addon/src/modules/a7r4_persist.c)): Persists Pages 1–5 + Page 7 AI + Page 8 Double Exposure + Page 9 Timed Bulb/14-bit RAW settings with magic header + FNV-1a checksum to isolated `/log/a7r4_cfg.bin` (backward-compatible with v2/v3; survives battery swaps, reboots, and SD formatting).
- **Rootless Native Android USB-OTG Injector V3.3.1** ([`android_app/`](android_app/)): Inject in 3–5 seconds with a USB-C cable—no PC, no Root, no Termux required. Bundles V3.3.1 `.so` and 38 color-calibrated film simulation LUTs.
- **Windows Compatibility Fixes**: Auto-loads `libusb-package` DLL, handles `CreateFile` permission errors, and fixes multi-MB `PID 0x0336` USB ZLP framing.
- **Full Companion Toolchain** ([`tools/`](tools/) & [`sd_pack/`](sd_pack/)): Read-only NVRAM & `/dev/nflasha*` flash backup scripts, S-Log3 `.cube` → `.zplook` direct-out converter, 16-look film LUT generator, and 8 synthesized mechanical shutter WAVs.

---

## Advanced Usage & Building from Source

### Convert S-Log3 `.cube` to In-Camera `.zplook`
```powershell
python tools/cube_to_zplook.py --cine SL3SG3C.cube --sg3 SL3SG3.cube --name My709 --out sd_pack/LUT/My709.zplook
```
Copy the generated `.zplook` file to `/LUT/` on your SD card and refresh on Page 3.

### Rebuild V3.3.1 `addon_a7r4_stage2.so` from Source
Place `libc-2.11.2.so`, `libdl-2.11.2.so`, and `libpthread-2.11.2.so` extracted from your own A7R4 FW 1.20 firmware into `fw_lib/`:
```powershell
python -m pip install ziglang pyelftools
python tools/build_v3_addon.py
```

---

## Disclaimer & Credits

- For research and educational purposes only; not affiliated with Sony Corporation. Use at your own risk and only on **ILCE-7RM4 FW 1.20**.
- Built upon [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon), [BlackMaple1203/A7R4-Enhanced](https://github.com/BlackMaple1203/A7R4-Enhanced) (on-camera INT8 AI detection/tracking & `.a7ai` models), [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) (MIT), inspired by [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin), and the Sony Alpha open-source community.
