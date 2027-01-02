#!/usr/bin/env python3
"""Cross-compile Sony A7R4 Extra Menu V3.3.0 addon_a7r4_stage2.so
(full v4 auto-persistence + Page 6 5GHz Gallery + Page 7 Cortex-A5 INT8 AI +
 Page 8 Double Exposure + Page 9 Timed Bulb & Long-Exposure 14-bit RAW)
using ziglang cc + user-extracted camera /lib stubs + pyelftools strict validation.
"""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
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
TP = ADDON / "third_party"
FW_LIB = Path(os.environ.get("A7R4_FW_LIB", str(ROOT / "fw_lib")))
OUT_SO = ROOT / "build_v3" / "addon_a7r4_stage2_v3.3.0.so"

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
    SRC / "modules" / "a7r4_double_exp.c",
    SRC / "modules" / "a7r4_bulb.c",
    SRC / "modules" / "a7r4_de_core.c",
    SRC / "modules" / "a7r4_de_blend-neon.c",
    SRC / "modules" / "a7r4_de_fs.c",
    SRC / "modules" / "a7r4_de_ghost.c",
    SRC / "compat" / "aeabi_div.c",
    SRC / "modules" / "a7r4_kmod.c",
    SRC / "modules" / "a7r4_persist.c",
    SRC / "modules" / "a7r4_qr.c",
    SRC / "modules" / "a7r4_wifi_share.c",
    SRC / "entries" / "a7r4_stage2.c",
    TP / "picojpeg" / "pj0.c",
    TP / "libjpeg-turbo" / "jcapimin.c",
    TP / "libjpeg-turbo" / "jcapistd.c",
    TP / "libjpeg-turbo" / "jccoefct.c",
    TP / "libjpeg-turbo" / "jccolor.c",
    TP / "libjpeg-turbo" / "jcdctmgr.c",
    TP / "libjpeg-turbo" / "jchuff.c",
    TP / "libjpeg-turbo" / "jcicc.c",
    TP / "libjpeg-turbo" / "jcinit.c",
    TP / "libjpeg-turbo" / "jcmainct.c",
    TP / "libjpeg-turbo" / "jcmarker.c",
    TP / "libjpeg-turbo" / "jcmaster.c",
    TP / "libjpeg-turbo" / "jcomapi.c",
    TP / "libjpeg-turbo" / "jcparam.c",
    TP / "libjpeg-turbo" / "jcphuff.c",
    TP / "libjpeg-turbo" / "jcprepct.c",
    TP / "libjpeg-turbo" / "jcsample.c",
    TP / "libjpeg-turbo" / "jctrans.c",
    TP / "libjpeg-turbo" / "jdapimin.c",
    TP / "libjpeg-turbo" / "jdapistd.c",
    TP / "libjpeg-turbo" / "jdcoefct.c",
    TP / "libjpeg-turbo" / "jdcolor.c",
    TP / "libjpeg-turbo" / "jddctmgr.c",
    TP / "libjpeg-turbo" / "jdhuff.c",
    TP / "libjpeg-turbo" / "jdicc.c",
    TP / "libjpeg-turbo" / "jdinput.c",
    TP / "libjpeg-turbo" / "jdmainct.c",
    TP / "libjpeg-turbo" / "jdmarker.c",
    TP / "libjpeg-turbo" / "jdmaster.c",
    TP / "libjpeg-turbo" / "jdmerge.c",
    TP / "libjpeg-turbo" / "jdphuff.c",
    TP / "libjpeg-turbo" / "jdpostct.c",
    TP / "libjpeg-turbo" / "jdsample.c",
    TP / "libjpeg-turbo" / "jdtrans.c",
    TP / "libjpeg-turbo" / "jerror.c",
    TP / "libjpeg-turbo" / "jfdctflt.c",
    TP / "libjpeg-turbo" / "jfdctfst.c",
    TP / "libjpeg-turbo" / "jfdctint.c",
    TP / "libjpeg-turbo" / "jidctflt.c",
    TP / "libjpeg-turbo" / "jidctfst.c",
    TP / "libjpeg-turbo" / "jidctint.c",
    TP / "libjpeg-turbo" / "jidctred.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jcgray-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jcphuff-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jcsample-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jdmerge-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jdsample-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jfdctfst-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jidctred-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jquanti-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jccolor-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jidctint-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jidctfst-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "aarch32" / "jchuff-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jdcolor-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "jfdctint-neon.c",
    TP / "libjpeg-turbo" / "simd" / "arm" / "aarch32" / "jsimd.c",
    TP / "libjpeg-turbo" / "jmemmgr.c",
    TP / "libjpeg-turbo" / "jmemnobs.c",
    TP / "libjpeg-turbo" / "jquant1.c",
    TP / "libjpeg-turbo" / "jquant2.c",
    TP / "libjpeg-turbo" / "jutils.c",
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
                f"Missing {FW_LIB / fn}. Extract camera /lib/*.so from your A7R4 FW 1.20 "
                f"and place them in fw_lib/ or set A7R4_FW_LIB."
            )
    OUT_SO.parent.mkdir(parents=True, exist_ok=True)
    objdir = OUT_SO.parent / "obj_v330"
    objdir.mkdir(parents=True, exist_ok=True)

    cc = [sys.executable, "-m", "ziglang", "cc"]
    common = [
        "--target=arm-linux-gnueabi", "-fPIC", "-O2", "-g0",
        "-ffunction-sections", "-fdata-sections",
        "-nostdlib", "-ffreestanding", "-fno-builtin",
        "-DNO_GETENV", "-DNO_PUTENV", "-DNEON_INTRINSICS",
        "-fno-exceptions", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fvisibility=hidden",
        f"-ffile-prefix-map={ROOT}=.",
        f"-I{SRC / 'compat'}", f"-I{SRC / 'core'}", f"-I{SRC / 'modules'}",
        f"-I{TP / 'libjpeg-turbo'}", f"-I{TP / 'libjpeg-turbo' / 'simd' / 'arm'}",
        f"-I{TP / 'picojpeg'}",
    ]

    tasks: list[tuple[Path, Path, list[str]]] = []
    ai_obj = objdir / "a7r4_tiny_ai.o"
    ai_cmd = [
        *cc,
        "--target=arm-linux-gnueabi", "-mcpu=cortex_a5", "-mfpu=none", "-mfloat-abi=soft",
        "-c", "-fPIC", "-O3", "-g0",
        "-ffunction-sections", "-fdata-sections",
        "-nostdlib", "-ffreestanding", "-fno-builtin", "-fno-exceptions",
        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fvisibility=hidden",
        f"-ffile-prefix-map={ROOT}=.",
        f"-I{SRC / 'core'}", f"-I{SRC / 'modules'}",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        "-o", str(ai_obj), str(AI_SRC.relative_to(ROOT)),
    ]
    tasks.append((AI_SRC, ai_obj, ai_cmd))

    objs: list[Path] = [ai_obj]
    for idx, src in enumerate(SRCS):
        obj = objdir / f"{idx:03d}_{src.stem}.o"
        objs.append(obj)
        third = "third_party" in src.parts
        cmd = [*cc, *common]
        if third:
            cmd += ["-w"]
        else:
            cmd += ["-Wall", "-Wextra", "-Wno-unused-parameter"]
        if src.name.endswith("-neon.c"):
            cmd = [("--target=arm-linux-gnueabihf" if x == "--target=arm-linux-gnueabi" else x) for x in cmd]
            cmd += ["-mcpu=cortex_a9+neon", "-mfpu=neon"]
        cmd += ["-c", str(src.relative_to(ROOT)), "-o", str(obj)]
        tasks.append((src, obj, cmd))

    print(f"[*] Compiling {len(tasks)} translation units with ziglang cc (parallel) ...")
    def compile_one(item: tuple[Path, Path, list[str]]) -> tuple[Path, int, str]:
        src, _, cmd = item
        r = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)
        return src, r.returncode, (r.stdout + r.stderr)

    with ThreadPoolExecutor(max_workers=8) as ex:
        for src, rc, out in ex.map(compile_one, tasks):
            if out.strip():
                print(f"--- {src.name} ---\n{out.strip()}")
            if rc != 0:
                print(f"[!] Compile failed: {src}")
                return rc

    link = [
        *cc,
        "--target=arm-linux-gnueabi", "-shared", "-fPIC", "-nostdlib",
        "-fvisibility=hidden",
        "-Wl,-s", "-Wl,--gc-sections", "-Wl,-z,now", "-Wl,-Bsymbolic",
        "-Wl,--version-script=" + str((ADDON / "tools" / "addon_local.map").relative_to(ROOT)),
        f"-L{FW_LIB}", "-Wl,--no-as-needed",
        "-l:libc-2.11.2.so", "-l:libdl-2.11.2.so", "-l:libpthread-2.11.2.so",
        "-o", str(OUT_SO),
        str((TP / "compiler_rt" / "libcompiler_rt_arm.a").relative_to(ROOT)),
        *[str(o.relative_to(ROOT)) for o in objs],
    ]
    print("[*] Linking V3.3.0 addon_a7r4_stage2.so with ziglang cc ...")
    r = subprocess.run(link, cwd=str(ROOT))
    if r.returncode != 0:
        return r.returncode
    print(f"[+] Compiled {OUT_SO} ({OUT_SO.stat().st_size} bytes)")
    if strip_relcount(OUT_SO):
        print("[*] Stripped DT_RELCOUNT / DT_RELACOUNT from .dynamic")
    validate_elf(OUT_SO)

    shutil.copyfile(OUT_SO, ROOT / "toolkit" / "build" / "addon_a7r4_stage2.so")
    shutil.copyfile(OUT_SO, ROOT / "android_app" / "assets" / "addon_a7r4_stage2.so")
    print("[+] Deployed V3.3.0 addon_a7r4_stage2.so -> toolkit/build & android_app/assets!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
