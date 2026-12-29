#!/usr/bin/env python3
"""Read-only backup tool for Sony ILCE-7RM4 via USB Service Mode.

Performs strictly read-only operations:
  1. Reads camera model, kernel/CPU info, mount table, and /dev/nflash* partition layout.
  2. Exports Sony NVRAM / Backup preset data (memory & flash) and Backup ID 0x01070bff.
  3. Saves im.elf /proc/<pid>/maps and optionally downloads mapped /lib/*.so with MD5 verification.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TOOLKIT_TOOLS = ROOT / "toolkit" / "tools"
if str(TOOLKIT_TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLKIT_TOOLS))

import camera_link as cl  # noqa: E402
from pmca.usb.sony import SonySenserCamera  # noqa: E402


def extract_mapped_libs(maps_text: str) -> list[str]:
    libs: list[str] = []
    seen: set[str] = set()
    for line in maps_text.splitlines():
        parts = line.split()
        if len(parts) < 6:
            continue
        p = parts[5].strip()
        if p.startswith("/") and ".so" in p and not p.startswith("/tmp_bt/") and p not in seen:
            seen.add(p)
            libs.append(p)
    return libs


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=None)
    ap.add_argument("--download-libs", action="store_true", help="Also download all im.elf mapped /lib/*.so")
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()

    ts = time.strftime("%Y%m%d_%H%M%S")
    out_dir: Path = args.out or (ROOT / "backup" / f"a7r4_{ts}")
    out_dir.mkdir(parents=True, exist_ok=True)
    print(f"[*] Backup output directory: {out_dir}")

    driver_ctx = None
    try:
        driver_ctx, dev, backend, sh, model = cl.open_service_session(
            model_match="ILCE-7RM4", force=args.force
        )
        cam = SonySenserCamera(dev)

        info: dict[str, object] = {
            "model": model,
            "backed_up_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        }

        shell_probes = [
            ("uname", "uname -a"),
            ("proc_version", "/bin/busybox cat /proc/version 2>/dev/null || true"),
            ("cpuinfo", "/bin/busybox head -n 40 /proc/cpuinfo 2>/dev/null || true"),
            ("mounts", "/bin/busybox cat /proc/mounts 2>/dev/null || true"),
            ("partitions", "/bin/busybox cat /proc/partitions 2>/dev/null || true"),
            ("mtd", "/bin/busybox cat /proc/mtd 2>/dev/null || true"),
            ("df", "/bin/busybox df -k 2>/dev/null || true"),
            ("nflash_dev", "/bin/busybox ls -la /dev/nflash* /dev/mtd* 2>/dev/null || true"),
            ("sys_block", "for d in /sys/block/*; do echo \"$(basename $d) $(cat $d/size 2>/dev/null)\"; done 2>/dev/null || true"),
            ("lib_listing", "/bin/busybox ls -la /lib 2>/dev/null || true"),
        ]
        for key, cmd in shell_probes:
            try:
                info[key] = sh(cmd, timeout=15).strip()
            except Exception as exc:  # noqa: BLE001
                info[key] = f"(error: {exc})"

        print(f"[*] Model: {model!r}")
        print(f"[*] uname: {info.get('uname')}")
        print("[*] /proc/partitions:")
        print(info.get("partitions") or "(empty)")
        print("[*] /dev/nflash*:")
        print(info.get("nflash_dev") or "(none)")

        # Read-only Sony NVRAM / Backup preset data
        backup_meta: dict[str, object] = {}
        for label, fn in (
            ("backup_preset_status.bin", lambda: cam.getBackupPresetDataStatus()),
            ("backup_preset_mem.bin", lambda: cam.getBackupPresetData(True)),
            ("backup_preset_flash.bin", lambda: cam.getBackupPresetData(False)),
            ("backup_id_0x01070bff.bin", lambda: cam.readBackup(0x01070BFF)),
        ):
            try:
                blob = fn()
                p = out_dir / label
                p.write_bytes(blob)
                backup_meta[label] = {
                    "size": len(blob),
                    "sha256": sha256_hex(blob),
                    "hex_preview": blob[:32].hex(),
                }
                print(f"[+] Saved {label} ({len(blob)} bytes, sha256={sha256_hex(blob)[:16]}...)")
            except Exception as exc:  # noqa: BLE001
                backup_meta[label] = {"error": str(exc)}
                print(f"[!] Could not read {label}: {exc}")
        info["nvram_backup"] = backup_meta

        # Save im.elf maps and optionally download mapped shared libraries
        pid = cl.get_verified_im_pid(sh, force=args.force)
        info["im_pid"] = pid
        print(f"[*] im.elf PID = {pid}")
        maps_text = sh(f"cat /proc/{pid}/maps", timeout=20)
        (out_dir / "maps.txt").write_text(maps_text, encoding="utf-8")
        libs = extract_mapped_libs(maps_text)
        info["mapped_libs_count"] = len(libs)
        print(f"[*] Saved maps.txt ({len(libs)} mapped .so files)")

        if args.download_libs:
            lib_dir = out_dir / "lib"
            lib_dir.mkdir(parents=True, exist_ok=True)
            dl_results = []
            for idx, remote_path in enumerate(libs, 1):
                base = remote_path.rsplit("/", 1)[-1]
                dst = lib_dir / base
                try:
                    data = cl.read_camera_file_verified(backend, sh, remote_path)
                    dst.write_bytes(data)
                    h = sha256_hex(data)
                    print(f"    [{idx}/{len(libs)}] {remote_path} ({len(data)} bytes)")
                    dl_results.append({"remote": remote_path, "file": base, "size": len(data), "sha256": h})
                except Exception as exc:  # noqa: BLE001
                    print(f"    [!] Failed {remote_path}: {exc}")
                    dl_results.append({"remote": remote_path, "error": str(exc)})
            info["downloaded_libs"] = dl_results

        (out_dir / "device_info.json").write_text(
            json.dumps(info, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
        print(f"\n[+] Read-only backup complete: {out_dir}")
        return 0
    finally:
        if driver_ctx is not None:
            driver_ctx.__exit__(None, None, None)


if __name__ == "__main__":
    raise SystemExit(main())
