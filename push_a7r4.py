#!/usr/bin/env python3
"""One-click launcher for Sony A7R4 (ILCE-7RM4 FW 1.20) RAM addon injection.

Features:
  1. Automatically uploads FilmSim_Pack.zplook to /tmp_bt/a7r4_looks.zplook (if present)
     so 16 film-simulation LUTs work even without copying LUT files to SD card.
  2. Runs A7R4-Addon/toolkit/tools/quick_push.py (handles both fresh boot and hot reload).
  3. Prints a concise Chinese status summary.
"""
from __future__ import annotations

import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TOOLKIT_TOOLS = ROOT / "toolkit" / "tools"
DEFAULT_LUT = ROOT / "sd_pack" / "LUT" / "Fujifilm_Pack.zplook"

if str(TOOLKIT_TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLKIT_TOOLS))

import camera_link as cl  # noqa: E402


def push_builtin_lut() -> None:
    if not DEFAULT_LUT.is_file():
        return
    data = DEFAULT_LUT.read_bytes()
    ctx = None
    try:
        ctx, dev, backend, sh, _ = cl.open_service_session(force=True)
        cl.check_tmpbt_space(sh, len(data) + 4096)
        cl.upload_tmpbt(backend, sh, "/tmp_bt/a7r4_looks.zplook", data)
        print(f"[+] 已同步内置 LUT 包到相机内存: {DEFAULT_LUT.name} ({len(data)} bytes)")
    except Exception as exc:  # noqa: BLE001
        print(f"[!] 同步内置 LUT 包跳过: {exc}")
    finally:
        if ctx is not None:
            try:
                ctx.__exit__(None, None, None)
            except Exception:  # noqa: BLE001
                pass


def main() -> int:
    print("============================================================")
    print("  Sony A7R4 (FW 1.20) 扩展菜单 V3.3.1 一键注入工具")
    print("  确认：相机已开机、USB连接=大容量存储、已用数据线连接电脑")
    print("============================================================\n")

    push_builtin_lut()
    time.sleep(0.3)

    cmd = [
        sys.executable, str(TOOLKIT_TOOLS / "inject_sd_loader.py"),
        "--profile", str(ROOT / "toolkit" / "profiles" / "a7r4_v120.json"),
        "--force",
        "--loader", str(ROOT / "toolkit" / "build" / "addon_a7r4_stage2.so"),
        "--opts", "parse=1 trigger=1 syssnd=0 mode=3 preview=0 refresh=1 sdscan=1 calib=1 adf=1 lut=1",
    ]
    rc = subprocess.call(cmd)
    if rc == 0:
        time.sleep(1.8)
        subprocess.call([sys.executable, str(TOOLKIT_TOOLS / "show_addon_log.py")])
    if rc == 0:
        print("\n============================================================")
        print("  [成功] 扩展菜单 V3.3.1 已注入相机内存！")
        print("  1. 直接拔掉 USB 线（不要关机）")
        print("  2. 按相机 MENU 键 -> 翻到最右侧第 7 类「拓展菜单」（共 9 页）")
        print("  3. 第 6 页：5GHz 快传；第 7 页：AI 追焦；第 8 页：双重曝光；第 9 页：定时B门/14位RAW！")
        print("============================================================")
    else:
        print(f"\n[失败] 注入退出码: {rc}，请检查相机是否开机、数据线连接是否松动。")
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
