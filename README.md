**简体中文** | [English](README_EN.md)

# Sony A7R4 拓展菜单增强版 · V2.0（Windows + Android 免 Root 随身注入）

基于 [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) 与 [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) 打造的 **Sony A7R4（ILCE-7RM4，固件 FW 1.20）** 纯 RAM 扩展菜单增强套件。

> **核心安全原则**：所有扩展代码均运行于纯内存（`/tmp_bt` tmpfs），**不刷机、不改写固件分区**；关机或拔电池即完全恢复原厂状态。

---

## V2.0 核心新增特性

1. **全 5 页菜单设置自动记忆**（[`a7r4_persist.c`](addon/src/modules/a7r4_persist.c)）
   - 自动记录全部 5 页共 **22 项扩展菜单设置**（曝光波轮屏蔽、水平仪直方图同显、相册焦点显示、菜单触控、快门音效开关/音量/音效选择、画幅遮罩比例/样式、LUT 内核开关/包/风格/强度/对比度/饱和度/褪色/高光/阴影/模式、焦点包围张数/步长/方向）。
   - 改动后 350ms 后台防抖写入独立日志分区 `/log/a7r4_cfg.bin`（带魔数与 FNV-1a 校验），与系统分区及引导块完全隔离；**换电池、重启、格式化 SD 卡均不丢失设置**，下次注入自动恢复并做安全越界保护。
   - 支持在相机第 2 页「恢复全部默认设置」或 Android App 内一键「清除记忆」。
2. **原生 Android 免 Root 随身一键注入器 V2.0**（[`android_app/`](android_app/)）
   - 无需电脑、无需 Root、无需 Termux，一根双头 Type-C 数据线连上安卓手机即可 **3–5 秒随身注入**。
   - 基于 Android 原生 `UsbManager` 实现完整 Sony `MSC (054C:0CCA) → Senser Service Mode (054C:0336)` 认证、FileControl 传输与 BusyBox 终端协议。
   - 零运行时汇编依赖：预验证 7 个 ARM32 静态 ELF/Stub 模板，内置 V2.0 定制 `addon_a7r4_stage2.so` 与 16 款胶片模拟 LUT 包，支持选自定义 `.so` 与查看相机日志。
3. **Windows 实机兼容修复**
   - 自动加载 `libusb-package` 内置 `libusb-1.0.dll`（[`libusb.py`](toolkit/vendor/pmca/usb/driver/generic/libusb.py)）。
   - 兜底无关磁盘 `CreateFile` 权限异常（[`msc.py`](toolkit/vendor/pmca/usb/driver/windows/msc.py)）。
   - 修复 Windows 下 `PID 0x0336` 读取大于 1 MB 文件时受 USB ZLP 影响的拆包问题（[`sony.py`](toolkit/vendor/pmca/usb/sony.py)）。
4. **配套工具链与开源资源包**（[`tools/`](tools/) & [`sd_pack/`](sd_pack/)）
   - **只读备份工具**：[`backup_camera.py`](tools/backup_camera.py)（NVRAM / Backup 参数与系统信息只读导出）与 [`dump_flash.py`](tools/dump_flash.py)（18 个 `/dev/nflasha*` 分区只读校验备份）。
   - **S-Log3 `.cube` → 机内 `.zplook` 转换器**：[`cube_to_zplook.py`](tools/cube_to_zplook.py)，支持把任意 33³ S-Log3 / S-Gamut3(.Cine) `.cube` 拟合转换为日常标准直出版（ISO 100 可用）与 PP8/PP9 日志还原直出版。
   - **开源 LUT 与快门音效生成器**：[`make_lut_pack.py`](tools/make_lut_pack.py)（16 款胶片模拟 + 8 款日常直出）与 [`make_sfx_pack.py`](tools/make_sfx_pack.py)（8 款 24kHz 16-bit Mono 物理合成机械快门 WAV）。

---

## 目录结构

```text
.
├── addon/                 # A7R4 扩展菜单 C 源码（含新增 a7r4_persist 记忆模块）
├── android_app/           # Android 原生免 Root 随身注入器 V2.0 源码与打包脚本
├── toolkit/               # USB Service Mode 协议栈（含 Windows 兼容修复）与预编译 V2.0 .so
├── tools/                 # 备份、.cube 转 .zplook、快门音效/LUT 生成、ziglang 交叉编译脚本
├── sd_pack/               # 可直接拷入 SD 卡根目录的 SHUTTER_SFX/ 与 LUT/ 资源包
├── push_a7r4.py           # Windows / 跨平台一键注入入口（自动同步内置 LUT）
├── A7R4_Push_Win.bat      # Windows 一键双击注入脚本
├── a7r4.sh                # macOS 一键注入入口
└── requirements.txt       # Python 依赖清单
```

---

## 快速开始

### 前提条件
- 机型：**Sony A7R4（`ILCE-7RM4`，非 A7R4A）**，官方固件 **FW 1.20**。
- 相机设置：`MENU → 设置 → USB 连接` 设为 **大容量存储（Mass Storage）**，电量 ≥ 40%。

### 方式 A：Windows 电脑一键注入
1. 安装依赖（Python 3.10+）：
   ```powershell
   python -m pip install -r requirements.txt
   ```
2. 首次连接需用 [Zadig](https://zadig.akeo.ie/) 将 `054C:0CCA`（Mass Storage）和首次切入 Service Mode 后出现的 `054C:0336`（`Sony USB Device`）替换为 **WinUSB** 驱动（之后永久免配置）。
3. 相机开机连线，双击 **`A7R4_Push_Win.bat`** 或执行：
   ```powershell
   python push_a7r4.py
   ```
4. 注入成功后直接拔线（不要关机），按相机 `MENU` 翻到最右侧第 7 类 **「拓展菜单」**。

### 方式 B：Android 手机免 Root 随身注入
1. 从 Release 下载或本地编译 `A7R4-Injector-V2.0.apk` 并安装到安卓手机：
   ```powershell
   # 需 JDK 17+ 与 Android SDK (platforms/android-34 + build-tools/34.0.0)
   python android_app/build_apk.py
   ```
2. 用双头 Type-C 数据线直连手机与相机，打开 **A7R4 注入器 V2.0** → 点击 **「一键注入 A7R4 拓展菜单 (V2.0)」** → 系统弹窗授予 USB 权限 → 3–5 秒完成。

### 方式 C：自定义 S-Log3 `.cube` 转机内直出 LUT
```powershell
python tools/cube_to_zplook.py --cine SL3SG3C.cube --sg3 SL3SG3.cube --name My709 --out sd_pack/LUT/My709.zplook
```
将 `sd_pack/LUT/` 和 `sd_pack/SHUTTER_SFX/` 复制到 SD 卡根目录，即可在拓展菜单第 2/3 页刷新加载。

### 方式 D：从源码重新编译 V2.0 `addon_a7r4_stage2.so`
需自行从本机或官方 A7R4 FW 1.20 固件提取 `libc-2.11.2.so`、`libdl-2.11.2.so`、`libpthread-2.11.2.so` 放入 `fw_lib/`（本仓库不包含 Sony 版权固件文件）：
```powershell
python -m pip install ziglang pyelftools
python tools/build_v2_addon.py
```

---

## 免责声明与致谢

- 本项目仅供学习与逆向技术研究，与 Sony 官方无关；任何固件及相关商标版权归 Sony 所有。
- 请务必先备份相机设置与存储卡，且仅用于 **ILCE-7RM4 FW 1.20**，切勿直接套用于其他机型或固件版本。
- 致谢：
  - [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) — A7R4 扩展菜单主体与内核 LUT 移植
  - [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) — Sony USB Service Mode 协议（MIT）
  - A7R3 / A6400 / A7R4A 社区扩展菜单研究者们
