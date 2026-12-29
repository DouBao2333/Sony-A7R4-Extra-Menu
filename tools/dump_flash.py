#!/usr/bin/env python3
"""Read-only dump of all Sony ILCE-7RM4 /dev/nflasha* partitions over USB Service Mode.

Streams each partition directly to disk via Senser FileControl readFile (zero writes to camera Flash),
verifies exact byte length against /proc/partitions, and records SHA-256 & MD5 checksums.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TOOLKIT_TOOLS = ROOT / "toolkit" / "tools"
if str(TOOLKIT_TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLKIT_TOOLS))

import camera_link as cl  # noqa: E402


PARTITIONS_ORDER = [
    "nflashaB0",
    "nflashaB1",
    "nflasha1",
    "nflasha2",
    "nflasha3",
    "nflasha4",
    "nflasha5",
    "nflasha6",
    "nflasha7",
    "nflasha10",
    "nflasha12",
    "nflasha13",
    "nflasha15",
    "nflasha16",
    "nflasha17",
    "nflasha18",
    "nflasha23",
    "nflasha11",
]


def parse_partitions(text: str) -> dict[str, int]:
    res: dict[str, int] = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[2].isdigit():
            res[parts[3]] = int(parts[2]) * 1024
    return res


def hash_file(path: Path) -> tuple[str, str]:
    sha = hashlib.sha256()
    md5 = hashlib.md5()
    with path.open("rb") as f:
        while True:
            b = f.read(1024 * 1024)
            if not b:
                break
            sha.update(b)
            md5.update(b)
    return sha.hexdigest(), md5.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--skip-log", action="store_true", help="Skip nflasha11 (/log, 500MB)")
    args = ap.parse_args()

    out_dir: Path = args.out
    out_dir.mkdir(parents=True, exist_ok=True)

    driver_ctx = None
    try:
        driver_ctx, dev, backend, sh, model = cl.open_service_session(force=True)
        sh("echo -n 'keepalive' > /sys/power/wake_lock 2>/dev/null || true")
        part_text = sh("/bin/busybox cat /proc/partitions")
        sizes = parse_partitions(part_text)

        targets = [p for p in PARTITIONS_ORDER if p in sizes]
        for p in sorted(sizes):
            if p.startswith("nflasha") and p != "nflasha" and p not in targets:
                targets.append(p)
        if args.skip_log:
            targets = [p for p in targets if p != "nflasha11"]

        total_bytes = sum(sizes[p] for p in targets)
        print(f"[*] Dumping {len(targets)} partitions ({total_bytes / (1024 * 1024):.1f} MB) -> {out_dir}")

        manifest = []
        done_bytes = 0
        t0_all = time.monotonic()

        for idx, name in enumerate(targets, 1):
            expected = sizes[name]
            dst = out_dir / f"{name}.img"
            remote = f"/dev/{name}"
            t0 = time.monotonic()
            print(f"[{idx:02d}/{len(targets):02d}] Reading {remote} ({expected / (1024 * 1024):.2f} MB) ...", flush=True)
            with dst.open("wb") as f:
                backend.readFile(remote, f)
            actual = dst.stat().st_size
            dt = max(time.monotonic() - t0, 0.001)
            sha256, md5 = hash_file(dst)
            done_bytes += actual
            speed = (actual / (1024 * 1024)) / dt
            size_ok = (actual == expected)
            # Verify MD5 on camera for partitions <= 64MB (fast) or key RO partitions
            cam_md5 = None
            md5_match = None
            if expected <= 64 * 1024 * 1024 or name in ("nflasha15",):
                try:
                    out_md5 = sh(f"/bin/busybox md5sum {remote}", timeout=60)
                    m = re.search(r"([0-9a-f]{32})", out_md5)
                    if m:
                        cam_md5 = m.group(1)
                        md5_match = (cam_md5 == md5)
                except Exception:
                    pass
            status = "OK" if size_ok and (md5_match is not False) else "WARN"
            print(
                f"        -> {actual} bytes ({speed:.2f} MB/s) size_ok={size_ok} md5_match={md5_match} [{status}]",
                flush=True,
            )
            manifest.append({
                "partition": name,
                "remote": remote,
                "expected_bytes": expected,
                "actual_bytes": actual,
                "size_ok": size_ok,
                "sha256": sha256,
                "md5": md5,
                "camera_md5": cam_md5,
                "md5_match": md5_match,
                "seconds": round(dt, 2),
            })

        elapsed = time.monotonic() - t0_all
        summary = {
            "completed_at": time.strftime("%Y-%m-%d %H:%M:%S"),
            "total_partitions": len(manifest),
            "total_bytes": done_bytes,
            "elapsed_seconds": round(elapsed, 1),
            "partitions": manifest,
        }
        (out_dir / "manifest.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(f"\n[+] Flash partition backup complete: {done_bytes / (1024 * 1024):.1f} MB in {elapsed:.1f}s")
        print(f"[+] Manifest saved to: {out_dir / 'manifest.json'}")
        return 0
    finally:
        if driver_ctx is not None:
            driver_ctx.__exit__(None, None, None)


if __name__ == "__main__":
    raise SystemExit(main())
