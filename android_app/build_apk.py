#!/usr/bin/env python3
"""Build, align, sign, and verify A7R4-Injector.apk using JDK + Android 34 build-tools."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "android_app"
SDK = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or (ROOT / "android-sdk"))
ANDROID_JAR = SDK / "platforms" / "android-34" / "android.jar"
BT = next((p for p in [SDK / "build-tools" / "34.0.0", SDK / "build-tools" / "android-14"] if p.is_dir()), SDK / "build-tools" / "34.0.0")
AAPT2 = BT / "aapt2.exe"
D8 = BT / "d8.bat"
ZIPALIGN = BT / "zipalign.exe"
APKSIGNER = BT / "apksigner.bat"

BUILD = APP / "build"
GEN = BUILD / "gen"
OBJ = BUILD / "obj"
RES_ZIP = BUILD / "res.zip"
DEX_DIR = BUILD / "dex"
KEYSTORE = APP / "a7r4_debug.jks"
OUT_APK = ROOT / "A7R4-Injector-V3.2.3.apk"


def run(cmd: list[str], cwd: Path | None = None) -> None:
    print("[*] " + " ".join(str(c) for c in cmd))
    r = subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None)
    if r.returncode != 0:
        raise SystemExit(r.returncode)


def main() -> int:
    for p in (ANDROID_JAR, AAPT2, D8, ZIPALIGN, APKSIGNER):
        if not p.is_file():
            raise FileNotFoundError(f"Missing Android tool: {p}")

    if BUILD.exists():
        shutil.rmtree(BUILD)
    for d in (GEN, OBJ, DEX_DIR):
        d.mkdir(parents=True, exist_ok=True)

    # 1. Compile Android resources with aapt2
    run([AAPT2, "compile", "--dir", APP / "res", "-o", RES_ZIP])

    # 2. Link resources + assets + manifest into base APK and generate R.java
    unaligned = BUILD / "unaligned.apk"
    run([
        AAPT2, "link",
        "-I", ANDROID_JAR,
        "--manifest", APP / "AndroidManifest.xml",
        "-A", APP / "assets",
        "--java", GEN,
        "-o", unaligned,
        RES_ZIP,
    ])

    # 3. Compile Java sources (target Java 8 bytecode for maximum d8 compatibility)
    java_files = sorted(APP.glob("src/**/*.java")) + sorted(GEN.glob("**/*.java"))
    run([
        "javac",
        "--release", "8",
        "-encoding", "UTF-8",
        "-cp", str(ANDROID_JAR),
        "-d", str(OBJ),
        *[str(f) for f in java_files],
    ])

    # 3b. Cross-verify SonyCrypto.sha1Faulty on JVM against pmca Python reference!
    sys.path.insert(0, str(ROOT / "toolkit" / "vendor"))
    from pmca.usb import constants, crypto
    ref = crypto.sha1_faulty(b"SonyA7R4TestPayload1234567890" + constants.senserKeysSha1[0]).hex()
    test_java = BUILD / "TestCrypto.java"
    test_java.write_text(
        """
import com.a7r4.injector.SonyCrypto;
import java.nio.charset.StandardCharsets;
public class TestCrypto {
    public static void main(String[] args) {
        byte[] a = "SonyA7R4TestPayload1234567890".getBytes(StandardCharsets.US_ASCII);
        byte[] b = SonyCrypto.SENSER_KEYS_SHA1[0];
        byte[] m = new byte[a.length + b.length];
        System.arraycopy(a, 0, m, 0, a.length);
        System.arraycopy(b, 0, m, a.length, b.length);
        System.out.println(SonyCrypto.toHex(SonyCrypto.sha1Faulty(m)));
    }
}
""",
        encoding="utf-8",
    )
    run(["javac", "--release", "11", "-cp", str(OBJ), "-d", str(BUILD), str(test_java)])
    got = subprocess.check_output(["java", "-cp", f"{OBJ};{BUILD}", "TestCrypto"], text=True).strip()
    assert got == ref, f"SonyCrypto.sha1Faulty mismatch! got={got} want={ref}"
    print(f"[+] JVM SonyCrypto.sha1Faulty BIT-FOR-BIT VERIFIED: {got}")

    # 4. Dex with d8
    class_files = sorted(OBJ.glob("**/*.class"))
    run([
        "cmd", "/c", str(D8),
        "--min-api", "26",
        "--lib", str(ANDROID_JAR),
        "--output", str(DEX_DIR),
        *[str(f) for f in class_files],
    ])

    # 5. Add classes.dex into unaligned.apk
    with zipfile.ZipFile(unaligned, "a", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(DEX_DIR / "classes.dex", "classes.dex")

    # 6. Zipalign
    aligned = BUILD / "aligned.apk"
    run([ZIPALIGN, "-f", "-p", "4", unaligned, aligned])

    # 7. Create signing key (if not exists) & sign with apksigner (v1 + v2 + v3)
    if not KEYSTORE.is_file():
        run([
            "keytool", "-genkeypair", "-v",
            "-keystore", KEYSTORE,
            "-storepass", "a7r4addon",
            "-keypass", "a7r4addon",
            "-alias", "a7r4",
            "-keyalg", "RSA", "-keysize", "2048",
            "-validity", "10000",
            "-dname", "CN=A7R4 Injector, OU=Local, O=Personal, C=CN",
        ])

    run([
        "cmd", "/c", str(APKSIGNER), "sign",
        "--ks", str(KEYSTORE),
        "--ks-pass", "pass:a7r4addon",
        "--key-pass", "pass:a7r4addon",
        "--ks-key-alias", "a7r4",
        "--out", str(OUT_APK),
        str(aligned),
    ])

    # 8. Verify APK signature
    run(["cmd", "/c", str(APKSIGNER), "verify", "--verbose", str(OUT_APK)])
    print(f"\n[+] SUCCESS! Signed APK -> {OUT_APK} ({OUT_APK.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
