package com.a7r4.injector;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;

import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Pure Android UsbManager implementation of Sony MSC -> Senser Service Mode
 * authentication, FileControl writeFile, and BusyBox USB Terminal shell.
 */
public final class SonyUsbSenser implements Closeable {
    public static final int SONY_VID = 0x054C;
    public static final int PID_SENSER_OLD = 0x02A9;
    public static final int PID_SENSER_NEW = 0x0336;

    private static final int SENSER_MIN_SIZE = 0x200;
    private static final int SENSER_CHUNK_SIZE = 0x8000;
    private static final int SENSER_MAX_SIZE = 0x100000;
    private static final int MAX_BULK_WRITE = 4096;  // Safe 512B-aligned cap for Android usbdevfs
    private static final int MAX_BULK_READ = 16384;

    private static final int PFUNC_PRODUCT_INFO = 0x10;
    private static final int PFUNC_ADJUST_CONTROL = 0x40;
    private static final int PFUNC_FILE_CONTROL = 0xFF01;

    private final UsbDevice device;
    private final UsbDeviceConnection conn;
    private final UsbInterface intf;
    private final List<UsbEndpoint> epIn = new ArrayList<>();
    private final List<UsbEndpoint> epOut = new ArrayList<>();
    private int sequence = 1;
    private final SecureRandom rng = new SecureRandom();

    public SonyUsbSenser(UsbManager manager, UsbDevice device) throws IOException {
        this.device = device;
        if (device.getInterfaceCount() < 1) {
            throw new IOException("USB 设备无可用接口");
        }
        this.intf = device.getInterface(0);
        this.conn = manager.openDevice(device);
        if (this.conn == null) {
            throw new IOException("无法打开 USB 设备（请确认已授予 USB 访问权限）");
        }
        if (!this.conn.claimInterface(this.intf, true)) {
            this.conn.close();
            throw new IOException("无法独占声明 USB 接口 0");
        }
        for (int i = 0; i < intf.getEndpointCount(); i++) {
            UsbEndpoint ep = intf.getEndpoint(i);
            if (ep.getType() == UsbConstants.USB_ENDPOINT_XFER_BULK) {
                if (ep.getDirection() == UsbConstants.USB_DIR_IN) {
                    epIn.add(ep);
                } else {
                    epOut.add(ep);
                }
            }
        }
        if (epIn.isEmpty() || epOut.isEmpty()) {
            close();
            throw new IOException("未找到 Bulk IN/OUT 端点");
        }
    }

    public int getProductId() {
        return device.getProductId();
    }

    public boolean isSenserDevice() {
        int pid = device.getProductId();
        return pid == PID_SENSER_OLD || pid == PID_SENSER_NEW;
    }

    public boolean isMassStorage() {
        return intf.getInterfaceClass() == UsbConstants.USB_CLASS_MASS_STORAGE;
    }

    public boolean isMtp() {
        return intf.getInterfaceClass() == UsbConstants.USB_CLASS_STILL_IMAGE;
    }

    private void vendorRequestOut(int request, int value, int index) {
        // CTRL_OUT (0x00) | CTRL_TYPE_VENDOR (0x40) | CTRL_RECIPIENT_OTHER (0x03) = 0x43
        conn.controlTransfer(0x43, request, value, index, null, 0, 5000);
    }

    private void clearHalt(UsbEndpoint ep) {
        // USB standard CLEAR_FEATURE(ENDPOINT_HALT=0): resets DATA0/DATA1 toggle on both host & camera
        conn.controlTransfer(0x02, 0x01, 0, ep.getAddress(), null, 0, 1000);
    }

    public int drainEp0() {
        int total = 0;
        byte[] tmp = new byte[4096];
        for (int i = 0; i < 64; i++) {
            int n = conn.bulkTransfer(epIn.get(0), tmp, tmp.length, 80);
            if (n < 0) break;
            total += n;
        }
        return total;
    }

    private void bulkWrite(int epIdx, byte[] data, int timeoutMs) throws IOException {
        UsbEndpoint ep = epOut.get(epIdx);
        int off = 0;
        while (off < data.length) {
            int len = Math.min(MAX_BULK_WRITE, data.length - off);
            byte[] chunk = (off == 0 && len == data.length)
                    ? data
                    : Arrays.copyOfRange(data, off, off + len);
            long t0 = System.currentTimeMillis();
            int sent = conn.bulkTransfer(ep, chunk, chunk.length, timeoutMs);
            if (sent <= 0 && epIdx == 0 && off == 0) {
                // Recover from DATA0/DATA1 toggle mismatch across Android UsbDeviceConnection reopen
                clearHalt(epOut.get(0));
                clearHalt(epIn.get(0));
                drainEp0();
                t0 = System.currentTimeMillis();
                sent = conn.bulkTransfer(ep, chunk, chunk.length, timeoutMs);
            }
            if (sent <= 0) {
                long dt = System.currentTimeMillis() - t0;
                throw new IOException("USB bulkWrite 失败 (ep=" + epIdx
                        + ", addr=0x" + Integer.toHexString(ep.getAddress())
                        + ", off=" + off + "/" + data.length
                        + ", len=" + len + ", rc=" + sent + ", dt=" + dt + "ms)");
            }
            off += sent;
        }
    }

    private byte[] bulkReadOnce(int epIdx, int maxLen, int timeoutMs) throws IOException {
        UsbEndpoint ep = epIn.get(epIdx);
        int req = Math.min(maxLen, MAX_BULK_READ);
        byte[] buf = new byte[req];
        int n = conn.bulkTransfer(ep, buf, req, timeoutMs);
        if (n < 0) {
            throw new IOException("USB bulkRead 超时或错误 (ep=" + epIdx + ", rc=" + n + ")");
        }
        return (n == buf.length) ? buf : Arrays.copyOf(buf, n);
    }

    private byte[] bulkReadExact(int epIdx, int totalLen, int timeoutMs) throws IOException {
        byte[] out = new byte[totalLen];
        int got = 0;
        int zlpCount = 0;
        while (got < totalLen) {
            byte[] chunk = bulkReadOnce(epIdx, totalLen - got, timeoutMs);
            if (chunk.length == 0) {
                if (++zlpCount > 32) {
                    throw new IOException("USB 连续收到过多空包 (ZLP)");
                }
                continue;
            }
            System.arraycopy(chunk, 0, out, got, chunk.length);
            got += chunk.length;
        }
        return out;
    }

    // ---- SonySenserAuthDevice ----

    public void senserAuthStart() {
        vendorRequestOut(1, 0x37FF, 0xD7AA);
    }

    private int[] sendAuthPacket(int cmd, byte[] data, byte[] outData) throws IOException {
        byte[] pkt = new byte[4 + 0x200];
        int invCmd = (~cmd) & 0xFFFF;
        pkt[0] = (byte) ((invCmd >>> 8) & 0xFF);
        pkt[1] = (byte) (invCmd & 0xFF);
        pkt[2] = 0;
        pkt[3] = 0;
        if (data != null && data.length > 0) {
            System.arraycopy(data, 0, pkt, 4, Math.min(data.length, 0x200));
        }
        bulkWrite(0, pkt, 5000);
        byte[] rx = bulkReadExact(0, 4 + 0x200, 5000);
        int rxCmd = ((rx[0] & 0xFF) << 8) | (rx[1] & 0xFF);
        int rxSalt = ((rx[2] & 0xFF) << 8) | (rx[3] & 0xFF);
        int ret = ((~rxCmd) & 0xFFFF) - rxSalt;
        if (outData != null) {
            System.arraycopy(rx, 4, outData, 0, 0x200);
        }
        return new int[]{ret};
    }

    public void authenticate() throws IOException {
        byte[] rxData = new byte[0x200];
        for (int i = 0; i < 3; i++) {
            int ret = sendAuthPacket(1, null, rxData)[0];
            if (ret != 2 && ret != 8) {
                throw new IOException("Senser 认证阶段响应异常: ret=" + ret);
            }
            byte[][] keys = (ret == 2) ? SonyCrypto.SENSER_KEYS_SHA1 : SonyCrypto.SENSER_KEYS_SHA256;
            byte[] input;
            if (getProductId() == PID_SENSER_NEW) {
                byte[] k = keys[i];
                input = new byte[rxData.length + k.length];
                System.arraycopy(rxData, 0, input, 0, rxData.length);
                System.arraycopy(k, 0, input, rxData.length, k.length);
            } else {
                input = Arrays.copyOf(rxData, 4);
            }
            byte[] hash = (ret == 2) ? SonyCrypto.sha1Faulty(input) : SonyCrypto.sha256(input);
            byte[] reply = new byte[1 + hash.length];
            reply[0] = 1;
            System.arraycopy(hash, 0, reply, 1, hash.length);
            int r2 = sendAuthPacket(3, reply, rxData)[0];
            if (r2 != 4) {
                throw new IOException("Senser 哈希校验失败: ret=" + r2);
            }
        }
        int r3 = sendAuthPacket(5, null, rxData)[0];
        if (r3 != 6) {
            throw new IOException("Senser 认证结束响应异常: ret=" + r3);
        }
        if ((rxData[0] & 0xFF) != 1) {
            throw new IOException("Senser 认证返回错误码: " + (rxData[0] & 0xFF));
        }
    }

    // ---- SonySenserDevice packet layer ----

    static final class SenserReply {
        final int response;
        final byte[] data;
        SenserReply(int response, byte[] data) {
            this.response = response;
            this.data = data;
        }
    }

    private SenserReply sendSenserPacket(int pFunc, byte[] payload) throws IOException {
        int off = 0;
        while (off < payload.length) {
            int rem = payload.length - off;
            int chunkLen = Math.min(rem, SENSER_MAX_SIZE);
            ByteBuffer hdr = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN);
            hdr.putInt(rem);
            hdr.putShort((short) pFunc);
            hdr.putShort((short) sequence);
            hdr.put((byte) 0);
            hdr.put((byte) 0);
            hdr.put((byte) 0);
            hdr.put((byte) 0);
            byte[] pkt = new byte[12 + chunkLen];
            System.arraycopy(hdr.array(), 0, pkt, 0, 12);
            System.arraycopy(payload, off, pkt, 12, chunkLen);
            bulkWrite(0, pkt, 10000);
            off += chunkLen;
        }

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        int minSize = (getProductId() == PID_SENSER_NEW) ? 0 : SENSER_MIN_SIZE;
        int lastResp;
        while (true) {
            int extra = Math.max(minSize - 12, 0);
            byte[] hBytes = bulkReadExact(0, 12 + extra, 10000);
            ByteBuffer hb = ByteBuffer.wrap(hBytes, 0, 12).order(ByteOrder.LITTLE_ENDIAN);
            int size = hb.getInt();
            hb.getShort(); // pFunc
            int seq = hb.getShort() & 0xFFFF;
            hb.get(); // version
            hb.get(); // miconType
            hb.get(); // offsetType
            lastResp = hb.get() & 0xFF;
            if (seq != sequence) {
                throw new IOException("Wrong senser sequence: got=" + seq + " want=" + sequence);
            }
            if (extra > 0) {
                out.write(hBytes, 12, extra);
            }
            int done = extra;
            int dataLen = Math.min(size, SENSER_MAX_SIZE);
            int chunkLen = SENSER_CHUNK_SIZE - minSize;
            while (done < dataLen) {
                int l = Math.min(dataLen - done, chunkLen);
                out.write(bulkReadExact(0, l, 10000));
                done += l;
                if (minSize > 0 && (l & (SENSER_MIN_SIZE - 1)) == 0) {
                    bulkReadOnce(0, SENSER_MIN_SIZE, 5000);
                }
                chunkLen = SENSER_CHUNK_SIZE;
            }
            if (size <= SENSER_MAX_SIZE) {
                break;
            }
        }
        sequence = (sequence + 1) & 0xFFFF;
        return new SenserReply(lastResp, out.toByteArray());
    }

    public void setTerminalEnable(boolean enable) throws IOException {
        byte[] p1 = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                .putShort((short) 0).putShort((short) 0x00F1).put((byte) (enable ? 1 : 0)).array();
        SenserReply r = sendSenserPacket(PFUNC_PRODUCT_INFO, p1);
        if (r.response != 1) {
            throw new IOException("setTerminalEnable(ProductInfo) 失败: " + r.response);
        }
        try {
            byte[] p2 = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                    .putShort((short) 0x0601).putShort((short) 0x001F).put((byte) (enable ? 2 : 0)).array();
            sendSenserPacket(PFUNC_ADJUST_CONTROL, p2);
        } catch (Exception ignored) {
            // Optional on some bodies, matches Sony-PMCA-RE
        }
    }

    public void writeFile(String remotePath, byte[] data) throws IOException {
        byte[] fnRaw = remotePath.getBytes(StandardCharsets.ISO_8859_1);
        int pad = 4 - (fnRaw.length % 4);
        int fnLen = fnRaw.length + pad;
        byte[] payload = new byte[4 + fnLen + data.length];
        ByteBuffer.wrap(payload, 0, 4).order(ByteOrder.LITTLE_ENDIAN)
                .putShort((short) 1) // SONY_FILE_CONTROL_WRITE
                .putShort((short) fnLen);
        System.arraycopy(fnRaw, 0, payload, 4, fnRaw.length);
        System.arraycopy(data, 0, payload, 4 + fnLen, data.length);
        SenserReply r = sendSenserPacket(PFUNC_FILE_CONTROL, payload);
        if (r.response != 1) {
            throw new IOException("writeFile(" + remotePath + ") 失败: resp=" + r.response);
        }
    }

    // ---- USB Terminal (EP1) ----

    public byte[] readTerminalOnce() {
        if (epIn.size() < 2) return new byte[0];
        byte[] buf = new byte[0x40];
        int n = conn.bulkTransfer(epIn.get(1), buf, buf.length, 100);
        if (n <= 0) return new byte[0];
        return (n == buf.length) ? buf : Arrays.copyOf(buf, n);
    }

    public void writeTerminal(byte[] data) throws IOException {
        if (epOut.size() < 2) {
            throw new IOException("Service Mode 设备缺少终端端点 (EP1)");
        }
        int off = 0;
        while (off < data.length) {
            int len = Math.min(48, data.length - off);
            byte[] chunk = Arrays.copyOfRange(data, off, off + len);
            int sent = conn.bulkTransfer(epOut.get(1), chunk, chunk.length, 5000);
            if (sent <= 0) {
                throw new IOException("writeTerminal 失败: rc=" + sent);
            }
            off += sent;
            if (off < data.length) {
                try { Thread.sleep(2); } catch (InterruptedException ignored) {}
            }
        }
    }

    public void drainTerminal() {
        for (int i = 0; i < 6; i++) {
            readTerminalOnce();
            try { Thread.sleep(30); } catch (InterruptedException ignored) {}
        }
    }

    public String shellCommand(String cmd, long timeoutMs) throws IOException {
        String clean = cmd.trim();
        while (clean.endsWith(";")) clean = clean.substring(0, clean.length() - 1).trim();
        if (clean.isEmpty()) return "";

        byte[] rand = new byte[6];
        rng.nextBytes(rand);
        String tok = SonyCrypto.toHex(rand);
        String startTag = "__A7B_" + tok + "__";
        String endTag = "__A7E_" + tok + "__";
        String bCmd = "echo \"" + startTag.substring(0, 6) + "\"\"" + startTag.substring(6) + "\"";
        String eCmd = "echo \"" + endTag.substring(0, 6) + "\"\"" + endTag.substring(6) + "\"";
        String sep = clean.contains("\n") ? "\n" : "; ";
        String wire = bCmd + sep + clean + sep + eCmd + "\n";

        writeTerminal(wire.getBytes(StandardCharsets.UTF_8));

        Pattern startRe = Pattern.compile("(?:^|\\n)" + Pattern.quote(startTag) + "[^\\n]*\\n", Pattern.MULTILINE);
        Pattern endRe = Pattern.compile("(?:^|\\n)" + Pattern.quote(endTag) + "[^\\n]*\\n", Pattern.MULTILINE);

        long deadline = System.currentTimeMillis() + Math.max(300L, timeoutMs);
        ByteArrayOutputStream buf = new ByteArrayOutputStream();
        while (System.currentTimeMillis() < deadline) {
            byte[] chunk = readTerminalOnce();
            if (chunk.length == 0) {
                try { Thread.sleep(10); } catch (InterruptedException ignored) {}
                continue;
            }
            buf.write(chunk, 0, chunk.length);
            String text = buf.toString(StandardCharsets.UTF_8.name())
                    .replace("\r\n", "\n").replace("\r", "\n");
            Matcher ms = startRe.matcher(text);
            if (!ms.find()) continue;
            String rest = text.substring(ms.end());
            Matcher me = endRe.matcher(rest);
            if (me.find()) {
                return rest.substring(0, me.start());
            }
        }
        throw new IOException("终端命令超时 (" + timeoutMs + "ms): " + clean);
    }

    @Override
    public void close() {
        try { conn.releaseInterface(intf); } catch (Exception ignored) {}
        try { conn.close(); } catch (Exception ignored) {}
    }
}
