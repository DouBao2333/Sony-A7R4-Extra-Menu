package com.a7r4.injector;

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
public final class ArmTemplates {
    public static final int SHOW_PATH_OFF = 988;
    public static final int SHOW_PATH_CAP = 19;

    public static final int WRITE_PATH_OFF = 1484;
    public static final int WRITE_PATH_CAP = 19;
    public static final int[] WRITE_PID_OFFS = new int[]{1416, 1420, 1428, 1436, 1440, 1444, 1448, 1452};

    public static final int[] MMAP_PID_OFFS = new int[]{304, 352, 408, 456, 596, 632, 676, 720, 764, 812, 844, 908, 1028, 1104, 1128};
    public static final int[] MMAP_SVC_OFFS = new int[]{1252};

    public static final int[] CFLUSH_PID_OFFS = new int[]{304, 352, 408, 456, 572, 608, 652, 696, 740, 788, 820, 884, 1004, 1080, 1104};
    public static final int[] CFLUSH_SVC_OFFS = new int[]{1228};
    public static final int[] CFLUSH_BASE_OFFS = new int[]{1236};
    public static final int[] CFLUSH_END_OFFS = new int[]{1240};

    public static final int[] MUNMAP_PID_OFFS = new int[]{304, 352, 408, 456, 564, 600, 644, 688, 732, 780, 812, 876, 996, 1072, 1096};
    public static final int[] MUNMAP_SVC_OFFS = new int[]{1220};
    public static final int[] MUNMAP_BASE_OFFS = new int[]{1228};

    public static final int STUB_BKPT_OFF = 52;
    public static final int[] STUB_PATH_ADDR_OFFS = new int[]{56};
    public static final int[] STUB_RES_ADDR_OFFS = new int[]{64};
    public static final int[] STUB_DLOPEN_OFFS = new int[]{60};
    public static final int[] STUB_DLERR_OFFS = new int[]{68};

    public static final int[] DL_PID_OFFS = new int[]{304, 352, 468, 500, 540, 608, 640, 704, 748, 792, 816};
    public static final int[] DL_STUB_OFFS = new int[]{944};
    public static final int[] DL_STACK_OFFS = new int[]{940};
    public static final int[] DL_TRAP_OFFS = new int[]{952};

    private static byte[] readAsset(AssetManager am, String path) throws IOException {
        try (InputStream is = am.open(path); ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
            byte[] buf = new byte[4096];
            int n;
            while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
            return bos.toByteArray();
        }
    }

    private static void patchU32(byte[] buf, int[] offs, int val) {
        for (int o : offs) {
            buf[o]     = (byte) (val & 0xFF);
            buf[o + 1] = (byte) ((val >>> 8) & 0xFF);
            buf[o + 2] = (byte) ((val >>> 16) & 0xFF);
            buf[o + 3] = (byte) ((val >>> 24) & 0xFF);
        }
    }

    private static void patchMovw(byte[] buf, int[] offs, int val16) {
        int imm4 = (val16 >>> 12) & 0xF;
        int imm12 = val16 & 0xFFF;
        for (int o : offs) {
            int w = (buf[o] & 0xFF)
                  | ((buf[o + 1] & 0xFF) << 8)
                  | ((buf[o + 2] & 0xFF) << 16)
                  | ((buf[o + 3] & 0xFF) << 24);
            w = (w & 0xFFF0F000) | (imm4 << 16) | imm12;
            buf[o]     = (byte) (w & 0xFF);
            buf[o + 1] = (byte) ((w >>> 8) & 0xFF);
            buf[o + 2] = (byte) ((w >>> 16) & 0xFF);
            buf[o + 3] = (byte) ((w >>> 24) & 0xFF);
        }
    }

    private static void patchCStr(byte[] buf, int off, int cap, String s) {
        byte[] raw = s.getBytes(StandardCharsets.US_ASCII);
        if (raw.length + 1 > cap) throw new IllegalArgumentException("String too long: " + s);
        Arrays.fill(buf, off, off + cap, (byte) 0);
        System.arraycopy(raw, 0, buf, off, raw.length);
    }

    public static byte[] buildShowHex(AssetManager am, int pid) throws IOException {
        byte[] b = readAsset(am, "tpl/show_hex.elf");
        patchCStr(b, SHOW_PATH_OFF, SHOW_PATH_CAP, "/proc/" + pid + "/mem");
        return b;
    }

    public static byte[] buildMemWriter(AssetManager am, int pid) throws IOException {
        byte[] b = readAsset(am, "tpl/mem_writer.elf");
        patchCStr(b, WRITE_PATH_OFF, WRITE_PATH_CAP, "/proc/" + pid + "/mem");
        patchU32(b, WRITE_PID_OFFS, pid);
        return b;
    }

    public static byte[] buildSvcMmap(AssetManager am, int pid, int svcAddr) throws IOException {
        byte[] b = readAsset(am, "tpl/svc_mmap.elf");
        patchMovw(b, MMAP_PID_OFFS, pid);
        patchU32(b, MMAP_SVC_OFFS, svcAddr);
        return b;
    }

    public static byte[] buildSvcCacheflush(AssetManager am, int pid, int svcAddr, int start, int end) throws IOException {
        byte[] b = readAsset(am, "tpl/svc_cflush.elf");
        patchMovw(b, CFLUSH_PID_OFFS, pid);
        patchU32(b, CFLUSH_SVC_OFFS, svcAddr);
        patchU32(b, CFLUSH_BASE_OFFS, start);
        patchU32(b, CFLUSH_END_OFFS, end);
        return b;
    }

    public static byte[] buildSvcMunmap(AssetManager am, int pid, int svcAddr, int addr) throws IOException {
        byte[] b = readAsset(am, "tpl/svc_munmap.elf");
        patchMovw(b, MUNMAP_PID_OFFS, pid);
        patchU32(b, MUNMAP_SVC_OFFS, svcAddr);
        patchU32(b, MUNMAP_BASE_OFFS, addr);
        return b;
    }

    public static byte[] buildDlopenStub(AssetManager am, int stubAddr, int dlopenAddr, int dlerrorAddr, String soPath) throws IOException {
        byte[] b = readAsset(am, "tpl/dlopen_stub.bin");
        patchU32(b, STUB_PATH_ADDR_OFFS, stubAddr + 0x100);
        patchU32(b, STUB_RES_ADDR_OFFS, stubAddr + 0x200);
        patchU32(b, STUB_DLOPEN_OFFS, dlopenAddr);
        patchU32(b, STUB_DLERR_OFFS, dlerrorAddr);
        patchCStr(b, 0x100, 0x100, soPath);
        return b;
    }

    public static byte[] buildRemoteDlopen(AssetManager am, int pid, int stubAddr, int stackTop, int trapAddr) throws IOException {
        byte[] b = readAsset(am, "tpl/remote_dlopen.elf");
        patchMovw(b, DL_PID_OFFS, pid);
        patchU32(b, DL_STUB_OFFS, stubAddr);
        patchU32(b, DL_STACK_OFFS, stackTop);
        patchU32(b, DL_TRAP_OFFS, trapAddr);
        return b;
    }
}
