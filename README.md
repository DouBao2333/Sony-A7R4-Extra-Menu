**简体中文** | [English](README_EN.md)

# Sony A7R4 拓展菜单增强版 · V3.3.1（双重曝光 + 定时B门/14位RAW + 机内AI + 5GHz快传 + 38款校准胶片）

基于 [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) 与 [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) 打造的 **Sony A7R4（`ILCE-7RM4`，固件 FW 1.20）** 纯 RAM 扩展菜单增强套件。

> **核心安全原则**：所有扩展代码均运行于纯内存（`/tmp_bt` tmpfs），无线快传临时配置全在 `/tmp/a7r4_net` 内存盘，**不刷机、不改写固件分区与 NVRAM**；关机或拔电池即完全恢复原厂状态，零变砖风险。

---

## 📖 新手保姆级使用说明（第一次用直接看这里）

> **一句话理解原理**：本项目**不是刷固件**，而是像给相机临时“插 U 盘运行插件”一样，通过手机或电脑用 USB 线把拓展功能加载到相机内存里（只需 3～5 秒）。**平时开关机/换电池后菜单会消失（恢复原厂），想用时再连手机点一下即可**，你在拓展菜单里调好的所有参数都会自动记住，不用重设。

### 0. 开始前先确认这 3 件事
1. **核对机型和固件版本**：仅支持 **Sony A7R4（`ILCE-7RM4`）** 且固件为 **`Ver. 1.20`**（不支持 A7R4A 或其他固件版本）。
   - 查看方法：按相机 `MENU` → 顶部第 5 个「设置（工具箱）」→ 翻到最后 `版本`，确认显示 **`机身 Ver. 1.20`**。
2. **相机电量 ≥ 40%**。
3. **准备一根支持数据传输的线**：双头 Type-C 数据线（连接安卓手机）或 USB-A 转 Type-C 数据线（连接电脑）。*注意：有些附赠的白色/廉价充电线只能充电不能传数据，会导致连不上。*

---

### 第 1 步：设置相机（只需设一次）
1. 相机开机，按 `MENU` → 顶部第 5 个 **「设置（工具箱）」** → 找到 **`USB连接`** → 改为 **`大容量存储`（Mass Storage）**。
2. 退出菜单，保持相机在正常开机状态即可。

---

### 第 2 步：把拓展菜单注入相机（下面两种方式二选一）

#### 方式 A：安卓手机随身注入（最推荐 · 免电脑 · 免 Root · 5 秒搞定）
1. **下载安装 App**：打开本仓库右侧的 [**Releases 发布页**](https://github.com/DouBao2333/Sony-A7R4-Extra-Menu/releases)，下载最新版的 **`A7R4-Injector-V3.3.1.apk`** 并安装到安卓手机。
2. **打开手机 OTG（部分手机需要）**：小米 / OPPO / vivo / 一加等手机，如果插线没反应，请先到手机 `系统设置` 里搜索 **`OTG`** 并打开开关。
3. **连线**：用双头 Type-C 数据线把手机和相机连起来（相机保持开机）。
4. **一键注入**：
   - 打开手机上的 **「A7R4 注入器 V3.3.1」**；
   - 手机弹出 USB 权限提示时，点 **「确定 / 允许」**；
   - 点击绿色大按钮 **「一键注入 A7R4 拓展菜单 (V3.3.1)」**；
   - *中途相机会自动切换一次 USB 模式，手机会**再弹出一次** USB 权限提示，继续点 **「确定」** 即可*；
   - 等待 3～5 秒，日志显示 **注入成功** 后，**直接拔掉数据线**！
5. **验收**：按相机 `MENU` 键，一路向右翻到最右侧，就能看到多出来的 **第 7 个绿色方块标签页「拓展菜单」（共 9 页）**！

#### 方式 B：Windows 电脑 USB 注入
1. **下载项目与安装依赖**：点击本页绿色 `Code → Download ZIP` 解压（或 `git clone`），确保电脑已安装 Python 3.10+，在项目文件夹打开终端执行：
   ```powershell
   python -m pip install -r requirements.txt
   ```
2. **首次连接装一次驱动（以后永远不用再装）**：
   - 下载免费工具 [Zadig](https://zadig.akeo.ie/) 并打开，菜单勾选 `Options → List All Devices`；
   - 相机开机连电脑，在下拉列表选中 **`ILCE-7RM4`**（USB ID 为 `054C 0CCA`），右侧目标驱动选 **`WinUSB`**，点 **`Replace Driver`**；
   - 首次运行注入脚本时相机会切入服务模式（设备名变为 `Sony USB Device`，USB ID 为 `054C 0336`），若脚本提示找不到设备，再用 Zadig 把 `054C 0336` 也替换为 **`WinUSB`** 即可。
   - *提示：装了 WinUSB 后电脑无法直接把相机当 U 盘读卡，日常导照片直接用读卡器，或者用本拓展菜单第 6 页的 5GHz 无线快传即可。*
3. **双击注入**：相机开机连线，直接双击项目里的 **`A7R4_Push_Win.bat`**（或在终端运行 `python push_a7r4.py`），提示成功后拔线即可。

---

### 第 3 步：往 SD 卡拷贝胶片 / AI 模型 / 音效（可选，强烈推荐）

不拷卡也能用大部分功能（App 已自带 38 款胶片兜底包和 1 个内置飞机 AI 模型），但**把仓库里打包好的资源拷到 SD 卡后体验最完整**：

用读卡器把 SD 卡插到电脑上，直接把本仓库 [`sd_pack/`](sd_pack/) 文件夹里的三个子文件夹**复制到 SD 卡根目录**即可（**插在卡槽 1 或卡槽 2 都可以**）：

```text
SD 卡根目录/
├── LUT/                  ← 胶片模拟包（共 38 款：富士 15 + 柯达 13 + 经典电影黑白 10）
│   ├── Fujifilm_Pack.zplook
│   ├── Kodak_Pack.zplook
│   └── Classic_Films_Pack.zplook
├── AI_MODELS/            ← 机内 AI 识别模型（10 个：极速打鸟 / 飞鸟飞机 / 萌宠 / 车辆等）
│   ├── 09_bird_eco80_fast.a7ai   （极速打鸟推荐）
│   ├── 08_bird_fast_v2.a7ai      （高召回打鸟推荐）
│   └── ...
└── SHUTTER_SFX/          ← 自定义快门提示音（.wav 音频文件）
```

> 拷完插回相机，在拓展菜单对应的页面点一下「刷新」就能直接选用！

---

### 第 4 步：相机里 9 页拓展菜单怎么用（一页看懂）

按相机 `MENU` 翻到最右侧第 7 类 **「拓展菜单」**，共有 9 页：

| 页码 | 主要功能 | 怎么用（大白话） |
| :---: | :--- | :--- |
| **第 1 页** | 常用开关与回放对焦点 | 开启 **EV 拨盘防误触**、**相册显示对焦点**（看照片时自动标出当时对焦位置，放大时自动隐藏）、**菜单触屏**、**快门音效开关与音量**。 |
| **第 2 页** | 快门音效 / 画幅遮罩 / 重置 | 切换/试听自定义快门音；开启 **2.35:1 / 16:9 / 4:3 / 1:1 取景画幅遮罩**（仅辅助构图或直出参考）；最底部可一键「恢复全部默认设置」。 |
| **第 3 页** | 机内直出胶片 LUT | 先打开 **LUT 开关** → 点 **选择 LUT 包**（选富士/柯达/经典胶片）→ 点 **选择 LUT** 挑选喜欢的胶片风格，取景和直出 JPG 实时生效。 |
| **第 4 页** | LUT 实时微调 | 觉得胶片味太浓或太淡？在这里实时微调 **强度、对比度、饱和度、褪色、高光、阴影**。 |
| **第 5 页** | 焦点包围拍摄 | 拍微距/风光景深合成用：设好张数、步长、方向后点 **立即开始**，相机会自动连续拍完并逐步步进对焦。 |
| **第 6 页** | **5GHz 扫码无线快传相册** | 选 **`开 (5GHz 优先)`** 屏幕会弹出两个二维码：<br>① 手机相机扫 **左码** 连上相机 Wi-Fi（连上后手机依然能用 5G 上网，不会断网）；<br>② 手机扫 **右码** 直接用浏览器打开相册，原速下载 JPG / RAW / 4K 视频，还能多选打包 ZIP；<br>③ 扫完按相机 `MENU` 或方向键即可收起二维码，后台继续传图；如遇老手机搜不到 5GHz，切 **`2.4GHz 兼容`** 即可。 |
| **第 7 页** | **机内 AI 目标识别与追焦** | 拷入 `/AI_MODELS/` 后，选模型（打鸟强烈推荐 **`09_bird_eco80_fast.a7ai`** 或 **`08_bird_fast_v2.a7ai`**，巡检选 **`仅全图 (极速)`**），打开开关即可在屏幕实时画框并自动触发索尼原厂实时追焦。 |
| **第 8 页** | **双重曝光（机内合成）** | ① 照片格式必须选 **JPEG** 或 **RAW+JPEG**（纯 RAW 不触发）；<br>② 顶部 **「双重曝光开关」** 默认关闭防误触，选 **`单次开启`**（拍完 1 组自动关闭，推荐）或 **`连续开启`**，再按 `MENU` 退回拍摄界面；<br>③ 手动按快门拍第 1 张，1 秒后屏幕出现半透明残影供对齐；<br>④ 拍完剩余张数会自动合成并**覆盖最后一张 JPG**；单次模式下自动恢复关闭，随时也可将开关切回 **`关闭`** 立即停止。 |
| **第 9 页** | **定时 B 门 + 长曝 14-bit RAW** | 相机拨盘拧到 **M 档**、快门调到 **`BULB`**，在第 9 页设好秒数后按一次快门即可松手，到点自动结束（中途再按一次可提前停）；同时可开启 **长曝 14-bit RAW**（建议配未压缩 RAW、关静音拍摄和长曝降噪）。 |

---

### 第 5 步：新手常见问题（FAQ）

- **Q1：关机再开机，第 7 个拓展菜单不见了？**
  - **完全正常！** 这正是纯内存运行的安全机制（绝不修改相机主板系统）。换完电池或重新开机后，用手机连线点一下「一键注入」（5 秒钟）菜单就回来了，你之前调好的所有胶片、遮罩、音效、AI、双重曝光参数全部自动记忆。*（注：仅休眠待机/黑屏不会丢失，只有拨电源开关彻底关机或拔电池才会清空。）*
- **Q2：安卓手机插上相机没反应 / 提示找不到设备？**
  - 请按顺序排查 3 点：① 相机 `USB连接` 是否已改为 **`大容量存储`**；② 数据线是否支持数据传输（换一根原装手机数据线试试）；③ 手机系统设置里是否打开了 **`OTG 连接`**。
- **Q3：这东西安全吗？会不会把相机刷变砖或影响保修？**
  - 不会刷写任何固件分区和主板芯片，所有程序只在临时内存中运行，关机拔电池就和从未用过一样。唯一持久化文件仅是隔离在 `/log/a7r4_cfg.bin` 的几百字节配置记录，也可在 App 或菜单内一键清除。
- **Q4：我的相机是 A7R4A（`ILCE-7RM4A`）或者固件不是 1.20，能用吗？**
  - **不能！** 本项目内存地址严格对应 `ILCE-7RM4` 固件 `1.20`，请勿在其他型号或固件版本上尝试。

---

## 更新日志与技术特性

### V3.3.1 双重曝光新增独立启动开关与单次自动关闭（最新）
- **独立启动开关防误触**（[`a7r4_double_exp.c`](addon/src/modules/a7r4_double_exp.c) · [`a7r3_native_tab7.c`](addon/src/modules/a7r3_native_tab7.c)）：
  - 第 8 页重构为 **4 行**：顶部新增 **`双重曝光开关`**（`关闭` / `单次开启` / `连续开启`），取代旧版分离的「开始/停止」动作项；
  - 默认永远为 **`关闭`**（开机不持久化开启态），彻底杜绝日常拍 JPG 误触发；
  - 推荐的 **`单次开启`** 在拍完 1 组并合成后**自动切回「关闭」**，无需手动二次停止；拍到一半随时将开关切回 **`关闭`** 即可立刻停止并清残影（合成中则延迟至写完后安全关闭）。

### V3.3.0 新增第 8 页「双重曝光」与第 9 页「定时 B 门 + 长曝 14-bit RAW」

整合上游 [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) v73 稳定版模块，拓展菜单升级为 **9 页**，并将参数纳入 `/log/a7r4_cfg.bin` v4 自动记忆（向下兼容 v2/v3）：

### 第 8 页 · 双重曝光（机内 60MP 全分辨率 JPEG 合成）
- **支持功能**（[`a7r4_double_exp.c`](addon/src/modules/a7r4_double_exp.c) · [`a7r4_de_core.c`](addon/src/modules/a7r4_de_core.c)）：
  - **5 种混合模式**：滤色 / 明亮 / 平均 / 加法 / 黑暗；
  - **张数**：2 / 3 / 4 张；
  - **取景残影**：关闭 / 25% / 40% / 60%（已与第 6 页 Wi-Fi 二维码卡片互斥防重叠）；
  - 内嵌 `libjpeg-turbo`（ARM NEON 加速）全分辨率流式解编码，合成后补齐 Sony 原厂 XMP/MPF 与 1616×1080 预览图，回放完全正常。
- **使用流程说明（请务必先看）**：
  1. **前提**：相机照片格式必须包含 **JPEG**（`JPEG` 或 `RAW+JPEG`，纯 RAW 不会触发）。
  2. **开启**：在第 8 页选好模式、张数和残影透明度后，点 **「开始双重曝光 → 立即开始」**，然后手动按 `MENU` 退回拍摄界面（**不会自动按快门**，此时进入后台等待新照片状态）。
  3. **拍第 1 张（出现残影）**：手动按快门拍第 1 张；约 1 秒后第 1 张会自动以半透明残影叠加在实时取景画面上供对位（中途按回放看图会暂停残影，退出回放自动恢复）。
  4. **拍完剩余张数（自动合成）**：对好位后手动按快门拍第 2 张（或第 3/4 张）；拍齐后自动关残影并在机内合成，**直接覆盖最后一张 JPG**（前面几张原图仍保留在 SD 卡中）。
  5. **连续组模式与退出**：**合成完一组后不会自动退出双重曝光**，而是自动以当前照片重建基线等待下一组（方便连续创作）；拍完不想再用时，请回到第 8 页点 **「停止双重曝光 → 立即停止」** 退出。

### 第 9 页 · 定时 B 门 + 长曝 14-bit RAW
- **定时 B 门**（[`a7r4_bulb.c`](addon/src/modules/a7r4_bulb.c)）：支持 `关闭 / 45–600 秒预设 / 自定义（1–600 秒，33 档）`。在 **M 档将快门调至 `BULB`** 后，按一次快门即可松手，相机自动保持设定秒数后释放（曝光中途再按一次快门可提前结束）。
- **长曝 14-bit RAW**：纯内存运行期对 `av-cam.bin` 打入 4 字节补丁，解除 B 门/长曝光回落 12-bit 限制、输出真 14-bit RAW（建议：**未压缩 RAW、关闭静音拍摄、关闭长时曝光降噪**；可用 [`toolkit/tools/check_arw_bit.py`](toolkit/tools/check_arw_bit.py) 检验 `stride=1` 真 14-bit）。

---

## V3.2.3 相册回放对焦点显示稳定性修复

- **修复回放放大查看时焦点框残留问题**（[`a7r4_pbctx.c`](addon/src/modules/a7r4_pbctx.c) · [`a7r4_pb_focus.c`](addon/src/modules/a7r4_pb_focus.c)）：
  - 挂钩 `viewUnified2.so` 的 `ViewZoomPb` 虚表（view ID `0x25`），无论通过按键、拨轮还是触屏双指进入回放放大，焦点框均立即隐藏，放大平移或放大态切图不再停留于全图坐标；退出放大后自动恢复。
- **修复单张照片转动波轮时小框花屏色块 / 大框图标残缺问题**（[`a7r4_fb.c`](addon/src/modules/a7r4_fb.c)）：
  - 状态采样由首尾 2 点扩展为 9 点均匀采样；像素绘制改为按需脏写（无变化时 0 写入、单像素被擦立即修补），并在刷新背景缓存 `orig` 时过滤焦点框自身颜色，杜绝色块残影与局部缺角。

---

## V3.2.2 新增第 7 页「机内 INT8 AI 目标识别与追焦」+ 鸟类提速校准

- **移植并深度优化机内纯内存 INT8 AI 目标检测与自动追焦**（[`a7r4_tiny_ai.c`](addon/src/modules/a7r4_tiny_ai.c)，源自 [BlackMaple1203/A7R4-Enhanced](https://github.com/BlackMaple1203/A7R4-Enhanced)）：
  - **纯内存、零内核模块**：直接读取 `/proc/udm/dmm_units` 索尼 ISP 原生取景帧（全图硬件 `L1 320×213` / SAHI `L0 640×426` 2×/2.5× 局部裁剪），3 核并行 INT8 推理，取景屏实时画框并自动联动索尼原厂实时追焦（`doTrackingOn`）；已与第 6 页 5GHz 快传二维码卡片互斥防重叠。
  - **Cortex-A5 真机极限提速优化**：
    - 采样器重构为 32-bit 整字读取 + 相邻像素缓存复用 + 全图直采硬件 `L1`，大幅降低 `/dev/mem` 非缓存总线事务；
    - `PW1x1` 内核去除 `volatile` 屏障，提前预取 4 像素并交错调度 ARMv7-A `sxtb16`/`smlad`，并使用 **`-mcpu=cortex_a5 -O3`** 独立编译；
    - 帧内零 `futex` 多核屏障 + 热力图背景快速剪枝 + 倒数乘法替代逐类除法 + OSD 框 2px 死区防抖。
  - **SD 卡 `/AI_MODELS/` 升级公共 `Fsys_*` API**：原生通吃 FAT32 / exFAT 与双卡槽，自动过滤 macOS `._*` 隐藏文件并支持 `/log/a7r4_cfg.bin` v3 自动记忆（兼容旧 v2 配置）。
- **彻底修复鸟类模型识别率低与速度慢的问题**（[`tools/tune_bird_models.py`](tools/tune_bird_models.py) · [`sd_pack/AI_MODELS/`](sd_pack/AI_MODELS/)）：
  - 校准原版被压制的鸟类分类偏置并新增 2 个极速打鸟模型（全部 IEEE CRC32 校验通过）：
    - **`09_bird_eco80_fast.a7ai`**（`80×56`，`4.56M MACs`，**比 `03` 快 4.3×**，鸟/车/飞机极速版）
    - **`08_bird_fast_v2.a7ai`**（`96×64`，`6.67M MACs`，**比 `03` 快 3×**，打鸟专精高召回均衡版）
    - 同时校准 `03_sky_air_bird.a7ai`（鸟 `+1.05`）、`04_bcp_univ_v3.a7ai`（鸟 `+0.75`）、`05_wildlife_pets.a7ai`（鸟 `+0.85`）。
  - 附带 **10 个 `.a7ai` SD 卡扩展模型**（飞鸟/飞机/鸟车飞机/萌宠野生动物/赛车交通/人像运动球类）+ 内置飞机专精 v3 模型（免拷卡直用）。

---

## V3.1.3 原生色彩校准胶片包升级

- **彻底修复 V3.1.2 胶片模拟偏色与高光发灰问题**（[`tools/build_film_pack.py`](tools/build_film_pack.py)）：
  - V3.1.2 直接用无约束 3×3 最小二乘拟合暗房相纸 `.cube` 导致中性灰绿通道偏移、高光白点被压至 ~82% 与植物串色；V3.1.3 全面重构为 **Sony ISP 原生相对 3×3 线性矩阵 + 96 点 Gamma 色彩科学**，并内置自动化色度护栏（中性灰绿/品偏移 `|tint| ≤ 0.052`、高光白点 `g[79] ≥ 975`、暗部不死黑 `g[15] ≥ 210`），实机验证发色通透自然、零偏色。
- **38 款原生校准胶片模拟（按品牌拆分为 3 个 `.zplook` 包）**：
  - [`Fujifilm_Pack.zplook`](sd_pack/LUT/Fujifilm_Pack.zplook)（15 款富士：Classic Neg / Classic Chrome / Nostalgic Neg / Eterna / Pro 400H / C200 / Superia 400·800·1600 / Provia 100F / Velvia 50·100 / Astia 100F / FP-100c / Acros 100）
  - [`Kodak_Pack.zplook`](sd_pack/LUT/Kodak_Pack.zplook)（13 款柯达：Portra 160·400·800 / Gold 200 / UltraMax 400 / Ektar 100 / Ektachrome E100 / Kodachrome 64·200 / Vision3 250D·500T / Tri-X 400 / T-Max 400）
  - [`Classic_Films_Pack.zplook`](sd_pack/LUT/Classic_Films_Pack.zplook)（10 款经典/电影/黑白：CineStill 800T / Ricoh Positive / Leica Natural / Cine Teal-Orange / Agfa Vista 200 / Agfa Precisa 100 / Polaroid 669 / Ilford HP5 Plus 400 / Ilford Delta 400 / Rollei Retro 80S）

---

## V3.1.2 拓展菜单 SD 卡刷新修复

- **彻底修复拓展菜单刷新 SD 卡 LUT 经常失败的老 Bug**（[`a7r4_lut.c`](addon/src/modules/a7r4_lut.c) · [`a7r3_native_tab7.c`](addon/src/modules/a7r3_native_tab7.c)）：
  - SD 卡扫描与读取首选经过实机验证的 `libInfraFsys.so` 公共 `Fsys_*` API（正斜杠路径，原生通吃 **FAT32 / exFAT** 及双卡槽 `B:` 卡槽 1 / `A:` 卡槽 2），循环读满直到 EOF，杜绝短读截断与 CRC 校验失败；同步修复旧兜底分支大小写循环路径拼接错误并过滤 macOS `._*` 隐藏文件。
  - **点开第 3 页「选择 LUT 包」自动静默重扫 SD 卡**（~10ms，不打断当前 LUT 效果）；点击「刷新SD卡 LUT 列表」明确提示卡包数与 LUT 数量（如 `刷新成功！3 个卡包 / 15 个 LUT`）并优先保持原选中包。

---

## V3.1 无线快传稳定性与兼容性升级

- **5GHz ↔ 2.4GHz 无感秒切，彻底解决切频段卡死**：频段互切改为仅重启用户态守护进程的热切换（~1 秒完成，绝不卸载/重载 `bcmdhd` 内核驱动与断电）；引入单 Worker 请求合并状态机与 Framebuffer Overlay 互斥锁，杜绝快速操作竞态与驱动死锁。
- **5GHz 高速传输大幅加固**：锁定 BCM4339 稳定 20/40MHz 带宽（关闭与原厂 `wpa_supplicant` 冲突的 80MHz 动态跳频与 `txbf`/`roam`）、启用 `dhd_slpauto=0` 与原厂本机区域双高功率 NVRAM、禁用低 ACK 踢下线（`disassoc_low_ack=0`）；HTTP 发送层完整支持 `EINTR`/`EAGAIN` 续传，连接池扩容至 24 路并对大文件流单独限流（3 路），彻底解决 iOS Safari / Android 并发连接堵死首页的问题。
- **双卡槽映射修正与视频缩略图完善**：修正 A7R4 盘符映射（`B:` = 卡槽 1、`A:` = 卡槽 2）；视频 `THMBNL` 封面改为 32 KB 分块流式发完整个文件（彻底消除高清视频封面底部灰块截断），新增 FAT 时间戳核验与唯一文件指纹 URL（`&v=...`）杜绝浏览器缓存串图，支持缩略图与多选 ZIP 失败自动重试及实时速率显示（MB/s）。

---

## V3.0 核心新特性（第 6 页「无线快传相册」）

1. **机内 5GHz 扫码无线快传网页相册**（[`a7r4_wifi_share.c`](addon/src/modules/a7r4_wifi_share.c) · [`a7r4_qr.c`](addon/src/modules/a7r4_qr.c) · [`a7r4_share_web.h`](addon/src/modules/a7r4_share_web.h)）
   - **原生驱动 BCM4339 5GHz 高功率热点**：一键拉起纯 SoftAP（默认 `A7R4-Share` / `12345678`，优先 5GHz `Ch149 → Ch36 → Ch6` 自动回退），加载双高功率 NVRAM 并关闭芯片节能休眠，~2 秒快速起网；也支持 `2.4GHz 兼容` 与 `仅网页 (已有Wi-Fi)` 模式。
   - **防手机“无网断连”黑科技**：DHCP 刻意不下发默认网关，小米 HyperOS / Android / iOS 会识别为纯局域网直连，**不会弹窗断网踢回移动数据，传图时手机 5G 流量仍可正常上网！**
   - **离屏防撕裂双二维码卡片**：全 freestanding C 实现的 ISO/IEC 18004 二维码编码器，内存离屏预渲染 + 32-bit 整行高速拷贝，零闪屏零撕裂；左码扫连 Wi-Fi、右码扫直开相册；**按 `MENU` / 方向键瞬间无痕收起二维码**（彻底免疫眼感应/传感器误触发），后台继续全速传图。
   - **原生关机/休眠自动下电保护**：挂接系统 `onStopping` / `onSuspending` 钩子，开着热点直接拨动电源开关也能自动停服、卸载驱动并安全关机。
   - **免装 App 的手机端网页相册 (`http://192.168.43.1:8080`)**：
     - 自动扫描 **A7R4 双卡槽（卡槽 1 / 卡槽 2）**，按日期分组 + `全部 / JPG / RAW(ARW) / 视频(MP4) / 卡槽1 / 卡槽2` 筛选；
     - 秒速提取 JPG EXIF 缩略图 / ARW 内嵌预览图 / MP4 原厂 `THMBNL` 封面；
     - 完整支持 **HTTP Range 断点续传** + `TCP_NODELAY` + 64KB 均衡发送缓冲（手机在线拖放播 4K MP4、32KB 恒定内存流式下载 122MB 无压缩 ARW）；
     - 支持 **多选纯前端无压缩打包 `.zip` 一键下载**，以及可选随机 6 位访问 PIN 码。

---

## 完整特性一览（V2.0 + V3.3.1）

- **全 9 页相机设置自动记忆（v4）**（[`a7r4_persist.c`](addon/src/modules/a7r4_persist.c)）：自动持久化第 1–5 页、第 7 页 AI、第 8 页双重曝光与第 9 页定时 B 门 / 14-bit RAW 全部设置至隔离日志分区 `/log/a7r4_cfg.bin`（带魔数与 FNV-1a 校验，兼容 v2/v3），换电池/重启/格式化 SD 卡不丢失；支持相机内「恢复全部默认设置」或 Android App 一键「清除记忆」。
- **原生 Android 免 Root 随身注入器 V3.3.1**（[`android_app/`](android_app/)）：双头 Type-C 直连手机 **3–5 秒随身注入**，内置 V3.3.1 `.so` 与 38 款原生校准胶片模拟 LUT 兜底包、支持自定义 `.so` 与查看相机日志（含 `A7R4_WIFI_*` 与 `A7R4_AI_*` 摘要）。
- **Windows 实机兼容修复**：自动加载 `libusb-package`、兼容磁盘权限异常、修复 `PID 0x0336` 大文件 USB ZLP 拆包问题。
- **全套工具链**（[`tools/`](tools/) & [`sd_pack/`](sd_pack/)）：只读 NVRAM/全分区备份工具（[`backup_camera.py`](tools/backup_camera.py) / [`dump_flash.py`](tools/dump_flash.py)）、S-Log3 `.cube` → 机内直出 `.zplook` 转换器（[`cube_to_zplook.py`](tools/cube_to_zplook.py)）、16 款胶片模拟 LUT 生成器与 8 款物理合成快门 WAV 生成器。

---

## 目录结构

```text
.
├── addon/                 # A7R4 扩展菜单 V3.3.1 C 源码（9 页全功能：LUT / AI / 5GHz 快传 / 双重曝光 / 定时 B 门）
├── android_app/           # Android 原生免 Root 随身注入器 V3.3.1 源码与打包脚本
├── toolkit/               # USB Service Mode 协议栈（含 Windows 兼容修复）与预编译 V3.3.1 .so
├── tools/                 # 备份、.cube 转 .zplook、快门音效/LUT 生成、ziglang V3.3.1 交叉编译脚本
├── sd_pack/               # 可直接拷入 SD 卡根目录的 LUT/、AI_MODELS/ 与 SHUTTER_SFX/ 资源包
├── push_a7r4.py           # Windows / 跨平台一键注入入口（自动同步内置 LUT）
├── A7R4_Push_Win.bat      # Windows 一键双击注入脚本
├── a7r4.sh                # macOS 一键注入入口
└── requirements.txt       # Python 依赖清单
```

---

## 进阶玩法与源码编译（开发者）

### 自定义 S-Log3 `.cube` 转机内直出 LUT
```powershell
python tools/cube_to_zplook.py --cine SL3SG3C.cube --sg3 SL3SG3.cube --name My709 --out sd_pack/LUT/My709.zplook
```
将生成的 `.zplook` 复制到 SD 卡根目录 `/LUT/`，即可在拓展菜单第 3 页刷新加载。

### 从源码重新编译 V3.3.1 `addon_a7r4_stage2.so`
需自行从本机或官方 A7R4 FW 1.20 固件提取 `libc-2.11.2.so`、`libdl-2.11.2.so`、`libpthread-2.11.2.so` 放入 `fw_lib/`（本仓库不包含 Sony 版权固件文件）：
```powershell
python -m pip install ziglang pyelftools
python tools/build_v3_addon.py
```

---

## 免责声明与致谢

- 本项目仅供学习与逆向技术研究，与 Sony 官方无关；任何固件及相关商标版权归 Sony 所有。
- 请务必先备份相机设置与存储卡，且仅用于 **ILCE-7RM4 FW 1.20**，切勿直接套用于其他机型或固件版本。
- 致谢：
  - [Kailujiang/A7R4-Addon](https://github.com/Kailujiang/A7R4-Addon) — A7R4 扩展菜单主体与内核 LUT 移植
  - [BlackMaple1203/A7R4-Enhanced](https://github.com/BlackMaple1203/A7R4-Enhanced) — 机内纯内存 INT8 AI 目标检测、追焦联动与 `.a7ai` 模型（第 7 页移植自该项目）
  - [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) — Sony USB Service Mode 协议（MIT）
  - [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) — 无线快传相册与 BCM4339 5GHz AP 思路启发
  - A7R3 / A6400 / A7R4A 社区扩展菜单研究者们
