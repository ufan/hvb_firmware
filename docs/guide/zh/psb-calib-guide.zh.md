# 产线出厂校准操作手册 — `psb-calib`

*(English version: [../psb-calib-guide.md](../psb-calib-guide.md))*

本文档为工厂产线校准员与质检人员（QC）的标准作业指导书（SOP），用于操作 **`psb-calib`**（Windows 下为 **`psb-calib.exe`**）——面向批量产线的 Tier 1 全屏向导式出厂校准与闭环自检工具，覆盖 `jw_hvb`（高压）与 `jw_lvb`（低压 10 通道）板卡。

> **校准工具体系定位分工：**
> - **产线操作员（`psb-calib`）**：按本文档操作——傻瓜式工装接线向导、准自动扫点、闭环自检 `合格`/`不合格` 判定与单页 A4 PDF 报告导出（无需任何公式计算）。
> - **校准数学原理、电路禁忌与仪表参数**：见 [`calibration-theory.zh.md`](calibration-theory.zh.md)
> - **专家 CLI/REPL 与自动化脚本（`psb-factory` / `tools/factory/*.py`）**：见 [`psb-factory-reference.zh.md`](psb-factory-reference.zh.md)

---

## 1. 工位准备清单

| 物品 | 要求 | 说明 |
| --- | --- | --- |
| **上位机校准工具** | `psb-calib`（Linux）或 `psb-calib.exe`（Windows） | 发行包已自带 SIL OFL 开源中文字体目录 `fonts/NotoSansSC-*.otf` |
| **供电与 RS-485 通信** | 24 V 直流供电 + USB 转 RS-485 串口 | 默认 `115200 8N1`、从站地址 `1`；Linux 需加入 `dialout` 用户组 |
| **专用高压校准工装** | `JW_HVB_CAL_FIXTURE`（详见 [`ref/jw_hvb/cal_fixture_design.md`](../../../ref/jw_hvb/cal_fixture_design.md)） | 带 4 mm 护套插孔 `J_HI0`/`J_GND0`、`J_HI1`/`J_GND1` 及负载开关 `SW_LOAD0`（`1 GΩ`）/ `SW_LOAD1`（`2 GΩ`） |
| **基准万用表（仅 `jw_hvb`）** | **汉泰 `HDM3065-2000V-50A`** + **`2000 V` 耐压表笔** | 红表笔插面板 **`2000 V DC` HI** 孔（严禁插 1000 V 孔），黑表笔插 **`LO`** 孔 |
| **扫码枪（可选）** | USB 键盘口条码枪 | 直接将 PCB 条码扫入画面一的 `板卡序列号 (SN)` 框 |
| **A4 打印机与印章** | A4 黑白或彩色激光打印机 | 导出严格 **单页 A4** PDF（无需骑缝章），直接打印签字加盖质检专用章留档 |

---

## 2. 高压安全禁忌与基准仪表连接（`HDM3065-2000V-50A`）

### 2.1 `jw_hvb` 校准工装接线禁忌

1. **严禁将万用表黑表笔（`LO`）接至 `TP6 (Vout-)` 或 MCU 数字地 `GND`！** 必须插在工装上当前被校通道的黑色隔离地插孔 **`J_GND0`**（CH0）或 **`J_GND1`**（CH1）。
2. **两次扫描校准期间，负载开关 `SW_LOAD0` / `SW_LOAD1` 必须保持 `断开 (OPEN)`**；仅在最后阶段画面提示进入“闭环带载自检”时才拨至 **`接入 (ON)`**。
3. **严格执行 Step 2 前 `< 5 V` 拔表笔检查：** 当 `psb-calib` 提示拔除万用表时，必须将红黑表笔彻底从 `J_HIn`/`J_GNDn` 拔出悬空，软件会读取万用表确认电压 `< 5 V` 后才允许进入空载输出校准。

### 2.2 汉泰 `HDM3065-2000V-50A` 接口配置（网口 / USB / 串口）

在画面一（或启动参数 `--dmm <uri>`）支持以下四种连接方式：

1. **网口 LAN SCPI（固定工位首选）：**
   - 格式：`scpi://<仪表IP>:5025`（例如 `scpi://192.168.101.9:5025`）。
2. **USB 接口自动识别（`usb` / `usbtmc://auto`）：**
   - 用 USB-B 数据线连接工位电脑与万用表背面 `USB Device` 接口。
   - **Linux（内核 `/dev/usbtmc*`）：** 无需安装 NI-VISA；配置一条 udev 规则即可免 root 访问：
     ```sh
     echo 'SUBSYSTEM=="usbmisc", KERNEL=="usbtmc*", MODE="0666", GROUP="plugdev"' | \
       sudo tee /etc/udev/rules.d/99-hantek-usbtmc.rules
     sudo udevadm control --reload-rules && sudo udevadm trigger
     ```
   - **Windows（官方 VISA 或免 VISA 的 WinUSB）：**
     - **方式一（官方驱动/VISA）：** 安装汉泰/是德/NI-VISA 驱动，`psb-calib.exe` 运行时自动动态加载 `visa64.dll`（无需额外开发包）。
     - **方式二（纯绿色免 VISA 方案）：** 若工位电脑未安装庞大 VISA 套件，可用 [Zadig](https://zadig.akeo.ie/) 将 `HDM3065` 设备驱动切换为 `WinUSB`，`psb-calib.exe` 将直接通过 Windows 系统自带 `winusb.dll` + `setupapi.dll` 发送标准 USBTMC 指令。
   - 也可精确指定设备 URI：`usbtmc:///dev/usbtmc0`、`usbtmc://049f:605e` 或 `usbtmc://USB0::...::INSTR`。
3. **USB 转串口 SCPI：** `serial:///dev/ttyUSB1?baud=115200`（Linux）或 `serial://COM4?baud=115200`（Windows）。
4. **手动录入（`manual`）：** 若万用表未接数据线，每个高压稳态平台弹出输入框，由操作员目视万用表输入读数。

---

## 3. 启动与工位参数记忆

```sh
# Linux（桌面发行包目录或仓库根目录执行）：
./host/bin/psb-calib

# 可选：只读连通性预检（绝不使能高压输出）：
./host/bin/psb-calib --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --probe
./host/bin/psb-calib --port /dev/ttyACM2 --slave 1 --dmm usb --probe

# 可选：导出单页 A4 样例 PDF 证书验证排版：
./host/bin/psb-calib --export-sample-pdf /tmp/sample_hvb.pdf --sample-board hvb
```

Windows 下直接双击 **`psb-calib.exe`**，或在终端中运行 `.\psb-calib.exe --port COM3`。

工位配置（串口、波特率、从站号、万用表 URI、操作员/复核员工号、工装编号、面板丝印命名、报告输出目录与 SN 自增计数）会自动保存在 `cal_station.toml`（Linux 为 `~/.config/psb/cal_station.toml`，Windows 为 `%APPDATA%\Jianwei\PSB\cal_station.toml`，亦可用 `--station-config <路径>` 指定）。

---

## 4. 向导操作流程（三画面循环）

```mermaid
flowchart TD
    S1["画面一：扫码输入 SN + 自动探测板卡/万用表 + 选择模式"]
    BR{"板型与模式?"}
    H0_W["画面二 (CH0 Step 1)：确认 SW_LOAD0/1 断开；万用表插 J_HI0 & J_GND0"]
    H0_1["自动完成 CH0 meas-v 扫点 + 安全降压 + 提交 v_cal"]
    H0_U["提示拔出万用表 (< 5 V 软件防呆确认)"]
    H0_2["自动完成 CH0 Step 2 空载 out + i_cal_b + 提交"]
    H1["对 CH1 重复 Step 1 -> 拔表笔 -> Step 2 (J_HI1 & J_GND1)"]
    SL["提示拨上负载开关：SW_LOAD0 (1 GOhm) & SW_LOAD1 (2 GOhm) ON"]
    HSC["jw_hvb 自校准：确认表笔已拔 & SW_LOAD 断开 -> 自动扫点"]
    LSC["jw_lvb 自校准：确认 10 路全空载 -> 继电器逐路吸合采集零偏"]
    CHK["完整闭环自检：软重启 -> NVS 逐位回读 -> Normal 带载/空载复检 -> <20 V 放电确认"]
    S3{"画面三总评"}
    PASS["合格 PASS 绿牌 -> 导出单页 A4 PDF 打印盖章 -> SW_LOAD 复位断开 -> 下一块板"]
    FAIL["不合格 FAIL 红牌 -> 查看失败项明细 -> 重测单通道/整板 或 导出 FAIL 报告随维修流转"]

    S1 --> BR
    BR -->|"jw_hvb 仪器校准 (官方)"| H0_W --> H0_1 --> H0_U --> H0_2 --> H1 --> SL --> CHK
    BR -->|"jw_hvb 自校准 (应急)"| HSC --> CHK
    BR -->|"jw_lvb 自校准 (官方 10 路)"| LSC --> CHK
    CHK --> S3
    S3 -->|"4 项门禁全部通过"| PASS
    S3 -->|"任一项失败或中止"| FAIL
```

### 画面一：工位接入与扫码（Station & Board Entry）

1. 首轮核对串口、万用表接口（网口 / USB / 串口 / 手动）、操作员/复核员、工装编号及报告目录（次日重开自动沿用）。
2. 点击 **`[探测板卡与万用表]`**：
   - **被测板卡 (DUT)** 变绿，显示板型（`jw_hvb rev B` 或 `jw_lvb`）、固件版本与温湿度（`SHT31` / `BME280`）。
   - **基准仪表 (HDM3065)** 变绿，显示 `*IDN?` 序列号。
3. 使用扫码枪扫描 PCB 条码（或点击 `[自动递增 SN]`）。
4. 确认校准模式：
   - **`jw_hvb`**：出厂默认 **`仪器校准 (Instrumental)`**；仅无外部基准表时选 `自校准`。
   - **`jw_lvb`**：探测到 `jw_lvb` 后**自动锁定为 `自校准`**（10 通道继电器吸合空载零偏校准，无需外接仪表）。
5. 点击 **`[开始校准向导 ->]`**。

### 画面二：傻瓜式接线向导与准自动校准（Guided Run）

屏幕上方展示 `JW_HVB_CAL_FIXTURE` 工装俯视示意图，**高亮框出当前步骤需要操作的插孔与开关**：

- **CH0 Step 1**：确认 `SW_LOAD0`/`SW_LOAD1` 为 **`断开 OPEN`**，将红表笔插入 **`J_HI0`**、黑表笔插入 **`J_GND0`**（切勿接 `TP6`），按回车确认 **`[✓ 已按图完成接线，继续下一步]`**。
- 校准扫点期间顶部亮起红色 **`⚡ 高压输出运行中`** 警示条，切勿触碰板卡；任何时刻按 **`Esc`** 都会执行**阶梯安全降压至 `0 V OFF`** 并安全中止。
- **`[拔出表笔提示]`**：输出已安全归零并关闭；将红黑表笔彻底拔出后按回车，软件实测 DMM 残压 **`< 5 V`** 方可进入 CH0 Step 2 空载输出与电流零偏校准。
- 自动引导至 **`CH1`** 重复（`J_HI1` / `J_GND1`）。
- 全部系数提交至 Flash Bank 2 NVS 后，系统提示将 **`SW_LOAD0 (1 GΩ)`** 与 **`SW_LOAD1 (2 GΩ)`** 拨至 **`接入 ON`**，自动执行四步**闭环自检**：
  1. 软重启（`SoftwareReset`）并校验运行时间归零重启成功；
  2. NVS 校准寄存器逐位回读一致，且 `MEASUREMENT_STALE == 0`；
  3. Normal 正常工作模式下输出电压与 `1 GΩ` / `2 GΩ` 负载电流线性度校验（`600 / 1200 / 1800 V`，误差 `≤ ±7%`）；
  4. 确认所有通道关闭且输出泄放至 **`< 20 V`**。

### 画面三：合格/不合格判定、单页 A4 打印与批量循环

- **绿色横幅 `✓ 合格 (PASS — 准予出厂盖章留档)`：**
  - 自动生成：`<SN>_<时间戳>.pdf`（严格单页 A4）、`<SN>_<时间戳>.json` 以及追加写入 `<报告目录>/batch_ledger.csv` 产线台账。
  - **拆板提醒**：拆下 `jw_hvb` 前请务必按黄色提示将 **`SW_LOAD0` / `SW_LOAD1` 拨回 `断开 OPEN`**。
  - 打印单页 A4 报告，操作员签字并交质检复核盖章留档后，点击 **`[下一块板 (Next Board) ->]`**，SN 自动加 1 进入下一块板。
- **红色横幅 `✗ 不合格 (FAIL — 请按提示复测或转维修)`：**
  - 查看 4 项门禁明细与红色原因栏，可直接点击 **`[重测 CH0]`**、**`[重测 CH1]`** 或 **`[整板重测]`**；亦可将已生成的 `不合格` PDF 报告随板卡流转至维修工位。

---

## 5. 无界面命令行模式（`psb-calib --headless`）

自动化测试台、批处理脚本或单通道返修可直接调用 `psb-calib --headless`（原独立 Python 校准脚本 `jw_hvb_cal.py` / `jw_hvb_selfcal.py` / `jw_lvb_calibrate.py` 已收敛为调用此命令的薄包装层）：

```sh
# 1. 预检连通性与 2000 V 档位（无写入、无高压）：
./host/bin/psb-calib --headless --port /dev/ttyACM2 --slave 1 \
  --dmm scpi://192.168.101.9:5025 --mode instrumental --dry-run

# 2. jw_hvb 官方两步仪器校准（交互提示或通过 --barrier-cmd 集成夹具控制）：
./host/bin/psb-calib --headless --port /dev/ttyACM2 --slave 1 \
  --dmm usb --mode instrumental --expect-board hvb \
  --verify-loads 0:1e9,1:2e9 --sn JW-HVB-0001 --operator yong

# 3. 单通道返修（例如仅校准 CH0，跳过故障 CH1）：
./host/bin/psb-calib --headless --port /dev/ttyACM3 --slave 3 \
  --dmm scpi://192.168.101.9:5025 --channels 0 --verify-loads 0:1e9 --sn JW-HVB-A-01

# 4. 仅执行 Normal 模式带载电流复检（无需万用表与校准模式）：
./host/bin/psb-calib --verify-only --port /dev/ttyACM2 --verify-loads 0:1e9,1:2e9

# 5. jw_lvb 官方 10 通道自校准：
./host/bin/psb-calib --headless --port /dev/ttyACM0 --mode self --expect-board lvb --yes
```

在非 TTY 标准输入环境下，若未传入 `--yes` 或 `--barrier-cmd`，程序将拒绝上高压并返回退出码 `2`。退出码：`0` 合格/预检成功、`1` 失败、`2` 参数或安全预检拒绝、`130` 人工或信号（`SIGINT`/`SIGTERM`）安全降压中止。默认同样生成单页 A4 PDF、配套 JSON 及追加写入 `batch_ledger.csv`（可用 `--no-report` / `--no-ledger` 关闭）。

---

## 6. 常见故障处理

| 异常提示 | 原因与处理 |
| --- | --- |
| `serial port already owned: /dev/ttyACM*` | 串口被其他进程（`psb-svc`、`psb-tui`、串口助手）占用，关闭后再测。 |
| `No /dev/usbtmc* device found`（Linux） | 检查 USB-B 线及背面接口；按第 2.2 节添加 `99-hantek-usbtmc.rules` 权限规则。 |
| Windows 无法识别 USB 万用表 | 安装汉泰/是德/NI-VISA（`visa64.dll`），或用 Zadig 将该接口绑定为 `WinUSB`。 |
| 拔表笔确认一直提示 `>= 5 V` | 表笔未完全拔出或仍搭在高压残余节点上；拔出悬空后重试。 |
| Step 2 报“怀疑接有真实负载” | `SW_LOAD0` 或 `SW_LOAD1` 忘记断开，拨回 **`断开 OPEN`** 后重测该通道。 |
| 闭环复检负载电流超差 `±7%` | 确认 **`SW_LOAD0`（1 GΩ）** 与 **`SW_LOAD1`（2 GΩ）** 已可靠拨至 `接入 ON`，检查接触后重测通道。 |
| 输出了 `.md` 而非 `.pdf` | 发行包 `fonts/` 缺失且系统无中文字体；确保 `fonts/NotoSansSC-*.otf` 与可执行文件同级或通过 `--font-path` 指定字体。 |
