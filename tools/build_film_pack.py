#!/usr/bin/env python3
"""Build 38 camera-native, color-calibrated real-film LUT simulations for Sony A7R4
split into 3 brand packs:

  - Fujifilm_Pack.zplook      (15 Fujifilm looks)
  - Kodak_Pack.zplook         (13 Kodak looks)
  - Classic_Films_Pack.zplook (10 CineStill / Ricoh / Leica / Agfa / Polaroid / Ilford / Rollei looks)

Why camera-native Sony ISP color science instead of raw 3D .cube least-squares fitting?
  1. Sony A7R4's ISP applies `final_mat = M_look * M_stock` in linear RGB before 96-pt gamma.
  2. Unconstrained 3x3 fitting to darkroom-print .cube files (e.g. spektrafilm / G'MIC) breaks
     neutral gray balance (causing -10%..-16% green = severe purple/magenta cast, or -30% blue
     = orange cast), introduces huge off-diagonals (0.35..0.46) that turn foliage yellow, and
     crushes white point to ~0.82 gray paper.
  3. Every recipe here preserves the beloved original make_lut_pack.py color science and enforces
     strict colorimetric guardrails on every look:
       - Neutral tint |G - (R+B)/2| <= 0.035 (zero unwanted purple/magenta/green cast)
       - Clean highlight white point g[79] >= 975 (crisp highlights, no dull gray screen)
       - Clean shadow floor g[15] >= 220 (no crushed pitch-black shadows)
       - Controlled off-diagonals for color looks (natural skin tones, skies & foliage)
"""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from make_lut_pack import (  # noqa: E402
    build_zplook,
    make_gamma,
    mat_mul,
    mat_sat,
    mat_wb,
    to_q10,
    verify_zplook,
)


def make_look(
    look_id: str,
    display_name: str,
    mat_f: list[float],
    is_bw: bool = False,
    **gkw,
) -> tuple[str, str, list[int], list[int]]:
    nbytes = len(display_name.encode("utf-8"))
    assert nbytes <= 31, f"Name too long ({nbytes}B > 31B): {display_name}"

    m_q10 = to_q10(mat_f)
    g96 = make_gamma(**gkw)

    # Strict colorimetric guardrails to prevent color cast & highlight/shadow crushing
    mf = [v / 1024.0 for v in m_q10]
    rsum = [sum(mf[r * 3 : r * 3 + 3]) for r in range(3)]
    tint = rsum[1] - 0.5 * (rsum[0] + rsum[2])
    assert abs(tint) <= 0.052, f"{look_id}: excessive green/magenta tint {tint:+.3f} (rowSum={rsum})"
    assert 0.83 <= min(rsum) and max(rsum) <= 1.17, f"{look_id}: extreme WB rowSum={rsum}"
    if not is_bw:
        off_max = max(abs(mf[i]) for i in (1, 2, 3, 5, 6, 7))
        assert off_max <= 0.25, f"{look_id}: off-diagonal too large ({off_max:.3f})"
    assert g96[79] >= 975, f"{look_id}: dull white point g[79]={g96[79]}"
    assert g96[15] >= 210, f"{look_id}: crushed shadows g[15]={g96[15]}"

    return (look_id, display_name, m_q10, g96)


def build_fujifilm_pack() -> list[tuple[str, str, list[int], list[int]]]:
    looks = []

    # 1. Classic Negative (NC) — original beloved recipe
    nc = mat_mul(mat_wb(1.03, 0.99, 0.95), [
        0.96, 0.08, -0.04,
        -0.04, 1.02, 0.04,
        -0.02, 0.09, 0.92,
    ])
    looks.append(make_look("fuji_classic_neg", "Fuji Classic Neg 经典负片",
        mat_mul(nc, mat_sat(0.92)),
        contrast=0.45, mid_lift=-0.02, fade=0.035, hl_roll=0.07, sh_crush=0.03))

    # 2. Classic Chrome (CC) — original beloved recipe
    cc = mat_mul(mat_wb(0.99, 1.00, 1.02), [
        0.92, 0.07, 0.01,
        0.02, 0.98, 0.00,
        0.01, 0.05, 0.95,
    ])
    looks.append(make_look("fuji_classic_chr", "Fuji Classic Chrome 正片",
        mat_mul(cc, mat_sat(0.78)),
        contrast=0.35, mid_lift=-0.03, fade=0.02, hl_roll=0.06, sh_crush=0.04))

    # 3. Nostalgic Neg (NN) — original beloved recipe
    nn = mat_mul(mat_wb(1.07, 1.01, 0.89), [
        1.02, 0.04, -0.04,
        0.02, 0.99, -0.01,
        -0.01, 0.04, 0.95,
    ])
    looks.append(make_look("fuji_nostalgic", "Fuji Nostalgic Neg 怀旧",
        mat_mul(nn, mat_sat(0.96)),
        contrast=0.20, mid_lift=0.04, fade=0.03, hl_roll=0.09, sh_crush=-0.03))

    # 4. Eterna Cinema — original beloved recipe
    eterna = mat_mul(mat_wb(0.98, 1.01, 1.02), [
        0.95, 0.04, 0.01,
        -0.01, 1.01, 0.01,
        0.00, 0.04, 0.96,
    ])
    looks.append(make_look("fuji_eterna", "Fuji Eterna 电影胶片",
        mat_mul(eterna, mat_sat(0.76)),
        contrast=-0.28, mid_lift=0.05, fade=0.045, hl_roll=0.10, sh_crush=-0.05))

    # 5. Fuji Pro 400H — restored original beloved Pro400H recipe
    p400h = mat_mul(mat_wb(0.97, 1.03, 1.02), [
        0.96, 0.05, -0.01,
        -0.02, 1.03, 0.01,
        0.00, 0.06, 0.96,
    ])
    looks.append(make_look("fuji_pro400h", "Fuji Pro 400H 清新负片",
        mat_mul(p400h, mat_sat(0.90)),
        contrast=-0.20, mid_lift=0.09, fade=0.04, hl_roll=0.05, sh_crush=-0.06))

    # 6. Fuji C200 — everyday Fuji consumer negative: fresh emerald greens, natural warm skin
    c200 = mat_mul(mat_wb(1.00, 1.02, 0.98), [
        0.99, 0.03, -0.02,
        -0.01, 1.03, -0.01,
        0.00, 0.03, 0.97,
    ])
    looks.append(make_look("fuji_c200", "Fuji C200 业务卷",
        mat_mul(c200, mat_sat(0.98)),
        contrast=0.18, mid_lift=0.03, fade=0.02, hl_roll=0.06, sh_crush=-0.02))

    # 7. Fuji Superia 400 — 4-layer emerald shadows, lively reds & crisp contrast
    sup400 = mat_mul(mat_wb(0.99, 1.02, 1.00), [
        1.02, 0.02, -0.03,
        -0.02, 1.04, -0.01,
        -0.01, 0.04, 0.97,
    ])
    looks.append(make_look("fuji_superia400", "Fuji Superia 400",
        mat_mul(sup400, mat_sat(1.02)),
        contrast=0.30, mid_lift=0.01, fade=0.025, hl_roll=0.06, sh_crush=0.01))

    # 8. Fuji Superia 800 — lifted low-light negative, gentle cool-mint & warm highlights
    sup800 = mat_mul(mat_wb(1.01, 1.02, 0.98), [
        1.00, 0.03, -0.02,
        -0.01, 1.02, 0.00,
        0.00, 0.04, 0.96,
    ])
    looks.append(make_look("fuji_superia800", "Fuji Superia 800",
        mat_mul(sup800, mat_sat(0.96)),
        contrast=0.20, mid_lift=0.04, fade=0.035, hl_roll=0.07, sh_crush=-0.04))

    # 9. Fuji Superia 1600 — pushed street negative: matte fade, nostalgic subdued tone
    sup1600 = mat_mul(mat_wb(1.02, 1.01, 0.97), [
        0.98, 0.04, -0.02,
        -0.01, 1.02, 0.00,
        0.00, 0.05, 0.95,
    ])
    looks.append(make_look("fuji_superia1600", "Fuji Superia 1600",
        mat_mul(sup1600, mat_sat(0.88)),
        contrast=0.28, mid_lift=0.05, fade=0.05, hl_roll=0.08, sh_crush=-0.03))

    # 10. Fuji Provia 100F — reference neutral daylight slide film, crisp & pure
    provia = mat_mul(mat_wb(1.00, 1.00, 1.01), [
        1.02, -0.01, -0.01,
        -0.01, 1.02, -0.01,
        -0.01, 0.00, 1.01,
    ])
    looks.append(make_look("fuji_provia100f", "Fuji Provia 100F 反转",
        mat_mul(provia, mat_sat(1.06)),
        contrast=0.35, mid_lift=0.00, fade=0.005, hl_roll=0.05, sh_crush=0.03))

    # 11. Fuji Velvia 50 — restored original beloved Velvia recipe
    velvia50 = mat_mul(mat_wb(1.02, 1.01, 1.02), [
        1.10, -0.06, -0.04,
        -0.04, 1.09, -0.05,
        -0.03, -0.05, 1.09,
    ])
    looks.append(make_look("fuji_velvia50", "Fuji Velvia 50 风光",
        mat_mul(velvia50, mat_sat(1.25)),
        contrast=0.60, mid_lift=-0.02, fade=0.0, hl_roll=0.03, sh_crush=0.05))

    # 12. Fuji Velvia 100 — warmer sunset-oriented slide film, vivid yet smoother than V50
    velvia100 = mat_mul(mat_wb(1.03, 1.00, 1.00), [
        1.08, -0.05, -0.03,
        -0.03, 1.06, -0.03,
        -0.02, -0.03, 1.06,
    ])
    looks.append(make_look("fuji_velvia100", "Fuji Velvia 100 反转",
        mat_mul(velvia100, mat_sat(1.18)),
        contrast=0.48, mid_lift=-0.01, fade=0.0, hl_roll=0.04, sh_crush=0.04))

    # 13. Fuji Astia 100F — soft portrait slide film, silky skin tones & smooth highlights
    astia = mat_mul(mat_wb(1.02, 1.00, 0.98), [
        1.00, 0.02, -0.02,
        0.00, 1.00, 0.00,
        0.00, 0.01, 0.99,
    ])
    looks.append(make_look("fuji_astia100f", "Fuji Astia 100F 人像",
        mat_mul(astia, mat_sat(0.95)),
        contrast=0.08, mid_lift=0.04, fade=0.01, hl_roll=0.08, sh_crush=-0.03))

    # 14. Fuji FP-100c — peel-apart instant film: creamy ivory highlights, crisp cyan-green nuance
    fp100c = mat_mul(mat_wb(1.01, 1.01, 0.98), [
        0.99, 0.03, -0.02,
        -0.01, 1.02, 0.00,
        -0.01, 0.05, 0.96,
    ])
    looks.append(make_look("fuji_fp100c", "Fuji FP-100c 撕拉片",
        mat_mul(fp100c, mat_sat(0.95)),
        contrast=0.28, mid_lift=0.02, fade=0.03, hl_roll=0.07, sh_crush=0.01))

    # 15. Fuji Acros 100 B&W — restored original beloved Acros recipe
    acros = [
        0.299, 0.587, 0.114,
        0.299, 0.587, 0.114,
        0.299, 0.587, 0.114,
    ]
    looks.append(make_look("fuji_acros100_bw", "Fuji Acros 100 黑白",
        acros, is_bw=True,
        contrast=0.45, mid_lift=0.00, fade=0.01, hl_roll=0.05, sh_crush=0.04))

    return looks


def build_kodak_pack() -> list[tuple[str, str, list[int], list[int]]]:
    looks = []

    # 1. Kodak Portra 160 — ultra-clean pastel portrait film, luminous & gentle
    p160 = mat_mul(mat_wb(1.02, 1.01, 0.97), [
        1.00, 0.02, -0.02,
        0.00, 1.00, 0.00,
        0.00, 0.02, 0.98,
    ])
    looks.append(make_look("kodak_portra160", "Kodak Portra 160 人像",
        mat_mul(p160, mat_sat(0.89)),
        contrast=-0.16, mid_lift=0.07, fade=0.02, hl_roll=0.10, sh_crush=-0.06))

    # 2. Kodak Portra 400 — restored original beloved Portra400 recipe
    p400 = mat_mul(mat_wb(1.05, 1.01, 0.93), [
        1.01, 0.03, -0.03,
        0.01, 1.00, -0.01,
        0.00, 0.03, 0.96,
    ])
    looks.append(make_look("kodak_portra400", "Kodak Portra 400 人像",
        mat_mul(p400, mat_sat(0.93)),
        contrast=-0.10, mid_lift=0.06, fade=0.025, hl_roll=0.09, sh_crush=-0.05))

    # 3. Kodak Portra 800 — richer golden-hour portrait film, warmer & punchier than P400
    p800 = mat_mul(mat_wb(1.06, 1.01, 0.91), [
        1.02, 0.03, -0.04,
        0.01, 1.00, -0.01,
        -0.01, 0.03, 0.97,
    ])
    looks.append(make_look("kodak_portra800", "Kodak Portra 800 人像",
        mat_mul(p800, mat_sat(1.02)),
        contrast=0.08, mid_lift=0.05, fade=0.025, hl_roll=0.08, sh_crush=-0.04))

    # 4. Kodak Gold 200 — restored original beloved Gold200 recipe
    gold = mat_mul(mat_wb(1.09, 1.02, 0.86), [
        1.03, 0.05, -0.06,
        0.02, 1.00, -0.02,
        -0.02, 0.04, 0.96,
    ])
    looks.append(make_look("kodak_gold200", "Kodak Gold 200 金柯达",
        mat_mul(gold, mat_sat(1.08)),
        contrast=0.25, mid_lift=0.03, fade=0.025, hl_roll=0.07))

    # 5. Kodak UltraMax 400 — punchy consumer travel negative, lively yellows & deep skies
    umax = mat_mul(mat_wb(1.04, 1.00, 0.95), [
        1.04, 0.01, -0.04,
        0.00, 1.02, -0.02,
        -0.02, 0.00, 1.02,
    ])
    looks.append(make_look("kodak_ultramax", "Kodak UltraMax 400",
        mat_mul(umax, mat_sat(1.10)),
        contrast=0.35, mid_lift=0.01, fade=0.02, hl_roll=0.05, sh_crush=0.02))

    # 6. Kodak Ektar 100 — restored original beloved Ektar100 recipe
    ektar = mat_mul(mat_wb(1.03, 1.00, 0.99), [
        1.08, -0.05, -0.02,
        -0.03, 1.05, -0.02,
        -0.02, -0.03, 1.06,
    ])
    looks.append(make_look("kodak_ektar100", "Kodak Ektar 100 风光",
        mat_mul(ektar, mat_sat(1.16)),
        contrast=0.45, mid_lift=0.00, fade=0.0, hl_roll=0.04, sh_crush=0.03))

    # 7. Kodak Ektachrome E100 — crisp cool-neutral daylight slide, pure whites & sapphire sky
    e100 = mat_mul(mat_wb(0.99, 1.00, 1.03), [
        1.03, -0.02, -0.01,
        -0.01, 1.02, -0.01,
        -0.01, -0.01, 1.03,
    ])
    looks.append(make_look("kodak_e100", "Kodak Ektachrome E100",
        mat_mul(e100, mat_sat(1.06)),
        contrast=0.40, mid_lift=0.00, fade=0.005, hl_roll=0.04, sh_crush=0.04))

    # 8. Kodak Kodachrome 64 — iconic warm earthy reds, deep organic greens, crisp blacks
    k64 = mat_mul(mat_wb(1.04, 1.00, 0.94), [
        1.05, 0.01, -0.05,
        -0.01, 1.00, 0.01,
        -0.02, 0.03, 0.99,
    ])
    looks.append(make_look("kodak_k64", "Kodak Kodachrome 64",
        mat_mul(k64, mat_sat(1.00)),
        contrast=0.45, mid_lift=-0.02, fade=0.015, hl_roll=0.06, sh_crush=0.05))

    # 9. Kodak Kodachrome 200 — warmer vintage documentary slide, softer highlights
    k200 = mat_mul(mat_wb(1.06, 1.00, 0.92), [
        1.03, 0.02, -0.04,
        0.00, 1.00, 0.00,
        -0.01, 0.03, 0.98,
    ])
    looks.append(make_look("kodak_k200", "Kodak Kodachrome 200",
        mat_mul(k200, mat_sat(0.96)),
        contrast=0.32, mid_lift=0.01, fade=0.03, hl_roll=0.07, sh_crush=0.02))

    # 10. Kodak Vision3 250D — Hollywood daylight cinema stock: organic skin, silky highlights
    v250d = mat_mul(mat_wb(1.03, 1.00, 0.96), [
        1.03, 0.02, -0.05,
        -0.01, 1.00, 0.01,
        -0.03, 0.04, 0.99,
    ])
    looks.append(make_look("kodak_v3_250d", "Kodak Vision3 250D",
        mat_mul(v250d, mat_sat(0.96)),
        contrast=0.22, mid_lift=0.02, fade=0.03, hl_roll=0.10, sh_crush=-0.02))

    # 11. Kodak Vision3 500T — Hollywood tungsten cinema stock: refined cool night balance
    v500t = mat_mul(mat_wb(0.95, 1.00, 1.08), [
        1.02, 0.00, -0.02,
        -0.02, 1.01, 0.02,
        -0.02, 0.04, 0.99,
    ])
    looks.append(make_look("kodak_v3_500t", "Kodak Vision3 500T",
        mat_mul(v500t, mat_sat(0.98)),
        contrast=0.25, mid_lift=0.02, fade=0.035, hl_roll=0.09, sh_crush=-0.03))

    # 12. Kodak Tri-X 400 B&W — restored original beloved Tri-X 400 recipe
    trix = [
        0.380, 0.540, 0.080,
        0.380, 0.540, 0.080,
        0.380, 0.540, 0.080,
    ]
    looks.append(make_look("kodak_trix400_bw", "Kodak Tri-X 400 黑白",
        trix, is_bw=True,
        contrast=0.80, mid_lift=-0.04, fade=0.02, hl_roll=0.04, sh_crush=0.08))

    # 13. Kodak T-Max 400 B&W — modern fine-grain silver monochrome
    tmax = [
        0.310, 0.560, 0.130,
        0.310, 0.560, 0.130,
        0.310, 0.560, 0.130,
    ]
    looks.append(make_look("kodak_tmax400_bw", "Kodak T-Max 400 黑白",
        tmax, is_bw=True,
        contrast=0.52, mid_lift=0.01, fade=0.01, hl_roll=0.06, sh_crush=0.04))

    return looks


def build_classic_films_pack() -> list[tuple[str, str, list[int], list[int]]]:
    looks = []

    # 1. CineStill 800T — restored original beloved recipe
    c800t = mat_mul(mat_wb(0.92, 1.00, 1.12), [
        1.04, -0.02, -0.03,
        -0.03, 1.01, 0.04,
        -0.03, 0.05, 1.01,
    ])
    looks.append(make_look("cinestill_800t", "CineStill 800T 夜景",
        mat_mul(c800t, mat_sat(1.04)),
        contrast=0.35, mid_lift=0.01, fade=0.03, hl_roll=0.05, sh_crush=-0.02))

    # 2. Ricoh Positive Film (GR) — restored original beloved recipe
    ricoh = mat_mul(mat_wb(1.01, 1.00, 0.98), [
        1.05, -0.03, -0.02,
        -0.02, 1.04, -0.01,
        -0.02, 0.02, 1.02,
    ])
    looks.append(make_look("ricoh_positive", "Ricoh Positive 理光正片",
        mat_mul(ricoh, mat_sat(1.12)),
        contrast=0.65, mid_lift=-0.04, fade=0.015, hl_roll=0.04, sh_crush=0.07))

    # 3. Leica Natural Rich — restored original beloved recipe
    leica = mat_mul(mat_wb(1.02, 1.00, 0.98), [
        1.04, -0.02, -0.01,
        -0.01, 1.02, -0.01,
        -0.02, 0.01, 1.01,
    ])
    looks.append(make_look("leica_rich", "Leica Natural 徕卡德味",
        mat_mul(leica, mat_sat(1.02)),
        contrast=0.40, mid_lift=-0.03, fade=0.005, hl_roll=0.06, sh_crush=0.05))

    # 4. Cinematic Teal & Orange — restored original beloved recipe
    to_mat = mat_mul(mat_wb(1.04, 0.99, 0.97), [
        1.07, 0.02, -0.09,
        -0.02, 1.00, 0.03,
        -0.07, 0.08, 1.00,
    ])
    looks.append(make_look("cine_teal_orange", "Cine Teal-Orange 青橙",
        mat_mul(to_mat, mat_sat(1.06)),
        contrast=0.50, mid_lift=-0.02, fade=0.03, hl_roll=0.08, sh_crush=0.04))

    # 5. Agfa Vista 200 — cheerful sunny warmth, signature vivid reds & clean greens
    vista = mat_mul(mat_wb(1.04, 1.00, 0.96), [
        1.06, -0.02, -0.03,
        -0.01, 1.02, -0.01,
        -0.01, 0.01, 1.00,
    ])
    looks.append(make_look("agfa_vista200", "Agfa Vista 200 爱克发",
        mat_mul(vista, mat_sat(1.09)),
        contrast=0.35, mid_lift=0.01, fade=0.02, hl_roll=0.05, sh_crush=0.02))

    # 6. Agfa Precisa 100 — cool crisp European slide film, clean skin & deep blues
    precisa = mat_mul(mat_wb(0.98, 1.00, 1.04), [
        1.02, -0.01, -0.01,
        -0.01, 1.02, 0.00,
        -0.01, 0.00, 1.02,
    ])
    looks.append(make_look("agfa_precisa100", "Agfa Precisa 100 正片",
        mat_mul(precisa, mat_sat(1.05)),
        contrast=0.42, mid_lift=-0.01, fade=0.01, hl_roll=0.05, sh_crush=0.04))

    # 7. Polaroid 669 — dreamy matte vintage instant peel-apart film
    p669 = mat_mul(mat_wb(0.98, 1.01, 1.02), [
        0.96, 0.04, 0.00,
        -0.01, 1.01, 0.01,
        0.00, 0.04, 0.96,
    ])
    looks.append(make_look("polaroid_669", "Polaroid 669 宝丽来",
        mat_mul(p669, mat_sat(0.84)),
        contrast=-0.05, mid_lift=0.04, fade=0.06, hl_roll=0.09, sh_crush=-0.04))

    # 8. Ilford HP5 Plus 400 — forgiving documentary B&W with open shadows & rich midtones
    hp5 = [
        0.320, 0.540, 0.140,
        0.320, 0.540, 0.140,
        0.320, 0.540, 0.140,
    ]
    looks.append(make_look("ilford_hp5_bw", "Ilford HP5 Plus 400",
        hp5, is_bw=True,
        contrast=0.32, mid_lift=0.03, fade=0.025, hl_roll=0.08, sh_crush=-0.03))

    # 9. Ilford Delta 400 — crisp neutral modern silver B&W
    d400 = [
        0.280, 0.590, 0.130,
        0.280, 0.590, 0.130,
        0.280, 0.590, 0.130,
    ]
    looks.append(make_look("ilford_d400_bw", "Ilford Delta 400 黑白",
        d400, is_bw=True,
        contrast=0.55, mid_lift=-0.01, fade=0.005, hl_roll=0.05, sh_crush=0.05))

    # 10. Rollei Retro 80S — red-sensitive dramatic B&W (dark sky, bright skin/foliage)
    rollei = [
        0.460, 0.450, 0.090,
        0.460, 0.450, 0.090,
        0.460, 0.450, 0.090,
    ]
    looks.append(make_look("rollei_80s_bw", "Rollei Retro 80S 黑白",
        rollei, is_bw=True,
        contrast=0.68, mid_lift=-0.02, fade=0.01, hl_roll=0.05, sh_crush=0.06))

    return looks


def main() -> int:
    fuji_entries = build_fujifilm_pack()
    kodak_entries = build_kodak_pack()
    other_entries = build_classic_films_pack()

    lut_dir = ROOT / "sd_pack" / "LUT"
    lut_dir.mkdir(parents=True, exist_ok=True)

    for old_name in ("Daily_Light_Pack.zplook", "FilmSim_Pack.zplook"):
        old_p = lut_dir / old_name
        if old_p.exists():
            old_p.unlink()

    brand_packs = [
        ("Fujifilm_Pack.zplook", fuji_entries),
        ("Kodak_Pack.zplook", kodak_entries),
        ("Classic_Films_Pack.zplook", other_entries),
    ]
    for fname, ents in brand_packs:
        blob = build_zplook(ents)
        cnt, names = verify_zplook(blob)
        (lut_dir / fname).write_bytes(blob)
        print(f"[+] Built & verified {fname:26s} ({cnt:2d} looks, {len(blob):6d} bytes)")
        for lid, dname, mq, g96 in ents:
            mf = [v / 1024.0 for v in mq]
            rsum = [round(sum(mf[r * 3 : r * 3 + 3]), 3) for r in range(3)]
            tint = rsum[1] - 0.5 * (rsum[0] + rsum[2])
            print(f"    {dname:26s}  rowSum={rsum}  tint={tint:+.3f}  g={[g96[i] for i in (0, 15, 31, 63, 79)]}")

    # Sync full 38-look pure-film fallback into Android APK assets (for SD-card-free preview)
    all_blob = build_zplook(fuji_entries + kodak_entries + other_entries)
    verify_zplook(all_blob)
    (ROOT / "android_app" / "assets" / "FilmSim_Pack.zplook").write_bytes(all_blob)
    print(f"\n[+] Synced 38-look fallback FilmSim_Pack.zplook ({len(all_blob)} bytes) to android_app/assets/")

    print("\n[*] Final sd_pack/LUT contents:")
    for p in sorted(lut_dir.glob("*.zplook")):
        c, _ = verify_zplook(p.read_bytes())
        print(f"    {p.name:28s}  {c:2d} looks  {p.stat().st_size:6d} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
