[简体中文](README.md) | **English**

# Sony A7R4 Extra Menu Enhanced · V2.0 (Windows + Rootless Android USB Injector)

An enhanced pure-RAM extension menu suite for **Sony A7R4 (`ILCE-7RM4`, Firmware 1.20)**, built on [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) and [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE).

> **Safety First**: All extension code runs strictly in volatile RAM (`/tmp_bt` tmpfs) without flashing or modifying firmware partitions. Powering off or removing the battery returns the camera to 100% factory stock.

---

## What's New in V2.0

1. **Full 5-Page Menu Auto-Persistence** ([`a7r4_persist.c`](addon/src/modules/a7r4_persist.c))
   - Automatically persists all **22 settings across all 5 menu pages** (EV dial shield, dual level+histogram HUD, playback AF focus reticle, menu touch, custom shutter SFX mode/volume/selection, framing mask ratio/style, LUT kernel switch/pack/look/strength/contrast/saturation/fade/highlights/shadows/mode, and focus bracketing count/step/direction).
   - Uses a 350ms debounced worker-thread write with magic header + FNV-1a checksum to `/log/a7r4_cfg.bin` (isolated 500 MB `/log` VFAT partition — zero risk to bootloaders or firmware partitions). Survives battery swaps, reboots, and in-camera SD card formatting, with automatic bounds clamping on restore.
   - Resettable via camera Page 2 ("Restore Defaults") or one-tap **"Clear Memory"** in the Android V2.0 app.
2. **Rootless Native Android USB-OTG Injector V2.0** ([`android_app/`](android_app/))
   - No PC, no Root, no Termux required — connect your Android phone and A7R4 via a USB-C to USB-C data cable and inject in **3–5 seconds**.
   - Full native Android `UsbManager` implementation of Sony `MSC (054C:0CCA) → Senser Service Mode (054C:0336)` auth handshake, FileControl upload, and BusyBox USB terminal shell.
   - Zero runtime assembler dependency: bundles 7 bit-for-bit verified ARM32 static ELF/stub templates, prebuilt V2.0 `addon_a7r4_stage2.so`, and 16 film-simulation LUTs, plus SAF picker for custom `.so` updates.
3. **Windows Compatibility Fixes**
   - Automatic `libusb-package` DLL discovery in [`libusb.py`](toolkit/vendor/pmca/usb/driver/generic/libusb.py).
   - Resilient Windows drive enumeration in [`msc.py`](toolkit/vendor/pmca/usb/driver/windows/msc.py).
   - Fixed USB ZLP packet boundary handling on `PID 0x0336` for multi-megabyte `readFile` transfers in [`sony.py`](toolkit/vendor/pmca/usb/sony.py).
4. **Companion Tools & Open-Source Packs** ([`tools/`](tools/) & [`sd_pack/`](sd_pack/))
   - **Read-Only Backup**: [`backup_camera.py`](tools/backup_camera.py) (NVRAM/Backup preset & system info) and [`dump_flash.py`](tools/dump_flash.py) (read-only verified `/dev/nflasha*` partition dump).
   - **S-Log3 `.cube` → `.zplook` Converter**: [`cube_to_zplook.py`](tools/cube_to_zplook.py) converts 33³ S-Log3 / S-Gamut3(.Cine) `.cube` LUTs into camera direct-out JPG `.zplook` packs for both Standard Creative Style (ISO 100) and PP8/PP9 S-Log3 modes.
   - **LUT & Shutter SFX Generators**: [`make_lut_pack.py`](tools/make_lut_pack.py) (16 film-sim + 8 daily looks) and [`make_sfx_pack.py`](tools/make_sfx_pack.py) (8 synthesized 24kHz 16-bit mono mechanical shutter WAVs).

---

## Quick Start

### Prerequisites
- Camera: **Sony A7R4 (`ILCE-7RM4`, NOT A7R4A)** on official **Firmware 1.20**.
- Camera USB mode: `MENU → Setup → USB Connection → Mass Storage`, battery ≥ 40%.

### Option A: Windows One-Click Injection
1. Install Python 3.10+ dependencies:
   ```powershell
   python -m pip install -r requirements.txt
   ```
2. On first run, install **WinUSB** via [Zadig](https://zadig.akeo.ie/) for `054C:0CCA` (Mass Storage) and `054C:0336` (`Sony USB Device` Service Mode).
3. Connect the powered-on camera and double-click **`A7R4_Push_Win.bat`** (or run `python push_a7r4.py`).
4. Unplug the cable (without powering off) and press `MENU` → Tab 7 (**Extra Menu**).

### Option B: Rootless Android Injection (V2.0 APK)
1. Install `A7R4-Injector-V2.0.apk` from Releases or build locally with JDK 17+ and Android SDK 34:
   ```powershell
   python android_app/build_apk.py
   ```
2. Connect phone to camera with a USB-C data cable, open **A7R4 注入器 V2.0**, tap **Inject**, approve the USB permission prompts, and unplug once complete.

### Option C: Convert Custom S-Log3 `.cube` LUTs
```powershell
python tools/cube_to_zplook.py --cine SL3SG3C.cube --sg3 SL3SG3.cube --name My709 --out sd_pack/LUT/My709.zplook
```
Copy `sd_pack/LUT/` and `sd_pack/SHUTTER_SFX/` to the root of your SD card.

### Option D: Rebuild V2.0 `addon_a7r4_stage2.so` from Source
Place `libc-2.11.2.so`, `libdl-2.11.2.so`, and `libpthread-2.11.2.so` extracted from your own A7R4 FW 1.20 firmware into `fw_lib/` (no Sony copyrighted binaries are included in this repo):
```powershell
python -m pip install ziglang pyelftools
python tools/build_v2_addon.py
```

---

## Disclaimer & Credits

- For research and educational purposes only; not affiliated with Sony Corporation. Use at your own risk and only on **ILCE-7RM4 FW 1.20**.
- Built upon [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon), [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) (MIT), and the Sony Alpha open-source community.
