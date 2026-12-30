package com.a7r4.injector;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

public final class MainActivity extends Activity {
    private static final String ACTION_USB_PERMISSION = "com.a7r4.injector.USB_PERMISSION";
    private static final String PREFS_NAME = "a7r4_injector_prefs";
    private static final int REQ_PICK_SO = 1001;

    private UsbManager usbManager;
    private SharedPreferences prefs;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();

    private TextView statusBadge;
    private TextView soBadge;
    private Button btnInject;
    private Button btnPickSo;
    private Button btnReadLog;
    private Button btnClearCfg;
    private CheckBox chkLut;
    private CheckBox chkAutoLut;
    private Spinner spSfxMode;
    private Spinner spSfxVol;
    private Spinner spSfxSel;
    private TextView logView;
    private ScrollView logScroll;

    private volatile boolean busy = false;
    private final AtomicBoolean senserWaitArmed = new AtomicBoolean(false);
    private volatile boolean justSwitchedFromMsc = false;
    private volatile int pendingAction = 0; // 1=inject, 2=readLog, 3=clearCfg
    private byte[] customSoBytes = null;
    private String customSoName = "内置 V3.1.3（5GHz 扫码快传 + 38 款原生校准胶片 + 全设置记忆）";

    private final BroadcastReceiver usbReceiver = new UsbReceiver(this);

    static final class UsbReceiver extends BroadcastReceiver {
        private final MainActivity act;
        UsbReceiver(MainActivity act) { this.act = act; }

        @Override
        public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            if (ACTION_USB_PERMISSION.equals(action)) {
                UsbDevice dev = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                boolean granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false);
                act.updateStatus();
                if (granted && dev != null) {
                    act.appendLog("[+] 已获 USB 权限: " + fmtDev(dev));
                    int actCode = act.pendingAction;
                    if (actCode == 1) {
                        act.runInjectForDevice(dev);
                    } else if (actCode == 2) {
                        act.runReadLogForDevice(dev);
                    } else if (actCode == 3) {
                        act.runClearCfgForDevice(dev);
                    }
                } else {
                    act.appendLog("[!] 未授予 USB 权限，操作已取消");
                    act.setBusy(false);
                    act.senserWaitArmed.set(false);
                    act.pendingAction = 0;
                }
            } else if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                UsbDevice dev = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                act.updateStatus();
                if (dev != null && dev.getVendorId() == SonyUsbSenser.SONY_VID) {
                    act.appendLog("[*] 检测到 Sony 设备接入: " + fmtDev(dev));
                    if (isSenserDev(dev) && act.senserWaitArmed.compareAndSet(true, false)) {
                        act.requestPermAndRun(dev, act.pendingAction != 0 ? act.pendingAction : 1);
                    }
                }
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                act.updateStatus();
            }
        }
    }

    static final class SaveListener implements AdapterView.OnItemSelectedListener {
        private final MainActivity act;
        SaveListener(MainActivity act) { this.act = act; }
        @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) { act.savePrefs(); }
        @Override public void onNothingSelected(AdapterView<?> p) {}
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        buildUi();
        loadPrefs();

        IntentFilter filter = new IntentFilter();
        filter.addAction(ACTION_USB_PERMISSION);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(usbReceiver, filter, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(usbReceiver, filter);
        }
        updateStatus();
        appendLog("就绪：配置会自动记忆在手机端，每次一键注入自动套用。");
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        updateStatus();
        if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(intent.getAction())) {
            UsbDevice dev = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
            if (dev != null && dev.getVendorId() == SonyUsbSenser.SONY_VID) {
                appendLog("[*] 检测到 Sony 设备接入: " + fmtDev(dev));
                if (isSenserDev(dev) && senserWaitArmed.compareAndSet(true, false)) {
                    requestPermAndRun(dev, pendingAction != 0 ? pendingAction : 1);
                }
            }
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateStatus();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        try { unregisterReceiver(usbReceiver); } catch (Exception ignored) {}
        worker.shutdownNow();
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable roundedBg(int color, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(color);
        gd.setCornerRadius(dp(radiusDp));
        return gd;
    }

    private Spinner makeSpinner(String[] items) {
        Spinner sp = new Spinner(this);
        ArrayAdapter<String> ad = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, items);
        ad.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        sp.setAdapter(ad);
        sp.setBackground(roundedBg(Color.parseColor("#21262D"), 8));
        sp.setPadding(dp(8), dp(4), dp(8), dp(4));
        return sp;
    }

    private void loadPrefs() {
        chkLut.setChecked(prefs.getBoolean("push_lut", true));
        chkAutoLut.setChecked(prefs.getBoolean("auto_lut", true));
        spSfxMode.setSelection(Math.min(3, Math.max(0, prefs.getInt("sfx_mode", 3))));
        spSfxVol.setSelection(Math.min(2, Math.max(0, prefs.getInt("sfx_vol", 2))));
        spSfxSel.setSelection(Math.min(14, Math.max(0, prefs.getInt("sfx_sel", 0))));
    }

    void savePrefs() {
        if (prefs == null) return;
        prefs.edit()
                .putBoolean("push_lut", chkLut.isChecked())
                .putBoolean("auto_lut", chkAutoLut.isChecked())
                .putInt("sfx_mode", spSfxMode.getSelectedItemPosition())
                .putInt("sfx_vol", spSfxVol.getSelectedItemPosition())
                .putInt("sfx_sel", spSfxSel.getSelectedItemPosition())
                .apply();
    }

    private A7r4Injector.InjectConfig readConfig() {
        savePrefs();
        A7r4Injector.InjectConfig c = new A7r4Injector.InjectConfig();
        c.pushBuiltinLut = chkLut.isChecked();
        c.autoEnableLut = chkAutoLut.isChecked();
        c.sfxMode = spSfxMode.getSelectedItemPosition();
        c.sfxVol = spSfxVol.getSelectedItemPosition();
        c.sfxSel = spSfxSel.getSelectedItemPosition();
        return c;
    }

    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.parseColor("#0F1117"));
        root.setPadding(dp(16), dp(42), dp(16), dp(18));
        root.setFitsSystemWindows(true);

        TextView title = new TextView(this);
        title.setText("A7R4 拓展菜单 · 随身注入器 V3.1.3");
        title.setTextColor(Color.WHITE);
        title.setTextSize(20);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        TextView sub = new TextView(this);
        sub.setText("ILCE-7RM4 FW 1.20  |  5GHz 扫码快传 · 全页记忆 · 实时 LUT · 免 Root");
        sub.setTextColor(Color.parseColor("#8B949E"));
        sub.setTextSize(11);
        sub.setPadding(0, dp(3), 0, dp(10));
        root.addView(sub);

        statusBadge = new TextView(this);
        statusBadge.setTextColor(Color.WHITE);
        statusBadge.setTextSize(13);
        statusBadge.setTypeface(Typeface.DEFAULT_BOLD);
        statusBadge.setPadding(dp(12), dp(10), dp(12), dp(10));
        statusBadge.setBackground(roundedBg(Color.parseColor("#21262D"), 10));
        root.addView(statusBadge);

        soBadge = new TextView(this);
        soBadge.setText("当前载荷：" + customSoName);
        soBadge.setTextColor(Color.parseColor("#A5D6FF"));
        soBadge.setTextSize(12);
        soBadge.setPadding(dp(2), dp(8), dp(2), dp(4));
        root.addView(soBadge);

        // Config card (persisted via SharedPreferences)
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(roundedBg(Color.parseColor("#161B22"), 12));
        card.setPadding(dp(12), dp(8), dp(12), dp(10));
        LinearLayout.LayoutParams lpCard = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lpCard.setMargins(0, dp(4), 0, dp(10));
        card.setLayoutParams(lpCard);

        chkLut = new CheckBox(this);
        chkLut.setText("同步内置 38 款原生校准胶片预设包（免 SD 卡也可预览）");
        chkLut.setTextColor(Color.parseColor("#E6EDF3"));
        chkLut.setTextSize(12);
        chkLut.setOnCheckedChangeListener((b, v) -> savePrefs());
        card.addView(chkLut);

        chkAutoLut = new CheckBox(this);
        chkAutoLut.setText("注入后自动开启 LUT 内核模块（第 3 页立即可选）");
        chkAutoLut.setTextColor(Color.parseColor("#E6EDF3"));
        chkAutoLut.setTextSize(12);
        chkAutoLut.setOnCheckedChangeListener((b, v) -> savePrefs());
        card.addView(chkAutoLut);

        LinearLayout sfxRow1 = new LinearLayout(this);
        sfxRow1.setOrientation(LinearLayout.HORIZONTAL);
        sfxRow1.setPadding(0, dp(6), 0, dp(4));
        spSfxMode = makeSpinner(new String[]{"音效: 关闭", "音效: 仅机械", "音效: 仅电子", "音效: 均启用"});
        spSfxVol = makeSpinner(new String[]{"音量: 低", "音量: 中", "音量: 高"});
        LinearLayout.LayoutParams lpSp1 = new LinearLayout.LayoutParams(0, dp(36), 1.1f);
        lpSp1.setMargins(0, 0, dp(6), 0);
        LinearLayout.LayoutParams lpSp2 = new LinearLayout.LayoutParams(0, dp(36), 0.9f);
        spSfxMode.setLayoutParams(lpSp1);
        spSfxVol.setLayoutParams(lpSp2);
        SaveListener sl = new SaveListener(this);
        spSfxMode.setOnItemSelectedListener(sl);
        spSfxVol.setOnItemSelectedListener(sl);
        sfxRow1.addView(spSfxMode);
        sfxRow1.addView(spSfxVol);
        card.addView(sfxRow1);

        spSfxSel = makeSpinner(new String[]{
                "默认快门音: 自动(第1个)",
                "SD #1: 01_Leica_M_Cloth",
                "SD #2: 02_Nikon_FM2_Titan",
                "SD #3: 03_Hasselblad_Leaf",
                "SD #4: 04_Pro_DSLR_Slap",
                "SD #5: 05_Contax_G2_Snap",
                "SD #6: 06_Ricoh_GR_Quiet",
                "SD #7: 07_Rangefinder_Crisp",
                "SD #8: 08_Film_Click_Wind",
                "SD #9",
                "SD #10",
                "SD #11",
                "SD #12",
                "SD #13",
                "SD #14",
                "SD #15",
                "SD #16"
        });
        LinearLayout.LayoutParams lpSp3 = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(36));
        lpSp3.setMargins(0, dp(2), 0, 0);
        spSfxSel.setLayoutParams(lpSp3);
        spSfxSel.setOnItemSelectedListener(sl);
        card.addView(spSfxSel);
        root.addView(card);

        btnInject = new Button(this);
        btnInject.setText("一键注入 A7R4 拓展菜单");
        btnInject.setTextColor(Color.WHITE);
        btnInject.setTextSize(16);
        btnInject.setTypeface(Typeface.DEFAULT_BOLD);
        btnInject.setAllCaps(false);
        btnInject.setBackground(roundedBg(Color.parseColor("#238636"), 12));
        LinearLayout.LayoutParams lpMain = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(50));
        lpMain.setMargins(0, 0, 0, dp(8));
        btnInject.setLayoutParams(lpMain);
        btnInject.setOnClickListener(v -> onClickInject());
        root.addView(btnInject);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams lpThird1 = new LinearLayout.LayoutParams(0, dp(40), 1f);
        lpThird1.setMargins(0, 0, dp(4), 0);
        LinearLayout.LayoutParams lpThird2 = new LinearLayout.LayoutParams(0, dp(40), 1f);
        lpThird2.setMargins(dp(4), 0, dp(4), 0);
        LinearLayout.LayoutParams lpThird3 = new LinearLayout.LayoutParams(0, dp(40), 1f);
        lpThird3.setMargins(dp(4), 0, 0, 0);

        btnPickSo = new Button(this);
        btnPickSo.setText("选自定义 .so");
        btnPickSo.setTextColor(Color.parseColor("#E6EDF3"));
        btnPickSo.setTextSize(12);
        btnPickSo.setAllCaps(false);
        btnPickSo.setBackground(roundedBg(Color.parseColor("#21262D"), 10));
        btnPickSo.setLayoutParams(lpThird1);
        btnPickSo.setOnClickListener(v -> pickCustomSo());
        row.addView(btnPickSo);

        btnReadLog = new Button(this);
        btnReadLog.setText("查看日志");
        btnReadLog.setTextColor(Color.parseColor("#E6EDF3"));
        btnReadLog.setTextSize(12);
        btnReadLog.setAllCaps(false);
        btnReadLog.setBackground(roundedBg(Color.parseColor("#21262D"), 10));
        btnReadLog.setLayoutParams(lpThird2);
        btnReadLog.setOnClickListener(v -> onClickReadLog());
        row.addView(btnReadLog);

        btnClearCfg = new Button(this);
        btnClearCfg.setText("清除记忆");
        btnClearCfg.setTextColor(Color.parseColor("#FFA657"));
        btnClearCfg.setTextSize(12);
        btnClearCfg.setAllCaps(false);
        btnClearCfg.setBackground(roundedBg(Color.parseColor("#21262D"), 10));
        btnClearCfg.setLayoutParams(lpThird3);
        btnClearCfg.setOnClickListener(v -> onClickClearCfg());
        row.addView(btnClearCfg);
        root.addView(row);

        TextView logTitle = new TextView(this);
        logTitle.setText("运行日志");
        logTitle.setTextColor(Color.parseColor("#8B949E"));
        logTitle.setTextSize(12);
        logTitle.setPadding(dp(2), dp(10), 0, dp(4));
        root.addView(logTitle);

        logScroll = new ScrollView(this);
        logScroll.setBackground(roundedBg(Color.parseColor("#161B22"), 12));
        logScroll.setPadding(dp(12), dp(8), dp(12), dp(8));
        LinearLayout.LayoutParams lpLog = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        logScroll.setLayoutParams(lpLog);

        logView = new TextView(this);
        logView.setTextColor(Color.parseColor("#C9D1D9"));
        logView.setTextSize(11.5f);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setTextIsSelectable(true);
        logScroll.addView(logView);
        root.addView(logScroll);

        setContentView(root);
    }

    private UsbDevice findSonyDevice() {
        UsbDevice fallback = null;
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            if (d.getVendorId() == SonyUsbSenser.SONY_VID) {
                if (isSenserDev(d)) return d;
                fallback = d;
            }
        }
        return fallback;
    }

    private static boolean isSenserDev(UsbDevice d) {
        int p = d.getProductId();
        return p == SonyUsbSenser.PID_SENSER_OLD || p == SonyUsbSenser.PID_SENSER_NEW;
    }

    private static String fmtDev(UsbDevice d) {
        return String.format(Locale.US, "%s (%04X:%04X)",
                d.getProductName() != null ? d.getProductName() : "Sony",
                d.getVendorId(), d.getProductId());
    }

    private void updateStatus() {
        ui.post(() -> {
            UsbDevice d = findSonyDevice();
            if (d == null) {
                statusBadge.setText("⚪ 未检测到 Sony 相机（请开机并用双头 C 线连接）");
                statusBadge.setBackground(roundedBg(Color.parseColor("#21262D"), 10));
            } else if (isSenserDev(d)) {
                statusBadge.setText("🟢 已连接 Service Mode：" + fmtDev(d));
                statusBadge.setBackground(roundedBg(Color.parseColor("#1A472A"), 10));
            } else if (d.getInterfaceCount() > 0
                    && d.getInterface(0).getInterfaceClass() == UsbConstants.USB_CLASS_MASS_STORAGE) {
                statusBadge.setText("🔵 已连接大容量存储：" + fmtDev(d));
                statusBadge.setBackground(roundedBg(Color.parseColor("#163A5F"), 10));
            } else {
                statusBadge.setText("🟠 已连接 Sony 设备（请确认 USB 模式为大容量存储）：" + fmtDev(d));
                statusBadge.setBackground(roundedBg(Color.parseColor("#5C3812"), 10));
            }
        });
    }

    private void setBusy(boolean b) {
        busy = b;
        ui.post(() -> {
            btnInject.setEnabled(!b);
            btnPickSo.setEnabled(!b);
            btnReadLog.setEnabled(!b);
            btnClearCfg.setEnabled(!b);
            btnInject.setText(b ? "正在执行，请勿拔线..." : "一键注入 A7R4 拓展菜单 (V3.1.3)");
        });
    }

    private void appendLog(String msg) {
        ui.post(() -> {
            logView.append(msg + "\n");
            logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
        });
    }

    private void onClickInject() {
        if (busy) return;
        logView.setText("");
        UsbDevice d = findSonyDevice();
        if (d == null) {
            appendLog("[!] 未检测到 Sony 相机：请确认相机已开机、USB 连接=大容量存储、双头 C 线插紧。");
            updateStatus();
            return;
        }
        setBusy(true);
        requestPermAndRun(d, 1);
    }

    private void onClickReadLog() {
        if (busy) return;
        UsbDevice d = findSonyDevice();
        if (d == null) {
            appendLog("[!] 未检测到 Sony 相机。");
            return;
        }
        setBusy(true);
        requestPermAndRun(d, 2);
    }

    private void onClickClearCfg() {
        if (busy) return;
        UsbDevice d = findSonyDevice();
        if (d == null) {
            appendLog("[!] 未检测到 Sony 相机。");
            return;
        }
        setBusy(true);
        requestPermAndRun(d, 3);
    }

    private void requestPermAndRun(UsbDevice d, int action) {
        pendingAction = action;
        if (usbManager.hasPermission(d)) {
            if (action == 1) runInjectForDevice(d);
            else if (action == 2) runReadLogForDevice(d);
            else runClearCfgForDevice(d);
        } else {
            appendLog("[*] 请在系统弹窗中点击「确定」授予 USB 权限: " + fmtDev(d));
            Intent permIntent = new Intent(ACTION_USB_PERMISSION);
            permIntent.setPackage(getPackageName());
            int flags = PendingIntent.FLAG_UPDATE_CURRENT
                    | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            PendingIntent pi = PendingIntent.getBroadcast(this, 0, permIntent, flags);
            usbManager.requestPermission(d, pi);
        }
    }

    private void runInjectForDevice(UsbDevice dev) {
        A7r4Injector.InjectConfig cfg = readConfig();
        worker.execute(() -> {
            try (SonyUsbSenser s = new SonyUsbSenser(usbManager, dev)) {
                if (s.isMtp()) {
                    throw new Exception("相机当前处于 MTP 模式！请进相机 MENU -> 设置 -> USB连接 改为「大容量存储」后重试。");
                }
                if (s.isMassStorage()) {
                    appendLog("[*] 正在发送 Service Mode 切换握手 (MSC -> Senser)...");
                    s.senserAuthStart();
                    s.authenticate();
                    appendLog("[+] 握手已发送！等待相机切换至 Service Mode (054C:0336)...");
                    justSwitchedFromMsc = true;
                    senserWaitArmed.set(true);
                    long deadline = System.currentTimeMillis() + 20000L;
                    while (senserWaitArmed.get() && System.currentTimeMillis() < deadline) {
                        Thread.sleep(400);
                        UsbDevice next = findSonyDevice();
                        if (next != null && isSenserDev(next) && senserWaitArmed.compareAndSet(true, false)) {
                            ui.post(() -> requestPermAndRun(next, 1));
                            return;
                        }
                    }
                    if (senserWaitArmed.compareAndSet(true, false)) {
                        justSwitchedFromMsc = false;
                        throw new Exception("等待 Service Mode 设备超时 (20s)，请重新插拔线再试一次。");
                    }
                    return;
                }
                if (s.isSenserDevice()) {
                    boolean forceAuth = justSwitchedFromMsc;
                    justSwitchedFromMsc = false;
                    A7r4Injector.inject(s, getAssets(), customSoBytes, cfg, forceAuth, this::appendLog);
                    setBusy(false);
                    pendingAction = 0;
                    return;
                }
                throw new Exception("不支持的 Sony USB 模式: " + fmtDev(dev));
            } catch (Exception e) {
                appendLog("[!] 出错: " + e.getMessage());
                setBusy(false);
                senserWaitArmed.set(false);
                justSwitchedFromMsc = false;
                pendingAction = 0;
            } finally {
                updateStatus();
            }
        });
    }

    private void runReadLogForDevice(UsbDevice dev) {
        worker.execute(() -> {
            try (SonyUsbSenser s = new SonyUsbSenser(usbManager, dev)) {
                if (!s.isSenserDevice()) {
                    appendLog("[*] 相机尚未处于 Service Mode，正在切换...");
                    s.senserAuthStart();
                    s.authenticate();
                    justSwitchedFromMsc = true;
                    senserWaitArmed.set(true);
                    long deadline = System.currentTimeMillis() + 20000L;
                    while (senserWaitArmed.get() && System.currentTimeMillis() < deadline) {
                        Thread.sleep(400);
                        UsbDevice next = findSonyDevice();
                        if (next != null && isSenserDev(next) && senserWaitArmed.compareAndSet(true, false)) {
                            ui.post(() -> requestPermAndRun(next, 2));
                            return;
                        }
                    }
                    senserWaitArmed.set(false);
                    justSwitchedFromMsc = false;
                    throw new Exception("等待 Service Mode 超时");
                }
                boolean forceAuth = justSwitchedFromMsc;
                justSwitchedFromMsc = false;
                String out = A7r4Injector.readAddonLog(s, forceAuth, this::appendLog);
                appendLog("---- /tmp_bt/a7r4_addon.log ----\n" + out.trim());
            } catch (Exception e) {
                appendLog("[!] 读取日志失败: " + e.getMessage());
            } finally {
                setBusy(false);
                pendingAction = 0;
                updateStatus();
            }
        });
    }

    private void runClearCfgForDevice(UsbDevice dev) {
        worker.execute(() -> {
            try (SonyUsbSenser s = new SonyUsbSenser(usbManager, dev)) {
                if (!s.isSenserDevice()) {
                    appendLog("[*] 相机尚未处于 Service Mode，正在切换...");
                    s.senserAuthStart();
                    s.authenticate();
                    justSwitchedFromMsc = true;
                    senserWaitArmed.set(true);
                    long deadline = System.currentTimeMillis() + 20000L;
                    while (senserWaitArmed.get() && System.currentTimeMillis() < deadline) {
                        Thread.sleep(400);
                        UsbDevice next = findSonyDevice();
                        if (next != null && isSenserDev(next) && senserWaitArmed.compareAndSet(true, false)) {
                            ui.post(() -> requestPermAndRun(next, 3));
                            return;
                        }
                    }
                    senserWaitArmed.set(false);
                    justSwitchedFromMsc = false;
                    throw new Exception("等待 Service Mode 超时");
                }
                boolean forceAuth = justSwitchedFromMsc;
                justSwitchedFromMsc = false;
                A7r4Injector.clearCameraMemory(s, forceAuth, this::appendLog);
            } catch (Exception e) {
                appendLog("[!] 清除记忆失败: " + e.getMessage());
            } finally {
                setBusy(false);
                pendingAction = 0;
                updateStatus();
            }
        });
    }

    private void pickCustomSo() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQ_PICK_SO);
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_PICK_SO && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            try (InputStream is = getContentResolver().openInputStream(uri);
                 ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
                byte[] buf = new byte[8192];
                int n;
                while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
                customSoBytes = bos.toByteArray();
                customSoName = "自定义 (" + customSoBytes.length + " B)";
                soBadge.setText("当前载荷：" + customSoName);
                appendLog("[+] 已加载自定义 .so: " + customSoBytes.length + " bytes");
            } catch (Exception e) {
                appendLog("[!] 读取文件失败: " + e.getMessage());
            }
        }
    }
}
