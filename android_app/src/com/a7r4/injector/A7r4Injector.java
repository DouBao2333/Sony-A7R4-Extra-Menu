package com.a7r4.injector;

import android.content.res.AssetManager;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Pure-RAM A7R4 (ILCE-7RM4 FW 1.20) injector matching A7R4-Addon/toolkit/tools/inject_sd_loader.py.
 * Never writes to Flash; all payloads reside in /tmp_bt tmpfs.
 */
public final class A7r4Injector {
    public interface Logger {
        void log(String msg);
    }

    // Verified ILCE-7RM4 FW 1.20 offsets (from toolkit/profiles/a7r4_v120.json)
    private static final String LIBC_SUFFIX = "/libc-2.11.2.so";
    private static final String LIBDL_SUFFIX = "/libdl-2.11.2.so";
    private static final int LIBC_SVC_OFF = 0x00024F78;
    private static final int LIBDL_DLOPEN_OFF = 0x00000BC9;
    private static final int LIBDL_DLERROR_OFF = 0x00000E05;
    private static final String DEFAULT_OPTS =
            "parse=1 trigger=1 syssnd=0 mode=3 preview=0 refresh=1 sdscan=1 calib=1 adf=1";

    private static final Pattern SUMMARY_PAT = Pattern.compile(
            "A7R4_SELFTEST_PASS|A7R4_CHK_BAD=.*|SDK_SFX_INSTALL_OK|A7R4_SFX_SEL=.*|A7R4_MASK_INSTALLED=.*|"
                    + "A7R4_PBCTX_INSTALLED=.*|A7R4_GESTURE_ON=.*|SDK_TAB7_INSTALLED=.*|"
                    + "A7R4_TAB7_INSTALL_RC=.*|SDK_KMOD=.*|A7R4_LUT_.*|SDK_LUT_.*|LUTDBG_ABI=.*|A7R4_CFG_.*|A7R4_WIFI_.*");

    public static final class InjectConfig {
        public boolean pushBuiltinLut = true;
        public boolean autoEnableLut = true;
        public int sfxMode = 3;   // 0=off, 1=mech, 2=eshut, 3=both
        public int sfxVol = 2;    // 0=low, 1=mid, 2=high
        public int sfxSel = 0;    // 0=auto, 1..16=specific SD wav index
    }

    private static byte[] readAsset(AssetManager am, String name) throws IOException {
        try (InputStream is = am.open(name); ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
            byte[] buf = new byte[8192];
            int n;
            while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
            return bos.toByteArray();
        }
    }

    public static void ensureTerminalReady(SonyUsbSenser dev, boolean forceAuth, Logger log) throws IOException {
        dev.drainTerminal();
        boolean alreadyReady = false;
        if (!forceAuth) {
            try {
                String pong = dev.shellCommand("echo PING", 1800);
                if (pong.contains("PING")) {
                    // Verify EP0 Senser command pipe is also authenticated & responsive
                    dev.setTerminalEnable(true);
                    log.log("[+] Service 终端与文件通道均已就绪");
                    alreadyReady = true;
                }
            } catch (Exception ignored) {
                log.log("[*] EP0 文件通道尚未认证，执行 Service Mode 握手...");
            }
        }
        if (!alreadyReady) {
            log.log("[*] 正在进行 Service Mode (054C:0336) 认证握手...");
            dev.senserAuthStart();
            dev.authenticate();
            dev.setTerminalEnable(true);
            try { Thread.sleep(450); } catch (InterruptedException ignored) {}
            dev.drainTerminal();
            String pong = dev.shellCommand("echo PING", 3000);
            if (!pong.contains("PING")) {
                throw new IOException("无法激活 Service 终端");
            }
            log.log("[+] Service Mode 认证完成，终端与文件通道已就绪");
        }
    }

    private static void validateArm32So(byte[] data) throws IOException {
        if (data.length < 52 || data.length > 4 * 1024 * 1024) {
            throw new IOException("addon.so 大小异常: " + data.length + " bytes");
        }
        if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F'
                || data[4] != 1 || data[5] != 1) {
            throw new IOException("不是有效的 ELF32 小端共享库");
        }
        int eType = (data[16] & 0xFF) | ((data[17] & 0xFF) << 8);
        int eMach = (data[18] & 0xFF) | ((data[19] & 0xFF) << 8);
        if (eType != 3 || eMach != 40) {
            throw new IOException("不是 ARM32 ET_DYN .so (type=" + eType + ", machine=" + eMach + ")");
        }
    }

    private static void uploadTmpbt(SonyUsbSenser dev, String remotePath, byte[] data, boolean exec)
            throws IOException {
        String wantMd5 = SonyCrypto.toHex(SonyCrypto.md5(data));
        String cur = dev.shellCommand("if [ -f " + remotePath + " ]; then /bin/busybox md5sum " + remotePath + "; fi", 8000).trim();
        if (!cur.startsWith(wantMd5)) {
            dev.writeFile(remotePath, data);
            String got = dev.shellCommand("/bin/busybox md5sum " + remotePath, 10000).trim();
            if (!got.startsWith(wantMd5)) {
                throw new IOException("上传 MD5 校验失败: " + remotePath + " (" + got + ")");
            }
        }
        if (exec) {
            String rc = dev.shellCommand("/bin/busybox chmod 700 " + remotePath + "; echo RC_$?", 5000);
            if (!rc.contains("RC_0")) {
                throw new IOException("chmod 700 失败: " + rc);
            }
        }
    }

    private static void checkTmpbtSpace(SonyUsbSenser dev, Logger log) throws IOException {
        String mounts = dev.shellCommand("/bin/busybox grep ' /tmp_bt ' /proc/mounts", 5000).trim();
        if (mounts.contains(" tmpfs ")) {
            dev.shellCommand("mount -o remount,size=16M /tmp_bt", 5000);
        } else if (mounts.isEmpty()) {
            String dirOk = dev.shellCommand("if [ -d /tmp_bt ]; then echo DIR_OK; fi", 5000);
            if (!dirOk.contains("DIR_OK")) {
                throw new IOException("/tmp_bt 目录不存在，中止操作");
            }
            log.log("[*] 挂载 16M 纯内存 tmpfs -> /tmp_bt");
            dev.shellCommand("mount -t tmpfs -o size=16M none /tmp_bt", 5000);
            mounts = dev.shellCommand("/bin/busybox grep ' /tmp_bt ' /proc/mounts", 5000).trim();
            if (!mounts.contains(" tmpfs ")) {
                throw new IOException("挂载 /tmp_bt 失败: " + mounts);
            }
        } else {
            throw new IOException("/tmp_bt 不是 tmpfs，拒绝写入: " + mounts);
        }
    }

    private static int parseMapRxBase(String maps, String suffix) {
        for (String line : maps.split("\n")) {
            String[] parts = line.trim().split("\\s+");
            if (parts.length >= 6 && parts[parts.length - 1].endsWith(suffix) && "r-xp".equals(parts[1])) {
                int dash = parts[0].indexOf('-');
                if (dash > 0) {
                    return (int) Long.parseLong(parts[0].substring(0, dash), 16);
                }
            }
        }
        return 0;
    }

    private static int parseSyscallResult(String text) throws IOException {
        Matcher m = Pattern.compile("(?:^|\\s)([a-f0-9]{8})\\s+SVC_RC_0\\s*$").matcher(text.trim());
        if (!m.find()) {
            throw new IOException("远程 syscall 失败: " + text.trim());
        }
        long val = Long.parseLong(m.group(1), 16);
        if (val >= 0xFFFFF001L) {
            throw new IOException("远程 syscall errno=" + ((1L << 32) - val));
        }
        return (int) val;
    }

    private static int readU32Le(SonyUsbSenser dev, String reader, int addr) throws IOException {
        String cmd = String.format(Locale.US, "%s 0x%x 8", reader, addr & 0xFFFFFFFFL);
        String hex = dev.shellCommand(cmd, 8000).replaceAll("\\s+", "");
        if (hex.length() < 16) {
            throw new IOException("读取内存返回值过短: " + hex);
        }
        int b0 = Integer.parseInt(hex.substring(0, 2), 16);
        int b1 = Integer.parseInt(hex.substring(2, 4), 16);
        int b2 = Integer.parseInt(hex.substring(4, 6), 16);
        int b3 = Integer.parseInt(hex.substring(6, 8), 16);
        return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    }

    public static void inject(
            SonyUsbSenser dev,
            AssetManager am,
            byte[] customSoBytes,
            InjectConfig cfg,
            boolean forceAuth,
            Logger log
    ) throws IOException {
        byte[] soBytes = (customSoBytes != null) ? customSoBytes : readAsset(am, "addon_a7r4_stage2.so");
        validateArm32So(soBytes);
        log.log(String.format(Locale.US, "[*] 载荷就绪: %d bytes (ARM32 ET_DYN)", soBytes.length));

        ensureTerminalReady(dev, forceAuth, log);
        dev.shellCommand("echo -n 'keepalive' > /sys/power/wake_lock 2>/dev/null || true", 5000);
        checkTmpbtSpace(dev, log);

        // Cleanly quit previous addon instance if already running
        String hasOld = dev.shellCommand("if [ -f /tmp_bt/a7r4_addon.log ]; then echo YES; fi", 4000);
        if (hasOld.contains("YES")) {
            log.log("[*] 检测到已运行旧实例，发送自卸信号...");
            dev.shellCommand("rm -f /tmp_bt/addon_quit; /bin/busybox touch /tmp_bt/addon_quit", 4000);
            try { Thread.sleep(1500); } catch (InterruptedException ignored) {}
            dev.shellCommand("rm -f /tmp_bt/addon_quit", 4000);
        }

        if (cfg.pushBuiltinLut) {
            byte[] lutBytes = readAsset(am, "FilmSim_Pack.zplook");
            uploadTmpbt(dev, "/tmp_bt/a7r4_looks.zplook", lutBytes, false);
            log.log("[+] 已同步内置胶片模拟 LUT 包到内存");
        }

        String pidRaw = dev.shellCommand("/bin/busybox pidof im.elf", 5000).trim();
        String[] pidTokens = pidRaw.split("\\s+");
        if (pidTokens.length != 1 || !pidTokens[0].matches("\\d+")) {
            throw new IOException("无法获取唯一的 im.elf PID: " + pidRaw);
        }
        int pid = Integer.parseInt(pidTokens[0]);
        log.log("[*] im.elf PID = " + pid);

        String maps = dev.shellCommand("cat /proc/" + pid + "/maps", 15000);
        int libcBase = parseMapRxBase(maps, LIBC_SUFFIX);
        int libdlBase = parseMapRxBase(maps, LIBDL_SUFFIX);
        if (libcBase == 0 || libdlBase == 0) {
            throw new IOException("未找到 libc-2.11.2.so / libdl-2.11.2.so（请确认机身是 A7R4 FW 1.20）");
        }
        log.log(String.format(Locale.US, "[*] libc=0x%08x, libdl=0x%08x",
                libcBase & 0xFFFFFFFFL, libdlBase & 0xFFFFFFFFL));

        String targetSo = null;
        for (int idx = 1; idx < 32; idx++) {
            String cand = (idx == 1) ? "/tmp_bt/sd_loader_ram.so" : ("/tmp_bt/sd_loader_ram_" + idx + ".so");
            if (!maps.contains(cand)) {
                targetSo = cand;
                break;
            }
        }
        if (targetSo == null) {
            throw new IOException("本轮开机热加载槽位已满，请重启相机后再注入");
        }

        String reader = "/tmp_bt/sdk_show_hex";
        String writer = "/tmp_bt/sdk_mem_writer";
        uploadTmpbt(dev, reader, ArmTemplates.buildShowHex(am, pid), true);
        uploadTmpbt(dev, writer, ArmTemplates.buildMemWriter(am, pid), true);

        StringBuilder opts = new StringBuilder();
        opts.append("parse=1 trigger=1 syssnd=0 preview=0 refresh=1 sdscan=1 calib=1 adf=1");
        opts.append(" mode=").append(cfg.sfxMode);
        opts.append(" vol=").append(cfg.sfxVol);
        if (cfg.sfxSel > 0) {
            opts.append(" sel=").append(cfg.sfxSel);
        }
        if (cfg.autoEnableLut) {
            opts.append(" lut=1");
        }
        String optsStr = opts.toString();
        log.log("[*] 启动参数: " + optsStr);
        dev.shellCommand(": > /tmp_bt/a7r4_addon.log 2>/dev/null; echo '" + optsStr + "' > /tmp_bt/a7r4_opts", 5000);
        log.log("[*] 正在上传扩展包 -> " + targetSo + " ...");
        uploadTmpbt(dev, targetSo, soBytes, true);

        int svcAddr = libcBase + LIBC_SVC_OFF;
        uploadTmpbt(dev, "/tmp_bt/sdk_mmap", ArmTemplates.buildSvcMmap(am, pid, svcAddr), true);
        int allocBase = parseSyscallResult(dev.shellCommand("/tmp_bt/sdk_mmap; echo SVC_RC_$?", 12000));
        if (allocBase == 0 || (allocBase & 0xFFF) != 0) {
            throw new IOException(String.format(Locale.US, "远程 mmap 返回异常地址: 0x%08x", allocBase & 0xFFFFFFFFL));
        }
        log.log(String.format(Locale.US, "[*] 远程临时页 @ 0x%08x", allocBase & 0xFFFFFFFFL));

        try {
            byte[] stub = ArmTemplates.buildDlopenStub(
                    am, allocBase, libdlBase + LIBDL_DLOPEN_OFF, libdlBase + LIBDL_DLERROR_OFF, targetSo);
            uploadTmpbt(dev, "/tmp_bt/sdk_stub.bin", stub, false);
            String wrOut = dev.shellCommand(
                    String.format(Locale.US, "%s 0x%x /tmp_bt/sdk_stub.bin; echo WR_$?", writer, allocBase & 0xFFFFFFFFL),
                    10000);
            if (!wrOut.contains("WR_0")) {
                throw new IOException("写入 dlopen stub 失败: " + wrOut.trim());
            }

            uploadTmpbt(dev, "/tmp_bt/sdk_cflush",
                    ArmTemplates.buildSvcCacheflush(am, pid, svcAddr, allocBase, allocBase + 0x1000), true);
            parseSyscallResult(dev.shellCommand("/tmp_bt/sdk_cflush; echo SVC_RC_$?", 10000));

            int trapAddr = allocBase + ArmTemplates.STUB_BKPT_OFF;
            uploadTmpbt(dev, "/tmp_bt/sdk_dlopen",
                    ArmTemplates.buildRemoteDlopen(am, pid, allocBase, allocBase + 0xF800, trapAddr), true);
            String dlOut = dev.shellCommand("/tmp_bt/sdk_dlopen; echo DL_RC_$?", 25000);
            if (!dlOut.contains("DL_RC_0")) {
                throw new IOException("远程 dlopen 执行失败: " + dlOut.trim());
            }
            int handle = readU32Le(dev, reader, allocBase + 0x200);
            log.log(String.format(Locale.US, "[+] dlopen 成功! handle=0x%08x", handle & 0xFFFFFFFFL));
            if (handle == 0) {
                throw new IOException("dlopen 返回 NULL");
            }
        } finally {
            try {
                uploadTmpbt(dev, "/tmp_bt/sdk_munmap",
                        ArmTemplates.buildSvcMunmap(am, pid, svcAddr, allocBase), true);
                parseSyscallResult(dev.shellCommand("/tmp_bt/sdk_munmap; echo SVC_RC_$?", 8000));
            } catch (Exception ignored) {
            }
        }

        log.log("[*] 等待模块初始化 (2.2s)...");
        try { Thread.sleep(2200); } catch (InterruptedException ignored) {}
        String fullLog = dev.shellCommand("cat /tmp_bt/a7r4_addon.log 2>/dev/null || true", 10000);
        log.log("---- 关键初始化状态 ----");
        boolean tab7Ok = false;
        for (String line : fullLog.split("\n")) {
            String t = line.trim();
            if (SUMMARY_PAT.matcher(t).find()) {
                log.log("  " + t);
                if (t.contains("SDK_TAB7_INSTALLED=0x1")) tab7Ok = true;
            }
        }
        if (tab7Ok) {
            log.log("\n✅ 注入大成功！直接拔掉数据线（不要关机），按相机 MENU 查看最右侧「拓展菜单」！");
        } else {
            log.log("\n[!] 注入已完成，若菜单稍后出现可再点「查看相机日志」确认。");
        }
    }

    public static String readAddonLog(SonyUsbSenser dev, boolean forceAuth, Logger log) throws IOException {
        ensureTerminalReady(dev, forceAuth, log);
        return dev.shellCommand("tail -n 60 /tmp_bt/a7r4_addon.log 2>/dev/null || echo '(暂无日志)'", 10000);
    }

    public static void clearCameraMemory(SonyUsbSenser dev, boolean forceAuth, Logger log) throws IOException {
        ensureTerminalReady(dev, forceAuth, log);
        dev.shellCommand("rm -f /log/a7r4_cfg.bin", 5000);
        log.log("[+] 已清除相机记忆配置 (/log/a7r4_cfg.bin)，下次注入将恢复默认设置。");
    }
}
