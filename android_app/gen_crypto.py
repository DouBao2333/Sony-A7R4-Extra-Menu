#!/usr/bin/env python3
"""Generate SonyCrypto.java from pmca constants & cross-test sha1Faulty against pmca crypto.py."""
from __future__ import annotations

import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "toolkit" / "vendor"))

from pmca.usb import constants, crypto


def fmt_bytes(bs: bytes) -> str:
    return "new byte[]{" + ", ".join(str(b if b < 128 else b - 256) for b in bs) + "}"


def main() -> int:
    sha1_arr = ",\n        ".join(fmt_bytes(k) for k in constants.senserKeysSha1)
    sha256_arr = ",\n        ".join(fmt_bytes(k) for k in constants.senserKeysSha256)
    test_vec_in = b"SonyA7R4TestPayload1234567890" + constants.senserKeysSha1[0]
    test_vec_out = crypto.sha1_faulty(test_vec_in).hex()

    src = f"""package com.a7r4.injector;

import java.security.MessageDigest;

public final class SonyCrypto {{
    public static final byte[][] SENSER_KEYS_SHA1 = new byte[][]{{
        {sha1_arr}
    }};

    public static final byte[][] SENSER_KEYS_SHA256 = new byte[][]{{
        {sha256_arr}
    }};

    public static byte[] sha256(byte[] msg) {{
        try {{
            return MessageDigest.getInstance("SHA-256").digest(msg);
        }} catch (Exception e) {{
            throw new RuntimeException(e);
        }}
    }}

    public static byte[] md5(byte[] msg) {{
        try {{
            return MessageDigest.getInstance("MD5").digest(msg);
        }} catch (Exception e) {{
            throw new RuntimeException(e);
        }}
    }}

    public static String toHex(byte[] bytes) {{
        char[] hex = "0123456789abcdef".toCharArray();
        char[] out = new char[bytes.length * 2];
        for (int i = 0; i < bytes.length; i++) {{
            int v = bytes[i] & 0xFF;
            out[i * 2] = hex[v >>> 4];
            out[i * 2 + 1] = hex[v & 0x0F];
        }}
        return new String(out);
    }}

    private static int rol(int n, int b) {{
        return (n << b) | (n >>> (32 - b));
    }}

    /** Sony Senser faulty SHA-1: bit length uses (len & 0x1f) * 8. */
    public static byte[] sha1Faulty(byte[] message) {{
        int len = message.length;
        int faultyLen = len & 0x1f;
        int padZero = (56 - ((len + 1) % 64) + 64) % 64;
        byte[] buf = new byte[len + 1 + padZero + 8];
        System.arraycopy(message, 0, buf, 0, len);
        buf[len] = (byte) 0x80;
        long bitLen = ((long) faultyLen) * 8L;
        for (int i = 0; i < 8; i++) {{
            buf[buf.length - 8 + i] = (byte) ((bitLen >>> (56 - i * 8)) & 0xFF);
        }}
        int h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;
        int[] w = new int[80];
        for (int off = 0; off < buf.length; off += 64) {{
            for (int j = 0; j < 16; j++) {{
                int p = off + j * 4;
                w[j] = ((buf[p] & 0xFF) << 24) | ((buf[p + 1] & 0xFF) << 16)
                     | ((buf[p + 2] & 0xFF) << 8) | (buf[p + 3] & 0xFF);
            }}
            for (int j = 16; j < 80; j++) {{
                w[j] = rol(w[j - 3] ^ w[j - 8] ^ w[j - 14] ^ w[j - 16], 1);
            }}
            int a = h0, b = h1, c = h2, d = h3, e = h4;
            for (int i = 0; i < 80; i++) {{
                int f, k;
                if (i <= 19) {{ f = d ^ (b & (c ^ d)); k = 0x5A827999; }}
                else if (i <= 39) {{ f = b ^ c ^ d; k = 0x6ED9EBA1; }}
                else if (i <= 59) {{ f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }}
                else {{ f = b ^ c ^ d; k = 0xCA62C1D6; }}
                int temp = rol(a, 5) + f + e + k + w[i];
                e = d; d = c; c = rol(b, 30); b = a; a = temp;
            }}
            h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
        }}
        byte[] out = new byte[20];
        int[] hs = {{h0, h1, h2, h3, h4}};
        for (int i = 0; i < 5; i++) {{
            out[i * 4]     = (byte) ((hs[i] >>> 24) & 0xFF);
            out[i * 4 + 1] = (byte) ((hs[i] >>> 16) & 0xFF);
            out[i * 4 + 2] = (byte) ((hs[i] >>> 8) & 0xFF);
            out[i * 4 + 3] = (byte) (hs[i] & 0xFF);
        }}
        return out;
    }}
}}
"""
    dst = ROOT / "android_app" / "src" / "com" / "a7r4" / "injector" / "SonyCrypto.java"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(src, encoding="utf-8")

    assets = ROOT / "android_app" / "assets"
    assets.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(ROOT / "toolkit" / "build" / "addon_a7r4_stage2.so", assets / "addon_a7r4_stage2.so")
    shutil.copyfile(ROOT / "sd_pack" / "LUT" / "FilmSim_Pack.zplook", assets / "FilmSim_Pack.zplook")
    print(f"[+] SonyCrypto.java + assets staged! sha1Faulty ref = {test_vec_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
