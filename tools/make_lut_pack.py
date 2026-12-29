#!/usr/bin/env python3
"""Generate verified ZPLOOK01 (.zplook) film simulation & color LUT packs
for Sony A7R4-Addon (/LUT/ and /tmp_bt/a7r4_looks.zplook).

Exact binary format verified against addon/src/modules/a7r4_lut.c:
  Header (24 bytes):
    [0..8]   "ZPLOOK01"
    [8..12]  version = 1 (uint32 LE)
    [12..16] count (uint32 LE, 1..64)
    [16..20] entry_size = 2604 (uint32 LE)
    [20..24] reserved = 0 (uint32 LE)
  Each Entry (2604 bytes):
    [0..32]     look_id (UTF-8, NUL-padded, all trailing bytes 0)
    [32..96]    display_name (UTF-8, NUL-padded, <=31 bytes shown on camera)
    [96..112]   reserved (16 zero bytes)
    [112..116]  mask (uint32 LE: bit0=matrix, bit1=coef, bit2=gamma, bit3=grid)
    [116..120]  flags (uint32 LE: bit1 = A7R4_LUT_FLAG_MATRIX_MUL = 2)
    [120..138]  matrix[9] (9 x int16 LE, Q10 where 1024 = 1.0)
    [138..156]  reserved (18 zero bytes)
    [156..172]  coef[8] (8 x int16 LE)
    [172..192]  reserved (20 zero bytes)
    [192..1812] grid1620[405] (405 x uint32 LE)
    [1812..2196] reserved (384 zero bytes)
    [2196..2580] gamma96[96] (96 x uint32 LE, y16 = y10 << 6)
    [2580..2600] reserved (20 zero bytes)
    [2600..2604] entry_crc32 (IEEE CRC32 of bytes [0..2600])
  Trailer (4 bytes):
    file_crc32 (IEEE CRC32 of entire file before trailer)
"""
from __future__ import annotations

import math
import struct
import zlib
from pathlib import Path

STOCK_GAMMA = [
    15, 30, 47, 63, 80, 97, 113, 129, 145, 160, 174, 188,
    201, 214, 226, 239, 250, 262, 273, 285, 296, 307, 318, 329,
    340, 351, 361, 372, 383, 393, 403, 413, 431, 448, 464, 479,
    493, 506, 518, 531, 542, 554, 565, 577, 588, 599, 609, 620,
    640, 658, 675, 691, 706, 720, 734, 746, 758, 769, 779, 788,
    797, 806, 814, 821, 850, 877, 898, 914, 929, 942, 953, 961,
    972, 982, 989, 996, 1003, 1009, 1016, 1023, 1023, 1023, 1023, 1023,
    1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023,
]

ZPL_HEADER = 24
ZPL_ENTRY = 2604
FLAG_MATRIX_MUL = 1 << 1


def make_gamma(
    contrast: float = 0.0,   # -1.0 .. +1.0 (S-curve strength)
    mid_lift: float = 0.0,   # -0.15 .. +0.15 (midtone gamma lift)
    fade: float = 0.0,       # 0.0 .. 0.12 (black floor lift)
    hl_roll: float = 0.0,    # 0.0 .. 0.12 (highlight compression/rolloff)
    sh_crush: float = 0.0,   # -0.12 .. +0.12 (negative lifts shadows, positive crushes)
) -> list[int]:
    """Generate a monotonic 96-point 10-bit gamma table anchored to STOCK_GAMMA."""
    out: list[int] = []
    prev = 0
    for idx, g in enumerate(STOCK_GAMMA):
        if idx >= 80:
            out.append(1023)
            continue
        x = g / 1023.0
        # Midtone lift (power curve)
        y = x ** (1.0 - mid_lift * 1.4)
        # Smooth S-curve contrast around pivot 0.48
        s = math.sin(math.pi * 2.0 * (y - 0.5)) * (-0.085 * contrast)
        y += s
        # Shadow adjustment (concentrated in 0..0.45)
        if y < 0.5:
            w = math.sin(math.pi * (y / 0.5))
            y -= sh_crush * 0.45 * w
        # Highlight rolloff (concentrated in 0.55..1.0)
        if y > 0.55 and hl_roll > 0.0:
            t = (y - 0.55) / 0.45
            y -= hl_roll * (t * t) * 0.35
        # Film matte black floor lift
        y = fade + y * (1.0 - fade)
        val = max(0, min(1023, int(round(y * 1023.0))))
        if val < prev:
            val = prev
        out.append(val)
        prev = val
    return out


def mat_mul(a: list[float], b: list[float]) -> list[float]:
    res = [0.0] * 9
    for r in range(3):
        for c in range(3):
            res[r * 3 + c] = sum(a[r * 3 + k] * b[k * 3 + c] for k in range(3))
    return res


def mat_sat(s: float) -> list[float]:
    wr, wg, wb = 0.299, 0.587, 0.114
    return [
        wr * (1 - s) + s, wg * (1 - s),     wb * (1 - s),
        wr * (1 - s),     wg * (1 - s) + s, wb * (1 - s),
        wr * (1 - s),     wg * (1 - s),     wb * (1 - s) + s,
    ]


def mat_wb(r_gain: float = 1.0, g_gain: float = 1.0, b_gain: float = 1.0) -> list[float]:
    return [
        r_gain, 0.0, 0.0,
        0.0, g_gain, 0.0,
        0.0, 0.0, b_gain,
    ]


def to_q10(m: list[float]) -> list[int]:
    return [max(-4096, min(4096, int(round(v * 1024.0)))) for v in m]


def encode_cstr(text: str, cap: int) -> bytes:
    raw = text.encode("utf-8")
    if not raw or len(raw) >= cap:
        raise ValueError(f"Text {text!r} UTF-8 length {len(raw)} out of range 1..{cap - 1}")
    return raw + b"\x00" * (cap - len(raw))


def build_entry(look_id: str, display_name: str, matrix_q10: list[int], gamma10: list[int]) -> bytes:
    if len(display_name.encode("utf-8")) > 31:
        raise ValueError(f"Display name {display_name!r} exceeds 31 UTF-8 bytes")
    if len(matrix_q10) != 9 or len(gamma10) != 96:
        raise ValueError("Invalid matrix/gamma length")

    buf = bytearray(ZPL_ENTRY)
    buf[0:32] = encode_cstr(look_id, 32)
    buf[32:96] = encode_cstr(display_name, 64)
    # mask = 5 (matrix | gamma), flags = FLAG_MATRIX_MUL (relative matrix)
    struct.pack_into("<II", buf, 112, 5, FLAG_MATRIX_MUL)
    struct.pack_into("<9h", buf, 120, *matrix_q10)
    # coef[8] = 0, grid1620[405] = 0
    gamma16 = [min(1023, max(0, v)) << 6 for v in gamma10]
    struct.pack_into("<96I", buf, 2196, *gamma16)
    crc = zlib.crc32(buf[: ZPL_ENTRY - 4]) & 0xFFFFFFFF
    struct.pack_into("<I", buf, ZPL_ENTRY - 4, crc)
    return bytes(buf)


def build_zplook(entries: list[tuple[str, str, list[int], list[int]]]) -> bytes:
    header = struct.pack("<8sIIII", b"ZPLOOK01", 1, len(entries), ZPL_ENTRY, 0)
    body = b"".join(build_entry(*e) for e in entries)
    payload = header + body
    digest = zlib.crc32(payload) & 0xFFFFFFFF
    return payload + struct.pack("<I", digest)


def verify_zplook(data: bytes) -> tuple[int, list[str]]:
    """Strict Python replica of parse_and_validate_bundle() in a7r4_lut.c."""
    assert data[:8] == b"ZPLOOK01", "bad magic"
    ver, count, esz, _ = struct.unpack_from("<IIII", data, 8)
    assert ver == 1 and esz == ZPL_ENTRY and 1 <= count <= 64
    assert len(data) == ZPL_HEADER + count * ZPL_ENTRY + 4
    want_crc = struct.unpack_from("<I", data, len(data) - 4)[0]
    assert (zlib.crc32(data[:-4]) & 0xFFFFFFFF) == want_crc, "bad file crc"

    names: list[str] = []
    for i in range(count):
        e = data[ZPL_HEADER + i * ZPL_ENTRY : ZPL_HEADER + (i + 1) * ZPL_ENTRY]
        ecrc = struct.unpack_from("<I", e, ZPL_ENTRY - 4)[0]
        assert (zlib.crc32(e[:-4]) & 0xFFFFFFFF) == ecrc, f"bad entry {i} crc"
        lid = e[:32].split(b"\x00", 1)[0].decode("utf-8")
        dname = e[32:96].split(b"\x00", 1)[0].decode("utf-8")
        assert e[len(lid.encode()) : 32] == b"\x00" * (32 - len(lid.encode()))
        assert e[32 + len(dname.encode()) : 96] == b"\x00" * (64 - len(dname.encode()))
        mask, flags = struct.unpack_from("<II", e, 112)
        assert mask != 0
        mat = struct.unpack_from("<9h", e, 120)
        assert all(-4096 <= v <= 4096 for v in mat)
        g16 = struct.unpack_from("<96I", e, 2196)
        prev = 0
        for v in g16:
            y10 = min(1023, (v + 32) >> 6)
            assert y10 >= prev, f"non-monotonic gamma in {lid}"
            prev = y10
        names.append(dname)
    return count, names


def create_film_sim_pack() -> list[tuple[str, str, list[int], list[int]]]:
    entries = []

    def add(lid, name, mat_f, **gkw):
        entries.append((lid, name, to_q10(mat_f), make_gamma(**gkw)))

    # 1. Classic Negative (NC) — vintage cyan-green shadows, warm brownish reds, film matte
    nc = mat_mul(mat_wb(1.03, 0.99, 0.95), [
        0.96, 0.08, -0.04,
        -0.04, 1.02, 0.04,
        -0.02, 0.09, 0.92,
    ])
    add("fuji_nc", "NC 经典负片", mat_mul(nc, mat_sat(0.92)),
        contrast=0.45, mid_lift=-0.02, fade=0.035, hl_roll=0.07, sh_crush=0.03)

    # 2. Classic Chrome (CC) — muted documentary, soft reds, cool deep blues
    cc = mat_mul(mat_wb(0.99, 1.00, 1.02), [
        0.92, 0.07, 0.01,
        0.02, 0.98, 0.00,
        0.01, 0.05, 0.95,
    ])
    add("fuji_cc", "CC 经典正片", mat_mul(cc, mat_sat(0.78)),
        contrast=0.35, mid_lift=-0.03, fade=0.02, hl_roll=0.06, sh_crush=0.04)

    # 3. Nostalgic Neg (NN) — amber warm highlights, rich skin tones
    nn = mat_mul(mat_wb(1.07, 1.01, 0.89), [
        1.02, 0.04, -0.04,
        0.02, 0.99, -0.01,
        -0.01, 0.04, 0.95,
    ])
    add("fuji_nn", "NN 怀旧负片", mat_mul(nn, mat_sat(0.96)),
        contrast=0.20, mid_lift=0.04, fade=0.03, hl_roll=0.09, sh_crush=-0.03)

    # 4. Fuji Pro 400H — airy Japanese cyan-mint freshness, lifted pastel shadows
    p400h = mat_mul(mat_wb(0.97, 1.03, 1.02), [
        0.96, 0.05, -0.01,
        -0.02, 1.03, 0.01,
        0.00, 0.06, 0.96,
    ])
    add("fuji_pro400h", "Pro400H 清新日系", mat_mul(p400h, mat_sat(0.90)),
        contrast=-0.20, mid_lift=0.09, fade=0.04, hl_roll=0.05, sh_crush=-0.06)

    # 5. Kodak Portra 400 — creamy warm skin tones, soft highlights
    portra = mat_mul(mat_wb(1.05, 1.01, 0.93), [
        1.01, 0.03, -0.03,
        0.01, 1.00, -0.01,
        0.00, 0.03, 0.96,
    ])
    add("kodak_portra400", "Portra400 人像", mat_mul(portra, mat_sat(0.93)),
        contrast=-0.10, mid_lift=0.06, fade=0.025, hl_roll=0.09, sh_crush=-0.05)

    # 6. Kodak Gold 200 — golden sunlight warmth, nostalgic yellow-red glow
    gold = mat_mul(mat_wb(1.09, 1.02, 0.86), [
        1.03, 0.05, -0.06,
        0.02, 1.00, -0.02,
        -0.02, 0.04, 0.96,
    ])
    add("kodak_gold200", "Gold200 暖阳胶卷", mat_mul(gold, mat_sat(1.08)),
        contrast=0.25, mid_lift=0.03, fade=0.025, hl_roll=0.07)

    # 7. Kodak Ektar 100 — vibrant crisp travel/landscape film
    ektar = mat_mul(mat_wb(1.03, 1.00, 0.99), [
        1.08, -0.05, -0.02,
        -0.03, 1.05, -0.02,
        -0.02, -0.03, 1.06,
    ])
    add("kodak_ektar100", "Ektar100 鲜艳风光", mat_mul(ektar, mat_sat(1.16)),
        contrast=0.45, mid_lift=0.00, fade=0.0, hl_roll=0.04, sh_crush=0.03)

    # 8. Fujichrome Velvia — punchy rich slide film for sunsets & nature
    velvia = mat_mul(mat_wb(1.02, 1.01, 1.02), [
        1.10, -0.06, -0.04,
        -0.04, 1.09, -0.05,
        -0.03, -0.05, 1.09,
    ])
    add("fuji_velvia", "Velvia 浓郁反转", mat_mul(velvia, mat_sat(1.25)),
        contrast=0.60, mid_lift=-0.02, fade=0.0, hl_roll=0.03, sh_crush=0.05)

    # 9. CineStill 800T — tungsten cyan-blue night city vibe
    c800t = mat_mul(mat_wb(0.92, 1.00, 1.12), [
        1.04, -0.02, -0.03,
        -0.03, 1.01, 0.04,
        -0.03, 0.05, 1.01,
    ])
    add("cinestill_800t", "CineStill800T 夜景", mat_mul(c800t, mat_sat(1.04)),
        contrast=0.35, mid_lift=0.01, fade=0.03, hl_roll=0.05, sh_crush=-0.02)

    # 10. Cinematic Teal & Orange — film blockbusters
    to_mat = mat_mul(mat_wb(1.04, 0.99, 0.97), [
        1.07, 0.02, -0.09,
        -0.02, 1.00, 0.03,
        -0.07, 0.08, 1.00,
    ])
    add("cine_teal_orange", "电影青橙调色", mat_mul(to_mat, mat_sat(1.06)),
        contrast=0.50, mid_lift=-0.02, fade=0.03, hl_roll=0.08, sh_crush=0.04)

    # 11. Ricoh Positive Film — punchy deep street positive
    ricoh = mat_mul(mat_wb(1.01, 1.00, 0.98), [
        1.05, -0.03, -0.02,
        -0.02, 1.04, -0.01,
        -0.02, 0.02, 1.02,
    ])
    add("ricoh_pos", "理光正片街拍", mat_mul(ricoh, mat_sat(1.12)),
        contrast=0.65, mid_lift=-0.04, fade=0.015, hl_roll=0.04, sh_crush=0.07)

    # 12. Leica Natural Rich — deep micro-contrast, rich reds & greens
    leica = mat_mul(mat_wb(1.02, 1.00, 0.98), [
        1.04, -0.02, -0.01,
        -0.01, 1.02, -0.01,
        -0.02, 0.01, 1.01,
    ])
    add("leica_rich", "徕卡德味通透", mat_mul(leica, mat_sat(1.02)),
        contrast=0.40, mid_lift=-0.03, fade=0.005, hl_roll=0.06, sh_crush=0.05)

    # 13. Fujifilm Acros B&W — smooth neutral monochrome
    acros = [
        0.299, 0.587, 0.114,
        0.299, 0.587, 0.114,
        0.299, 0.587, 0.114,
    ]
    add("fuji_acros_mono", "Acros 细腻黑白", acros,
        contrast=0.45, mid_lift=0.00, fade=0.01, hl_roll=0.05, sh_crush=0.04)

    # 14. Kodak Tri-X 400 — punchy high-contrast street monochrome (yellow-orange filter)
    trix = [
        0.380, 0.540, 0.080,
        0.380, 0.540, 0.080,
        0.380, 0.540, 0.080,
    ]
    add("kodak_trix_bw", "TriX400 高反差黑白", trix,
        contrast=0.80, mid_lift=-0.04, fade=0.02, hl_roll=0.04, sh_crush=0.08)

    # 15. Leica Monochrom — dramatic red-orange filter B&W (dark sky, bright skin)
    lmono = [
        0.460, 0.460, 0.080,
        0.460, 0.460, 0.080,
        0.460, 0.460, 0.080,
    ]
    add("leica_mono", "徕卡 M 单色", lmono,
        contrast=0.60, mid_lift=-0.02, fade=0.0, hl_roll=0.06, sh_crush=0.06)

    # 16. Warm Sepia — classic warm-brown vintage monochrome
    sepia = [
        0.393, 0.769, 0.189,
        0.349, 0.686, 0.168,
        0.272, 0.534, 0.131,
    ]
    # Normalize each row so highlights don't clip excessively while keeping warm sepia tint
    sepia_norm = [
        0.393 / 1.25, 0.769 / 1.25, 0.189 / 1.25,
        0.349 / 1.25, 0.686 / 1.25, 0.168 / 1.25,
        0.272 / 1.25, 0.534 / 1.25, 0.131 / 1.25,
    ]
    add("vintage_sepia", "复古棕褐单色", sepia_norm,
        contrast=0.30, mid_lift=0.02, fade=0.04, hl_roll=0.07)

    return entries


def create_daily_pack() -> list[tuple[str, str, list[int], list[int]]]:
    entries = []

    def add(lid, name, mat_f, **gkw):
        entries.append((lid, name, to_q10(mat_f), make_gamma(**gkw)))

    add("daily_portrait", "自然透亮人像", mat_mul(mat_wb(1.03, 1.01, 0.96), mat_sat(0.95)),
        contrast=-0.08, mid_lift=0.06, fade=0.015, hl_roll=0.07, sh_crush=-0.04)
    add("daily_jp_air", "清甜日系空气感", mat_mul(mat_wb(0.98, 1.02, 1.04), mat_sat(0.88)),
        contrast=-0.22, mid_lift=0.11, fade=0.035, hl_roll=0.05, sh_crush=-0.07)
    add("daily_forest", "森系青绿胶片", mat_mul(mat_wb(0.96, 1.04, 0.98), mat_sat(0.94)),
        contrast=0.25, mid_lift=-0.01, fade=0.025, hl_roll=0.06, sh_crush=0.02)
    add("daily_golden", "日落暖金时刻", mat_mul(mat_wb(1.10, 1.01, 0.85), mat_sat(1.06)),
        contrast=0.20, mid_lift=0.03, fade=0.02, hl_roll=0.08)
    add("daily_rainy", "蓝调阴雨情绪", mat_mul(mat_wb(0.93, 0.99, 1.09), mat_sat(0.84)),
        contrast=0.35, mid_lift=-0.04, fade=0.03, hl_roll=0.05, sh_crush=0.04)
    add("daily_matte", "轻复古微褪色", mat_mul(mat_wb(1.03, 1.00, 0.95), mat_sat(0.88)),
        contrast=0.15, mid_lift=0.02, fade=0.055, hl_roll=0.08, sh_crush=-0.02)
    add("daily_lowsat", "高级低饱和灰调", mat_mul(mat_wb(0.99, 1.00, 1.01), mat_sat(0.68)),
        contrast=0.25, mid_lift=-0.01, fade=0.02, hl_roll=0.06)
    add("daily_scenic", "通透高反差风光", mat_mul(mat_wb(1.01, 1.00, 1.02), mat_sat(1.14)),
        contrast=0.50, mid_lift=0.00, fade=0.0, hl_roll=0.04, sh_crush=0.04)

    return entries


def main() -> int:
    out_dir = Path(__file__).resolve().parent.parent / "sd_pack" / "LUT"
    out_dir.mkdir(parents=True, exist_ok=True)

    packs = [
        ("FilmSim_Pack.zplook", create_film_sim_pack()),
        ("Daily_Light_Pack.zplook", create_daily_pack()),
    ]
    for fname, entries in packs:
        blob = build_zplook(entries)
        count, names = verify_zplook(blob)
        dst = out_dir / fname
        dst.write_bytes(blob)
        print(f"[+] Generated & verified {dst.name}: {count} looks, {len(blob)} bytes")
        print("    " + " / ".join(names))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
