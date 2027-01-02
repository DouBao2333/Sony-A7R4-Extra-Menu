#!/usr/bin/env python3
"""Cross-compile Sony A7R4 Extra Menu V3.2.3 addon_a7r4_stage2.so
(full auto-persistence + Page 6 5GHz Wi-Fi Gallery + Page 7 Cortex-A5 INT8 AI + playback focus fixes)
using ziglang cc + user-extracted camera /lib stubs + pyelftools strict validation.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

from elftools.elf.dynamic import DynamicSection
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

ROOT = Path(__file__).resolve().parent.parent
ADDON = ROOT / "addon"
SRC = ADDON / "src"
FW_LIB = Path(os.environ.get("A7R4_FW_LIB", str(ROOT / "fw_lib")))
OUT_SO = ROOT / "build_v3" / "addon_a7r4_stage2_v3.2.3.so"

SRCS = [
    SRC / "core" / "a7r3_sys.c",
    SRC / "core" / "a7r3_input.c",
    SRC / "modules" / "a7r3_shutter_sfx.c",
    SRC / "modules" / "a7r3_native_tab7.c",
    SRC / "modules" / "a7r3_frame_mask.c",
    SRC / "modules" / "a7r3_gesture.c",
    SRC / "modules" / "a7r3_menu_touch.c",
    SRC / "modules" / "a7r4_dual_hud.c",
    SRC / "modules" / "a7r4_pbctx.c",
    SRC / "modules" / "a7r4_fb.c",
    SRC / "modules" / "a7r4_pb_focus.c",
    SRC / "modules" / "a7r4_lut.c",
    SRC / "modules" / "a7r4_focus_bracket.c",
    SRC / "modules" / "a7r4_kmod.c",
    SRC / "modules" / "a7r4_persist.c",
    SRC / "modules" / "a7r4_qr.c",
    SRC / "modules" / "a7r4_wifi_share.c",
    SRC / "entries" / "a7r4_stage2.c",
]
AI_SRC = SRC / "modules" / "a7r4_tiny_ai.c"


def strip_relcount(path: Path) -> bool:
    raw = path.read_bytes()
    e_shoff = struct.unpack_from("<I", raw, 32)[0]
    e_shentsize = struct.unpack_from("<H", raw, 46)[0]
    e_shnum = struct.unpack_from("<H", raw, 48)[0]
    e_shstrndx = struct.unpack_from("<H", raw, 50)[0]
    stro = struct.unpack_from("<I", raw, e_shoff + e_shstrndx * e_shentsize + 16)[0]
    off = size = None
    for i in range(e_shnum):
        b = e_shoff + i * e_shentsize
        nm = struct.unpack_from("<I", raw, b)[0]
        end = raw.index(b"\0", stro + nm)
        if raw[stro + nm : end] == b".dynamic":
            off, size = struct.unpack_from("<II", raw, b + 16)
            break
    if off is None:
        return False
    n = size // 8
    ent = [raw[off + 8 * i : off + 8 * i + 8] for i in range(n)]
    tags = [struct.unpack_from("<i", e, 0)[0] for e in ent]
    rel = (0x6FFFFFFA, 0x6FFFFFF9)
    if not any(t in rel for t in tags):
        return False
    kept = [e for t, e in zip(tags, ent) if t not in rel]
    kept += [b"\0" * 8] * (n - len(kept))
    path.write_bytes(raw[:off] + b"".join(kept) + raw[off + 8 * n :])
    return True


def exported_syms(lib_path: Path) -> set[str]:
    out: set[str] = set()
    with lib_path.open("rb") as f:
        ef = ELFFile(f)
        for sec in ef.iter_sections():
            if isinstance(sec, SymbolTableSection) and sec.name == ".dynsym":
                for sym in sec.iter_symbols():
                    if sym["st_shndx"] != "SHN_UNDEF" and sym.name:
                        out.add(sym.name)
    return out


def validate_elf(so_path: Path) -> None:
    allowed = set()
    for fn in ("libc-2.11.2.so", "libdl-2.11.2.so", "libpthread-2.11.2.so"):
        allowed |= exported_syms(FW_LIB / fn)

    with so_path.open("rb") as f:
        ef = ELFFile(f)
        assert ef.elfclass == 32 and ef.little_endian, "not ELF32 LE"
        assert ef.header["e_type"] == "ET_DYN", f"bad e_type: {ef.header['e_type']}"
        assert ef.header["e_machine"] == "EM_ARM", f"bad e_machine: {ef.header['e_machine']}"
        needed = []
        for sec in ef.iter_sections():
            if isinstance(sec, DynamicSection):
                for tag in sec.iter_tags():
                    if tag.entry.d_tag == "DT_NEEDED":
                        needed.append(tag.needed)
                    assert tag.entry.d_tag not in ("DT_RELCOUNT", "DT_RELACOUNT", 0x6FFFFFFA, 0x6FFFFFF9), \
                        "DT_RELCOUNT still present!"
        print("[*] DT_NEEDED:", needed)
        assert "libc.so.6" in needed and "libdl.so.2" in needed and "libpthread.so.0" in needed, \
            f"missing DT_NEEDED: {needed}"

        und = []
        for sec in ef.iter_sections():
            if isinstance(sec, SymbolTableSection) and sec.name == ".dynsym":
                for sym in sec.iter_symbols():
                    if sym["st_shndx"] == "SHN_UNDEF" and sym.name:
                        und.append((sym["st_info"]["bind"], sym.name))
        print(f"[*] Undefined dynsyms ({len(und)}):")
        for bind, name in und:
            ok = name in allowed or name == "pthread_create"
            print(f"    {bind:10s} {name:28s} [{'OK' if ok else 'MISSING'}]")
            assert ok, f"Unresolved symbol: {name}"
    print("[+] Strict ELF32 ARM validation PASSED!")


def main() -> int:
    for fn in ("libc-2.11.2.so", "libdl-2.11.2.so", "libpthread-2.11.2.so"):
        if not (FW_LIB / fn).is_file():
            raise FileNotFoundError(
                f"Missing {FW_LIB / fn}. Extract camera /lib stubs into fw_lib/ or set A7R4_FW_LIB."
            )
    OUT_SO.parent.mkdir(parents=True, exist_ok=True)
    ai_obj = OUT_SO.parent / "a7r4_tiny_ai.o"
    ai_cmd = [
        sys.executable, "-m", "ziglang", "cc",
        "--target=arm-linux-gnueabi", "-mcpu=cortex_a5", "-mfpu=none", "-mfloat-abi=soft",
        "-c", "-fPIC", "-O3",
        "-nostdlib", "-ffreestanding", "-fno-builtin", "-fno-exceptions",
        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fvisibility=hidden",
        f"-ffile-prefix-map={ROOT}=.",
        f"-I{SRC / 'core'}", f"-I{SRC / 'modules'}",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        "-o", str(ai_obj), str(AI_SRC.relative_to(ROOT)),
    ]
    print("[*] Compiling a7r4_tiny_ai.c with Cortex-A5 -O3 ...")
    r = subprocess.run(ai_cmd, cwd=str(ROOT))
    if r.returncode != 0:
        return r.returncode

    cmd = [
        sys.executable, "-m", "ziglang", "cc",
        "--target=arm-linux-gnueabi", "-shared", "-fPIC", "-O2",
        "-nostdlib", "-ffreestanding", "-fno-builtin", "-fno-exceptions",
        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fvisibility=hidden",
        f"-ffile-prefix-map={ROOT}=.",
        "-Wl,--strip-debug",
        f"-I{SRC / 'core'}", f"-I{SRC / 'modules'}",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        "-Wl,-z,now", "-Wl,-Bsymbolic",
        f"-L{FW_LIB}", "-Wl,--no-as-needed",
        "-l:libc-2.11.2.so", "-l:libdl-2.11.2.so", "-l:libpthread-2.11.2.so",
        "-o", str(OUT_SO),
        *[str(s.relative_to(ROOT)) for s in SRCS],
        str(ai_obj.relative_to(ROOT)),
    ]
    print("[*] Linking V3.2.3 addon_a7r4_stage2.so with ziglang cc ...")
    r = subprocess.run(cmd, cwd=str(ROOT))
    if r.returncode != 0:
        return r.returncode
    print(f"[+] Compiled {OUT_SO} ({OUT_SO.stat().st_size} bytes)")
    if strip_relcount(OUT_SO):
        print("[*] Stripped DT_RELCOUNT / DT_RELACOUNT from .dynamic")
    validate_elf(OUT_SO)

    shutil.copyfile(OUT_SO, ROOT / "toolkit" / "build" / "addon_a7r4_stage2.so")
    shutil.copyfile(OUT_SO, ROOT / "android_app" / "assets" / "addon_a7r4_stage2.so")
    print("[+] Deployed V3.2.3 addon_a7r4_stage2.so -> toolkit/build & android_app/assets!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
