#!/usr/bin/env python3
"""Convert Sony S-Log3 3D .cube LUTs (S-Gamut3.Cine or S-Gamut3) into A7R4 ZPLOOK01 (.zplook)
direct-out JPG & live-preview LUT packs.

Usage:
    python tools/cube_to_zplook.py --cine path/to/SL3SG3C.cube --sg3 path/to/SL3SG3.cube --out my_luts.zplook
"""
from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_lut_pack import (  # noqa: E402
    FLAG_MATRIX_MUL,
    STOCK_GAMMA,
    ZPL_ENTRY,
    encode_cstr,
    to_q10,
    verify_zplook,
)

TARGET_STD = 0
TARGET_SLOG3 = 2
TARGET_SHIFT = 8

SLOG3_KNOTS = [0, 15, 31, 47, 63, 71, 79, 87, 95]
SLOG3_VALS = [84, 336, 412, 489, 646, 724, 770, 803, 803]

M_709_TO_XYZ = np.array([
    [0.41239080, 0.35758434, 0.18048079],
    [0.21263901, 0.71516868, 0.07219232],
    [0.01933082, 0.11919478, 0.95053215],
], dtype=np.float64)

M_SG3C_TO_XYZ = np.array([
    [0.59908392, 0.24892552, 0.10244649],
    [0.21507582, 0.88506850, -0.10014432],
    [-0.03206585, -0.02765839, 1.14878199],
], dtype=np.float64)

M_SG3_TO_XYZ = np.array([
    [0.70648271, 0.12880105, 0.11517216],
    [0.27097967, 0.78660641, -0.05758608],
    [-0.00967785, 0.00460004, 1.09413556],
], dtype=np.float64)

M_709_TO_SG3C = np.linalg.inv(M_SG3C_TO_XYZ) @ M_709_TO_XYZ
M_709_TO_SG3 = np.linalg.inv(M_SG3_TO_XYZ) @ M_709_TO_XYZ


def load_cube(path: Path) -> np.ndarray:
    lines = [l.strip() for l in path.read_text(encoding="utf-8").splitlines()
             if l.strip() and not l.strip().startswith("#")]
    sz = int([l.split()[1] for l in lines if l.startswith("LUT_3D_SIZE")][0])
    vals = np.array([[float(x) for x in l.split()] for l in lines if not l[0].isalpha()], dtype=np.float64)
    return vals.reshape((sz, sz, sz, 3))


def eval_cube_trilinear(lut: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    sz = lut.shape[0]
    c = np.clip(rgb, 0.0, 1.0) * (sz - 1)
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    r0 = np.floor(r).astype(np.int32); r1 = np.minimum(r0 + 1, sz - 1); dr = (r - r0)[..., None]
    g0 = np.floor(g).astype(np.int32); g1 = np.minimum(g0 + 1, sz - 1); dg = (g - g0)[..., None]
    b0 = np.floor(b).astype(np.int32); b1 = np.minimum(b0 + 1, sz - 1); db = (b - b0)[..., None]
    c00 = lut[b0, g0, r0] * (1 - dr) + lut[b0, g0, r1] * dr
    c01 = lut[b0, g1, r0] * (1 - dr) + lut[b0, g1, r1] * dr
    c10 = lut[b1, g0, r0] * (1 - dr) + lut[b1, g0, r1] * dr
    c11 = lut[b1, g1, r0] * (1 - dr) + lut[b1, g1, r1] * dr
    return (c00 * (1 - dg) + c01 * dg) * (1 - db) + (c10 * (1 - dg) + c11 * dg) * db


def slog3_encode(lin: np.ndarray) -> np.ndarray:
    x = np.maximum(lin, 0.0)
    return np.clip(np.where(
        x >= 0.01125000,
        (420.0 + np.log10((x + 0.01) / (0.18 + 0.01)) * 261.5) / 1023.0,
        (x * (171.2102946929 - 95.0) / 0.01125000 + 95.0) / 1023.0,
    ), 0.0, 1.0)


def sony_std_inv_linear(y: np.ndarray) -> np.ndarray:
    v = np.clip(y, 0.0, 1.0)
    base = np.where(v < 0.081, v / 4.5, ((v + 0.099) / 1.099) ** (1.0 / 0.45))
    excess = np.maximum(v - 0.72, 0.0) / 0.28
    return base + (excess ** 2.4) * 2.8


def build_slog3_baseline96() -> list[int]:
    out = []
    for idx in range(96):
        if idx >= 95:
            out.append(SLOG3_VALS[-1])
            continue
        for k in range(1, len(SLOG3_KNOTS)):
            if idx <= SLOG3_KNOTS[k]:
                k0, k1 = SLOG3_KNOTS[k - 1], SLOG3_KNOTS[k]
                v0, v1 = SLOG3_VALS[k - 1], SLOG3_VALS[k]
                out.append(int(round(v0 + (idx - k0) * (v1 - v0) / (k1 - k0))))
                break
    return out


def fit_cube(lut: np.ndarray, gamut_from_709: np.ndarray, mode: str, exp_mult: float = 1.0):
    lin_grid = np.concatenate([np.linspace(0.0, 0.05, 200), np.linspace(0.05, 1.5, 600), np.linspace(1.5, 12.0, 400)])
    sl3_gray = slog3_encode(lin_grid)
    tone_y = np.maximum.accumulate(eval_cube_trilinear(lut, np.stack([sl3_gray] * 3, axis=-1)).mean(axis=-1))

    rng = np.random.default_rng(42)
    lin709 = rng.uniform(0.01, 0.95, size=(3000, 3)) ** 1.6
    lin_sg = np.maximum(lin709 @ gamut_from_709.T, 0.0)
    lin_cam = lin709 if mode == "std" else lin_sg
    rgb_target = eval_cube_trilinear(lut, slog3_encode(lin_sg))
    valid = (rgb_target.min(axis=-1) > 0.03) & (rgb_target.max(axis=-1) < 0.94)
    X, Y_disp = lin_cam[valid], rgb_target[valid]
    Y_lin = np.interp(Y_disp, tone_y, lin_grid)
    sw = np.sqrt(1.0 / (0.12 + X.mean(axis=-1)))[:, None]
    M = np.linalg.lstsq(X * sw, Y_lin * sw, rcond=None)[0].T
    pred = np.interp(np.maximum(X @ M.T, 0.0), lin_grid, tone_y)
    rms = float(np.sqrt(np.mean((pred - Y_disp) ** 2)))

    gamma96, prev = [], 0
    if mode == "std":
        for idx, g_val in enumerate(STOCK_GAMMA):
            if idx >= 80:
                gamma96.append(min(1023, max(prev, gamma96[-1] if gamma96 else 1023)))
                continue
            lin_x = float(sony_std_inv_linear(np.array([g_val / 1023.0]))[0]) * exp_mult
            sl3_v = float(slog3_encode(np.array([lin_x]))[0])
            y10 = max(prev, min(1023, int(round(float(eval_cube_trilinear(lut, np.array([sl3_v] * 3)).mean()) * 1023.0))))
            gamma96.append(y10); prev = y10
    else:
        for s10 in build_slog3_baseline96():
            sl3_v = s10 / 1023.0
            y10 = max(prev, min(1023, int(round(float(eval_cube_trilinear(lut, np.array([sl3_v] * 3)).mean()) * 1023.0))))
            gamma96.append(y10); prev = y10
    return to_q10(M.flatten().tolist()), gamma96, rms


def build_entry(look_id: str, display_name: str, matrix_q10: list[int], gamma10: list[int], target: int) -> bytes:
    buf = bytearray(ZPL_ENTRY)
    buf[0:32] = encode_cstr(look_id, 32)
    buf[32:96] = encode_cstr(display_name, 64)
    flags = FLAG_MATRIX_MUL | ((target & 7) << TARGET_SHIFT)
    struct.pack_into("<II", buf, 112, 5, flags)
    struct.pack_into("<9h", buf, 120, *matrix_q10)
    struct.pack_into("<96I", buf, 2196, *[min(1023, max(0, v)) << 6 for v in gamma10])
    struct.pack_into("<I", buf, ZPL_ENTRY - 4, zlib.crc32(buf[: ZPL_ENTRY - 4]) & 0xFFFFFFFF)
    return bytes(buf)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cine", type=Path, default=None, help="S-Log3/S-Gamut3.Cine .cube file")
    ap.add_argument("--sg3", type=Path, default=None, help="S-Log3/S-Gamut3 .cube file")
    ap.add_argument("--name", default="Custom709", help="Short prefix name for looks")
    ap.add_argument("--out", type=Path, required=True, help="Output .zplook path")
    args = ap.parse_args()

    entries = []
    if args.cine:
        lut = load_cube(args.cine)
        for suf, label, mode, tf, em in [
            ("cine_std", f"{args.name} Cine 日常", "std", TARGET_STD, 1.0),
            ("cine_low", f"{args.name} Cine 暗调", "std", TARGET_STD, 0.78),
            ("cine_pp8", f"{args.name} Cine PP8", "slog3", TARGET_SLOG3, 1.0),
        ]:
            m, g, rms = fit_cube(lut, M_709_TO_SG3C, mode, em)
            entries.append(build_entry(f"cube_{suf}", label, m, g, tf))
            print(f"[+] {label:24s} RMS={rms*100:.2f}%")
    if args.sg3:
        lut = load_cube(args.sg3)
        for suf, label, mode, tf, em in [
            ("sg3_std", f"{args.name} SG3 日常", "std", TARGET_STD, 1.0),
            ("sg3_low", f"{args.name} SG3 暗调", "std", TARGET_STD, 0.78),
            ("sg3_pp9", f"{args.name} SG3 PP9", "slog3", TARGET_SLOG3, 1.0),
        ]:
            m, g, rms = fit_cube(lut, M_709_TO_SG3, mode, em)
            entries.append(build_entry(f"cube_{suf}", label, m, g, tf))
            print(f"[+] {label:24s} RMS={rms*100:.2f}%")
    if not entries:
        ap.error("Provide at least one of --cine or --sg3")

    header = struct.pack("<8sIIII", b"ZPLOOK01", 1, len(entries), ZPL_ENTRY, 0)
    payload = header + b"".join(entries)
    blob = payload + struct.pack("<I", zlib.crc32(payload) & 0xFFFFFFFF)
    cnt, names = verify_zplook(blob)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)
    print(f"[+] Saved & verified {args.out} ({cnt} looks, {len(blob)} bytes): {names}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
