#!/usr/bin/env python3
"""Recalibrate bird-class final-layer biases for Sony A7R4 INT8 AI (.a7ai).

Each .a7ai uses q = (acc * mult + (1<<23)) >> 24 and softmax exp(-diff / 16.0),
so 1.0 logit unit == 16 integer q-steps == 16 * (1<<24) / mult bias units.

Usage:
  python tools/tune_bird_models.py --in input.a7ai --out output.a7ai --delta 0,0.85,0,0,0 --name "Label"
"""
from __future__ import annotations

import argparse
import struct
import zlib
from pathlib import Path

HEADER_SZ = 176
DESC_SZ = 20


def verify_a7ai(data: bytes) -> dict:
    magic, ver, total, crc, iw, ih, ic, nc, nl, flags = struct.unpack_from("<IIIIHHBBBB", data, 0)
    assert magic == 0x49413741, f"bad magic {magic:#x}"
    assert total == len(data), f"size mismatch {total} != {len(data)}"
    calc_crc = zlib.crc32(data[HEADER_SZ:]) & 0xFFFFFFFF
    assert calc_crc == crc, f"CRC mismatch {calc_crc:#x} != {crc:#x}"
    mname = data[24:48].split(b"\0", 1)[0].decode("utf-8", "replace")
    cnames = [data[48 + i * 16 : 48 + (i + 1) * 16].split(b"\0", 1)[0].decode("utf-8", "replace") for i in range(nc)]
    last_off = HEADER_SZ + (nl - 1) * DESC_SZ
    op, st, relu, ext, li, lo, woff, boff, moff = struct.unpack_from("<BBBBHHIII", data, last_off)
    assert op == 3 and lo == nc, f"unexpected head layer op={op} lo={lo} nc={nc}"
    pay = HEADER_SZ + nl * DESC_SZ
    biases = list(struct.unpack_from(f"<{lo}i", data, pay + boff))
    mults = list(struct.unpack_from(f"<{lo}i", data, pay + moff))
    return {
        "ver": ver,
        "iw": iw,
        "ih": ih,
        "nc": nc,
        "nl": nl,
        "name": mname,
        "classes": cnames,
        "bias_abs_off": pay + boff,
        "biases": biases,
        "mults": mults,
    }


def patch_a7ai(src: Path, dst: Path, delta_logits: list[float], new_name: str | None = None) -> None:
    buf = bytearray(src.read_bytes())
    info = verify_a7ai(bytes(buf))
    assert len(delta_logits) == info["nc"], f"{src.name}: expected {info['nc']} deltas, got {len(delta_logits)}"

    boff = info["bias_abs_off"]
    for i, dl in enumerate(delta_logits):
        if dl == 0.0:
            continue
        m = info["mults"][i]
        d_bias = int(round(dl * 16.0 * (1 << 24) / m))
        new_b = info["biases"][i] + d_bias
        assert -2147483648 <= new_b <= 2147483647
        struct.pack_into("<i", buf, boff + i * 4, new_b)

    if new_name is not None:
        raw_name = new_name.encode("utf-8")
        assert len(raw_name) <= 23, f"model name too long: {new_name}"
        buf[24:48] = raw_name + b"\x00" * (24 - len(raw_name))

    new_crc = zlib.crc32(bytes(buf[HEADER_SZ:])) & 0xFFFFFFFF
    struct.pack_into("<I", buf, 12, new_crc)
    dst.write_bytes(bytes(buf))
    verify_a7ai(dst.read_bytes())


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="src", type=Path, required=True)
    ap.add_argument("--out", dest="dst", type=Path, required=True)
    ap.add_argument("--delta", type=str, required=True, help="Comma-separated per-class logit deltas")
    ap.add_argument("--name", type=str, default=None, help="Optional UTF-8 display name (<=23B)")
    args = ap.parse_args()
    deltas = [float(x.strip()) for x in args.delta.split(",")]
    patch_a7ai(args.src, args.dst, deltas, args.name)
    print(f"[+] Patched & CRC-verified {args.dst}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
