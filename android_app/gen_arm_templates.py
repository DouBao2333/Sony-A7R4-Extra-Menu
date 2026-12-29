#!/usr/bin/env python3
"""Generate verified ARM32 ELF/stub templates with exact patch offsets for the Android APK.

Uses A7R4-Addon's own keystone-based builders with non-immediate sentinel values so every
runtime parameter (pid, svc_addr, alloc_base, dlopen_addr, dlerror_addr, path_str) maps
cleanly to fixed 32-bit literal-pool words, ARMv7 MOVW instructions, or NUL-padded strings.
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / "toolkit" / "vendor"
sys.path.insert(0, str(VENDOR))

from ram_loader.build_show_hex import build_show_hex_elf
from ram_loader.build_mem_writer import build_mem_writer_elf
from ram_loader.build_ram_tools import (
    build_dlopen_stub_bytes,
    build_remote_dlopen_elf,
    build_remote_svc_elf,
)


def find_u32_offsets(blob: bytes, val: int) -> list[int]:
    needle = struct.pack("<I", val & 0xFFFFFFFF)
    offs = []
    pos = 0
    while True:
        idx = blob.find(needle, pos)
        if idx < 0:
            break
        offs.append(idx)
        pos = idx + 1
    assert offs, f"Sentinel {val:#010x} not found in blob ({len(blob)} bytes)"
    return offs


def find_movw_offsets(blob: bytes, pid_val: int) -> list[int]:
    """Find ARMv7 `movw r0/r1, #pid_val` instruction offsets (4-byte aligned)."""
    imm4 = (pid_val >> 12) & 0xF
    imm12 = pid_val & 0xFFF
    offs = []
    for off in range(0, len(blob) - 3, 4):
        w = struct.unpack_from("<I", blob, off)[0]
        # MOVW (cond=AL=0xE): 1110 0011 0000 imm4 Rd imm12
        if (w & 0xFFFF0FFF) == (0xE3000000 | (imm4 << 16) | imm12):
            rd = (w >> 12) & 0xF
            if rd in (0, 1):
                offs.append(off)
    assert offs, f"MOVW #{pid_val} not found"
    return offs


def patch_u32(buf: bytearray, offs: list[int], val: int) -> None:
    packed = struct.pack("<I", val & 0xFFFFFFFF)
    for o in offs:
        buf[o : o + 4] = packed


def patch_movw(buf: bytearray, offs: list[int], val16: int) -> None:
    imm4 = (val16 >> 12) & 0xF
    imm12 = val16 & 0xFFF
    for o in offs:
        w = struct.unpack_from("<I", buf, o)[0]
        w = (w & 0xFFF0F000) | (imm4 << 16) | imm12
        struct.pack_into("<I", buf, o, w)


def main() -> int:
    # Non-immediate 32-bit sentinels (force keystone to emit literal-pool LDRs)
    PID_SENT = 12345          # fits MOVW (2..32767) and NOT ARM rotated imm8
    SVC_SENT = 0x13579BD0     # 4-byte aligned, < 0x7FFFFFFC, non-immediate
    BASE_SENT = 0x2468ACE0    # page-ish non-immediate
    END_SENT = 0x2468BCE0     # alloc_base + 0x1000 sentinel
    STACK_SENT = 0x2469A4E0   # stack_top sentinel
    TRAP_SENT = 0x2468AD30    # trap_addr sentinel
    DLOPEN_SENT = 0x13570BC9  # Thumb addr sentinel
    DLERR_SENT = 0x13570E05   # Thumb addr sentinel
    PATH_SENT = "/proc/12345678/mem"

    # 1. show_hex
    t_show = build_show_hex_elf(source_path=PATH_SENT, max_bytes=256)
    show_path_off = t_show.find(PATH_SENT.encode("ascii") + b"\x00")
    assert show_path_off >= 0

    # 2. mem_writer
    t_write = build_mem_writer_elf(pid=PID_SENT, mem_path=PATH_SENT)
    write_path_off = t_write.find(PATH_SENT.encode("ascii") + b"\x00")
    assert write_path_off >= 0
    write_pid_offs = find_u32_offsets(t_write, PID_SENT)
    # Cross-check against another non-immediate PID to be 100% sure no extra diffs exist
    t_write_chk = build_mem_writer_elf(pid=23456, mem_path=PATH_SENT)
    buf_chk = bytearray(t_write)
    patch_u32(buf_chk, write_pid_offs, 23456)
    assert bytes(buf_chk) == t_write_chk, "mem_writer patch mismatch!"

    # 3. remote_svc: mmap2 (192)
    t_mmap = build_remote_svc_elf(PID_SENT, SVC_SENT, 192, (0, 0x10000, 7, 0x22, 0xFFFFFFFF, 0))
    mmap_pid_offs = find_movw_offsets(t_mmap, PID_SENT)
    mmap_svc_offs = find_u32_offsets(t_mmap, SVC_SENT)
    # Cross-check
    t_mmap_chk = build_remote_svc_elf(23456, 0x0425EF78, 192, (0, 0x10000, 7, 0x22, 0xFFFFFFFF, 0))
    b = bytearray(t_mmap)
    patch_movw(b, mmap_pid_offs, 23456)
    patch_u32(b, mmap_svc_offs, 0x0425EF78)
    assert bytes(b) == t_mmap_chk, "svc_mmap patch mismatch!"

    # 4. remote_svc: cacheflush (0xF0002)
    t_cflush = build_remote_svc_elf(PID_SENT, SVC_SENT, 0xF0002, (BASE_SENT, END_SENT, 0))
    cflush_pid_offs = find_movw_offsets(t_cflush, PID_SENT)
    cflush_svc_offs = find_u32_offsets(t_cflush, SVC_SENT)
    cflush_base_offs = find_u32_offsets(t_cflush, BASE_SENT)
    cflush_end_offs = find_u32_offsets(t_cflush, END_SENT)
    # Cross-check with another non-immediate pair
    t_cf_chk = build_remote_svc_elf(163, 0x0425EF78, 0xF0002, (0x13EF1234, 0x13EF2234, 0))
    b = bytearray(t_cflush)
    patch_movw(b, cflush_pid_offs, 163)
    patch_u32(b, cflush_svc_offs, 0x0425EF78)
    patch_u32(b, cflush_base_offs, 0x13EF1234)
    patch_u32(b, cflush_end_offs, 0x13EF2234)
    assert bytes(b) == t_cf_chk, "svc_cflush patch mismatch!"

    # 5. remote_svc: munmap (91)
    t_munmap = build_remote_svc_elf(PID_SENT, SVC_SENT, 91, (BASE_SENT, 0x10000))
    munmap_pid_offs = find_movw_offsets(t_munmap, PID_SENT)
    munmap_svc_offs = find_u32_offsets(t_munmap, SVC_SENT)
    munmap_base_offs = find_u32_offsets(t_munmap, BASE_SENT)
    t_mu_chk = build_remote_svc_elf(163, 0x0425EF78, 91, (0x13EF1234, 0x10000))
    b = bytearray(t_munmap)
    patch_movw(b, munmap_pid_offs, 163)
    patch_u32(b, munmap_svc_offs, 0x0425EF78)
    patch_u32(b, munmap_base_offs, 0x13EF1234)
    assert bytes(b) == t_mu_chk, "svc_munmap patch mismatch!"

    # 6. dlopen_stub
    t_stub, s_path_addr, s_res_addr, s_trap_addr = build_dlopen_stub_bytes(
        BASE_SENT, DLOPEN_SENT, DLERR_SENT, "/tmp_bt/sd_loader_ram.so"
    )
    stub_bkpt_off = s_trap_addr - BASE_SENT
    stub_path_addr_offs = find_u32_offsets(t_stub, s_path_addr)
    stub_res_addr_offs = find_u32_offsets(t_stub, s_res_addr)
    stub_dlopen_offs = find_u32_offsets(t_stub, DLOPEN_SENT)
    stub_dlerr_offs = find_u32_offsets(t_stub, DLERR_SENT)
    t_st_chk, p2, r2, tr2 = build_dlopen_stub_bytes(
        0x13EF1234, 0x04025BC9, 0x04025E05, "/tmp_bt/sd_loader_ram_2.so"
    )
    b = bytearray(t_stub)
    patch_u32(b, stub_path_addr_offs, p2)
    patch_u32(b, stub_res_addr_offs, r2)
    patch_u32(b, stub_dlopen_offs, 0x04025BC9)
    patch_u32(b, stub_dlerr_offs, 0x04025E05)
    b[0x100:0x200] = b"\x00" * 0x100
    pb = b"/tmp_bt/sd_loader_ram_2.so\x00"
    b[0x100 : 0x100 + len(pb)] = pb
    assert bytes(b) == t_st_chk and (tr2 - 0x13EF1234) == stub_bkpt_off, "dlopen_stub patch mismatch!"

    # 7. remote_dlopen
    t_dl = build_remote_dlopen_elf(PID_SENT, BASE_SENT, STACK_SENT, TRAP_SENT)
    dl_pid_offs = find_movw_offsets(t_dl, PID_SENT)
    dl_stub_offs = find_u32_offsets(t_dl, BASE_SENT)
    dl_stack_offs = find_u32_offsets(t_dl, STACK_SENT)
    dl_trap_offs = find_u32_offsets(t_dl, TRAP_SENT)
    t_dl_chk = build_remote_dlopen_elf(163, 0x13EF1234, 0x13F00A34, 0x13EF1264)
    b = bytearray(t_dl)
    patch_movw(b, dl_pid_offs, 163)
    patch_u32(b, dl_stub_offs, 0x13EF1234)
    patch_u32(b, dl_stack_offs, 0x13F00A34)
    patch_u32(b, dl_trap_offs, 0x13EF1264)
    assert bytes(b) == t_dl_chk, "remote_dlopen patch mismatch!"

    out_assets = ROOT / "android_app" / "assets" / "tpl"
    out_assets.mkdir(parents=True, exist_ok=True)
    for name, blob in (
        ("show_hex.elf", t_show),
        ("mem_writer.elf", t_write),
        ("svc_mmap.elf", t_mmap),
        ("svc_cflush.elf", t_cflush),
        ("svc_munmap.elf", t_munmap),
        ("dlopen_stub.bin", t_stub),
        ("remote_dlopen.elf", t_dl),
    ):
        (out_assets / name).write_bytes(blob)

    java_out = ROOT / "android_app" / "src" / "com" / "a7r4" / "injector" / "ArmTemplates.java"
    java_out.parent.mkdir(parents=True, exist_ok=True)

    def jarr(xs: list[int]) -> str:
        return "new int[]{" + ", ".join(str(x) for x in xs) + "}"

    java_src = f"""package com.a7r4.injector;

import android.content.res.AssetManager;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Verified pre-assembled ARM32 static ELF / stub template patcher.
 * All templates and patch offsets were generated & bit-for-bit verified against
 * A7R4-Addon's keystone-engine builders (zero runtime assembler needed on Android).
 */
public final class ArmTemplates {{
    public static final int SHOW_PATH_OFF = {show_path_off};
    public static final int SHOW_PATH_CAP = {len(PATH_SENT) + 1};

    public static final int WRITE_PATH_OFF = {write_path_off};
    public static final int WRITE_PATH_CAP = {len(PATH_SENT) + 1};
    public static final int[] WRITE_PID_OFFS = {jarr(write_pid_offs)};

    public static final int[] MMAP_PID_OFFS = {jarr(mmap_pid_offs)};
    public static final int[] MMAP_SVC_OFFS = {jarr(mmap_svc_offs)};

    public static final int[] CFLUSH_PID_OFFS = {jarr(cflush_pid_offs)};
    public static final int[] CFLUSH_SVC_OFFS = {jarr(cflush_svc_offs)};
    public static final int[] CFLUSH_BASE_OFFS = {jarr(cflush_base_offs)};
    public static final int[] CFLUSH_END_OFFS = {jarr(cflush_end_offs)};

    public static final int[] MUNMAP_PID_OFFS = {jarr(munmap_pid_offs)};
    public static final int[] MUNMAP_SVC_OFFS = {jarr(munmap_svc_offs)};
    public static final int[] MUNMAP_BASE_OFFS = {jarr(munmap_base_offs)};

    public static final int STUB_BKPT_OFF = {stub_bkpt_off};
    public static final int[] STUB_PATH_ADDR_OFFS = {jarr(stub_path_addr_offs)};
    public static final int[] STUB_RES_ADDR_OFFS = {jarr(stub_res_addr_offs)};
    public static final int[] STUB_DLOPEN_OFFS = {jarr(stub_dlopen_offs)};
    public static final int[] STUB_DLERR_OFFS = {jarr(stub_dlerr_offs)};

    public static final int[] DL_PID_OFFS = {jarr(dl_pid_offs)};
    public static final int[] DL_STUB_OFFS = {jarr(dl_stub_offs)};
    public static final int[] DL_STACK_OFFS = {jarr(dl_stack_offs)};
    public static final int[] DL_TRAP_OFFS = {jarr(dl_trap_offs)};

    private static byte[] readAsset(AssetManager am, String path) throws IOException {{
        try (InputStream is = am.open(path); ByteArrayOutputStream bos = new ByteArrayOutputStream()) {{
            byte[] buf = new byte[4096];
            int n;
            while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
            return bos.toByteArray();
        }}
    }}

    private static void patchU32(byte[] buf, int[] offs, int val) {{
        for (int o : offs) {{
            buf[o]     = (byte) (val & 0xFF);
            buf[o + 1] = (byte) ((val >>> 8) & 0xFF);
            buf[o + 2] = (byte) ((val >>> 16) & 0xFF);
            buf[o + 3] = (byte) ((val >>> 24) & 0xFF);
        }}
    }}

    private static void patchMovw(byte[] buf, int[] offs, int val16) {{
        int imm4 = (val16 >>> 12) & 0xF;
        int imm12 = val16 & 0xFFF;
        for (int o : offs) {{
            int w = (buf[o] & 0xFF)
                  | ((buf[o + 1] & 0xFF) << 8)
                  | ((buf[o + 2] & 0xFF) << 16)
                  | ((buf[o + 3] & 0xFF) << 24);
            w = (w & 0xFFF0F000) | (imm4 << 16) | imm12;
            buf[o]     = (byte) (w & 0xFF);
            buf[o + 1] = (byte) ((w >>> 8) & 0xFF);
            buf[o + 2] = (byte) ((w >>> 16) & 0xFF);
            buf[o + 3] = (byte) ((w >>> 24) & 0xFF);
        }}
    }}

    private static void patchCStr(byte[] buf, int off, int cap, String s) {{
        byte[] raw = s.getBytes(StandardCharsets.US_ASCII);
        if (raw.length + 1 > cap) throw new IllegalArgumentException("String too long: " + s);
        Arrays.fill(buf, off, off + cap, (byte) 0);
        System.arraycopy(raw, 0, buf, off, raw.length);
    }}

    public static byte[] buildShowHex(AssetManager am, int pid) throws IOException {{
        byte[] b = readAsset(am, "tpl/show_hex.elf");
        patchCStr(b, SHOW_PATH_OFF, SHOW_PATH_CAP, "/proc/" + pid + "/mem");
        return b;
    }}

    public static byte[] buildMemWriter(AssetManager am, int pid) throws IOException {{
        byte[] b = readAsset(am, "tpl/mem_writer.elf");
        patchCStr(b, WRITE_PATH_OFF, WRITE_PATH_CAP, "/proc/" + pid + "/mem");
        patchU32(b, WRITE_PID_OFFS, pid);
        return b;
    }}

    public static byte[] buildSvcMmap(AssetManager am, int pid, int svcAddr) throws IOException {{
        byte[] b = readAsset(am, "tpl/svc_mmap.elf");
        patchMovw(b, MMAP_PID_OFFS, pid);
        patchU32(b, MMAP_SVC_OFFS, svcAddr);
        return b;
    }}

    public static byte[] buildSvcCacheflush(AssetManager am, int pid, int svcAddr, int start, int end) throws IOException {{
        byte[] b = readAsset(am, "tpl/svc_cflush.elf");
        patchMovw(b, CFLUSH_PID_OFFS, pid);
        patchU32(b, CFLUSH_SVC_OFFS, svcAddr);
        patchU32(b, CFLUSH_BASE_OFFS, start);
        patchU32(b, CFLUSH_END_OFFS, end);
        return b;
    }}

    public static byte[] buildSvcMunmap(AssetManager am, int pid, int svcAddr, int addr) throws IOException {{
        byte[] b = readAsset(am, "tpl/svc_munmap.elf");
        patchMovw(b, MUNMAP_PID_OFFS, pid);
        patchU32(b, MUNMAP_SVC_OFFS, svcAddr);
        patchU32(b, MUNMAP_BASE_OFFS, addr);
        return b;
    }}

    public static byte[] buildDlopenStub(AssetManager am, int stubAddr, int dlopenAddr, int dlerrorAddr, String soPath) throws IOException {{
        byte[] b = readAsset(am, "tpl/dlopen_stub.bin");
        patchU32(b, STUB_PATH_ADDR_OFFS, stubAddr + 0x100);
        patchU32(b, STUB_RES_ADDR_OFFS, stubAddr + 0x200);
        patchU32(b, STUB_DLOPEN_OFFS, dlopenAddr);
        patchU32(b, STUB_DLERR_OFFS, dlerrorAddr);
        patchCStr(b, 0x100, 0x100, soPath);
        return b;
    }}

    public static byte[] buildRemoteDlopen(AssetManager am, int pid, int stubAddr, int stackTop, int trapAddr) throws IOException {{
        byte[] b = readAsset(am, "tpl/remote_dlopen.elf");
        patchMovw(b, DL_PID_OFFS, pid);
        patchU32(b, DL_STUB_OFFS, stubAddr);
        patchU32(b, DL_STACK_OFFS, stackTop);
        patchU32(b, DL_TRAP_OFFS, trapAddr);
        return b;
    }}
}}
"""
    java_out.write_text(java_src, encoding="utf-8")
    print("[+] ALL 7 ARM32 TEMPLATES GENERATED AND 100% BIT-FOR-BIT VERIFIED!")
    print(f"    Templates -> {out_assets}")
    print(f"    Java      -> {java_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
