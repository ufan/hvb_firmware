# 工厂生产与上板调测流程指南（新板 Bring-Up）

*(English version: [../factory-procedures.md](../factory-procedures.md))*

本文档描述一块健为（Jianwei）电压控制板焊接完成后，从首次烧录到最终校准的完整 7 阶段流程。各阶段工具均位于 `tools/factory/` 下并按执行顺序编号；对于 `jw_hvb` 与 `jw_lvb` 存在差异的阶段，下文会明确给出分支说明。

*前置条件：已为目标板卡编译好固件（`../.venv/bin/west build -b jw_hvb -d build/jw_hvb applications/psb_controller` 或 `-b jw_lvb -d build/jw_lvb`），并已构建上位机工具（`cmake --preset linux-desktop -S host && cmake --build host/build/linux-desktop -j`）——详见 [`../build-tools.md`](../build-tools.md)。*

---

## 整体工厂流程（阶段 1–7）

```mermaid
flowchart TD
    S1["阶段 1：烧录固件 (01_flash/flash.sh)"]
    S2["阶段 2：确定性上板验证 (02_bringup/factory_bringup.sh --assert-fresh)"]
    S3["阶段 3：功能测试 (03_feature_test/board_test.sh)"]
    S4["阶段 4：压力测试 (04_stress_test/stress_test.py --mode qa)"]
    B{"板卡型号?"}

    LVB6["阶段 6：jw_lvb 自校准 (psb-calib 自校准 或 jw_lvb_calibrate.py - 官方正式流程)"]
    LVB_DONE["jw_lvb 合格单页 A4 PDF 盖章留档"]

    HVB5["阶段 5：DAC 线性度扫描 (05_sweep_test/dac_sweep_test.sh)"]
    DMM{"现场是否有 2000 V 万用表? (如 HDM3065)"}
    HVB7["阶段 7：官方两步仪器校准 (psb-calib + 专用校准板，或 jw_hvb_cal.py) - 跳过阶段 6"]
    HVB6["阶段 6：仅作应急备选的自校准 (psb-calib 自校准 或 jw_hvb_selfcal.py) - 严禁在阶段 7 后执行"]
    HVB_DONE["jw_hvb 合格单页 A4 PDF 盖章留档"]

    S1 --> S2 --> S3 --> S4 --> B
    B -->|"jw_lvb (无 DAC)"| LVB6 --> LVB_DONE
    B -->|"jw_hvb (高压 DAC)"| HVB5 --> DMM
    DMM -->|"有 (官方正式)"| HVB7 --> HVB_DONE
    DMM -->|"无 (现场应急)"| HVB6 --> HVB_DONE
```

---

## 1. 烧录（Flash）

```bash
tools/factory/01_flash/flash.sh --board jw_hvb --build-dir <build-dir>
```

适用于两款板卡与两种调试器。默认使用 J-Link；若使用 CMSIS-DAP 调试器（例如 Raspberry Pi Debug Probe），请加 `--runner openocd`。调试器接线、udev 权限配置及排障见 [`../flashing-and-debug-guide.md`](../flashing-and-debug-guide.md)。

## 2. 确定性上板验证（Deterministic Bring-Up）

```bash
tools/factory/02_bringup/factory_bringup.sh --build-dir <build-dir> --port <port> [--runner jlink|openocd]
```

适用于两款板卡。该步骤会先整片擦除（包含 NVS 配置/校准分区）再重新烧录，随后校验每个通道均准确落回文档化的 Kconfig 出厂默认值——而非仅仅做读写回环检查。它用于确认新板确实处于干净的出厂状态（若残留旧 NVS 数据，普通功能测试可能会静默放过）。完整参数说明见 [`../../../tools/factory/03_feature_test/README.md`](../../../tools/factory/03_feature_test/README.md)（本步骤的 `--assert-fresh` 与阶段 3 共用同一测试引擎）。

> **注意：** 对已完成校准的板卡，除非明确需要重置，否则切勿再次执行整片擦除，以免清空 Flash Bank 2 中的 NVS 校准系数。

## 3. 功能测试（Feature Test）

```bash
tools/factory/03_feature_test/board_test.sh --port <port> [--exercise-outputs]
```

适用于两款板卡（运行时自动发现通道数与能力位）。覆盖完整指令面：连通性、系统指令、单通道配置回环、能力位门控拒绝以及常开通道安全不变量。附加 `--exercise-outputs` 可在真实输出上执行开关动作验证。

## 4. 压力测试（Stress Test）

```bash
python3 tools/factory/04_stress_test/stress_test.py --mode ci --port <port>   # 快速 CI 门禁
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>   # 产线 QA 全面压测
```

适用于两款板卡。检验 Modbus 帧间隔、阻塞时间与吞吐率稳定性，而非仅仅检验功能正确性。`--mode ci` 用于固件变更前的快速回归门禁；`--mode qa` 建议每块新板在出厂调测时执行一次。详见 [`../stress-test.md`](../stress-test.md)。

## 5. 线性度扫描（Sweep Test）——仅 `jw_hvb`

```bash
tools/factory/05_sweep_test/dac_sweep_test.sh --port <port>
```

**不适用于 `jw_lvb`**——`jw_lvb` 没有 DAC（无 `CH_CAP_RAW_OUTPUT_DRIVE` 能力，通道仅支持固定电压开关）。对 `jw_hvb`，本步骤对每个具备 DAC 能力的通道执行线性度表征（原始 ADC 码 vs. DAC 码线性拟合，输出斜率、截距与 $R^2$），属于工程表征步骤，**不会修改任何校准系数**。建议每块新 `jw_hvb` 在校准前运行一次，提前筛出存在硬件非线性的通道。

## 6. 自校准（Self-Calibration）

按板卡型号分支——两者的脚本与定位完全不同：

**产线操作员首选：** 无论是 `jw_lvb` 还是 `jw_hvb`，产线批量作业均建议直接运行 **`host/bin/psb-calib`**（Windows 下 `psb-calib.exe`），完整引导流程与单页 A4 盖章报告见 [`psb-calib-guide.zh.md`](psb-calib-guide.zh.md)。下方 Python 脚本保留供研发与自动化流水线使用。

**`jw_lvb` —— 这是官方正式且完整的校准流程（非备选）：**

```bash
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port> --dry-run   # 先预览
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port>
```

`jw_lvb` 唯一具有明显个体离散性的轴是 ACS712 霍尔电流传感器的零电流偏置（`i_cal_b`）；增益与分压电阻精度足以直接保留出厂标称值。按设计无需外部基准仪表，脚本自动完成“采样 → 计算 → 写入”。完整物理原理解析见 [`calibration-theory.zh.md`](calibration-theory.zh.md) 第 6 节。

**`jw_hvb` —— 明确为无仪表时的应急备选，不是官方正式流程：**

```bash
python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port> --dry-run
python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port>
```

**仅在现场确实没有 `2000 V` 万用表/基准仪器时使用。** 该脚本以通道自身的 DAC 映射作为参考来拟合测量轴，无法发现输出路径与测量路径共有的绝对电压误差。**运行过程中会在高压输出端施加真实高压（默认高达满量程 90%，约 1800 V）**，执行前务必确保高压端安全隔离。

> **重要提示（`jw_hvb`）：** 当现场具备 `2000 V` 万用表（如 `HDM3065`）时，**请直接跳过阶段 6**，执行阶段 7（`jw_hvb_cal.py`），后者是阶段 6 的严格超集（同时覆盖 `meas-v`、空载 `out` 和空载 `i_cal_b`）。**严禁在执行完阶段 7（`jw_hvb_cal.py`）后再运行 `jw_hvb_selfcal.py`**——否则会用 DAC 自参考结果覆盖已由万用表溯源的 `v_cal_*` 系数。

## 7. 官方仪器校准（Real-Instrumental Calibration）——仅 `jw_hvb`

`jw_lvb` 无阶段 7——阶段 6 即为其完整官方校准流程。

```mermaid
flowchart TD
    PRE["预检查 (--dry-run)：校验 jw_hvb 与万用表 2000 V 档位 (SENS:VOLT:DC:RANG?)"]
    S1_WIRE["步骤 1 接线：2000 V HI 接 TP4，LO 接当前通道隔离地 GND1 (严禁接 TP6 或数字地)"]
    S1_RUN["步骤 1 (meas-v)：扫频 200..1800 V -> 同步采 raw_v 与 V_DMM -> 阶梯降压至 0 V OFF"]
    S1_FIT["拟合与提交 v_cal (门限：残差 < 5 V, int16)；10-25 MOhm 分流压降 100% 抵消"]
    BARRIER["断开隔离屏障 (0 V OFF)：拆下万用表与一切 1G/2G 负载；校验万用表读数 < 5 V"]
    S2_RUN["步骤 2 (空载)：空载扫频 200..1800 V -> 阶梯降压至 0 V OFF"]
    S2_FIT["以步骤 1 的 meas-v 拟合 out_cal + 实载保护 -> 空载 i_cal_b (保留 R26 出厂 i_cal_k=14901e-6)"]
    S2_COM["提交 out_cal 与 i_cal_b 至 NVS -> 退出校准模式 -> Normal 模式回读校验"]
    S3["可选步骤 3 (--verify-current-only)：Normal 模式接 1G/2G RI80 验证电流线性度 (+/-7% PASS)"]
    CERT["输出 JSON + Markdown + SVG 校准证书 & 软重启 NVS 持久化校验"]

    PRE --> S1_WIRE --> S1_RUN --> S1_FIT --> BARRIER --> S2_RUN --> S2_FIT --> S2_COM --> S3 --> CERT
```

**产线向导工具（推荐大批量生产）：** 使用 **`host/bin/psb-calib`**（`psb-calib.exe`）配合专用校准板 `JW_HVB_CAL_FIXTURE`，引导完成 `CH0/CH1` 两步扫描、`< 5 V` 拔表防呆、软重启 NVS 回读、`1 GΩ`/`2 GΩ` 闭环自检、`合格`/`不合格` 判定与单页 A4 PDF 报告导出（详见 [`psb-calib-guide.zh.md`](psb-calib-guide.zh.md)）。

> **校准前 PCBA 采样电阻必检门禁（`10 s`，整板断电）：** 阶段 7 保留默认增益 `i_cal_k = 14901 × 10⁻⁶`，而 `±5%` `RI80` 自检电阻（`±7%` 门限）无法拦截 `1%–2%` 的错贴厚膜采样电阻。上电校准前请在断电状态下直测 `TP6–GND1`（`R26`）与 `TP20–GND2`（`R64`），确认两路均 **`≤ 200.2 kΩ` 且通道间差值 `≤ 0.3%`**（`200 kΩ 0.1%` 薄膜 `PTFR1206B200KN9` / `TNPW1206200KBEEN`；详见 [`calibration-theory.zh.md`](calibration-theory.zh.md) 第 4 节）。

**专家自动化脚本（`jw_hvb_cal.py`）：** `tools/factory/07_instrumental_cal/jw_hvb_cal.py` —— 自动完成 `jw_hvb` 的标准两步电压校准（`HI → TP4, LO → GND1` 拟合 `meas-v` → 交互式断开万用表屏障 → 空载拟合 `out` 与空载 `i_cal_b`，同时保留板载 `0.1%` 采样电阻 `R26` 的出厂 `i_cal_k = 14901 × 10⁻⁶`），支持 `HDM3065-2000V-50A` SCPI（LAN TCP / USB-TMC）或手动输入、可选的 Normal 模式电流线性度验证（`--verify-current` / `--verify-current-only`），并自动生成 JSON + Markdown + SVG 校准证书。高压接线禁忌（`LO → GND1`，严禁接 `TP6`）详见 [`../../../tools/factory/07_instrumental_cal/README.md`](../../../tools/factory/07_instrumental_cal/README.md) 与 [`calibration-theory.zh.md`](calibration-theory.zh.md) 第 3–5 节。

```bash
# 1. 预检查（校验板卡与万用表 SCPI 2000 V 档位，不输出高压）：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port <port> --dmm scpi://<dmm-ip>:5025 --dry-run

# 2. 执行正式两步仪器校准（如需手持探头可加 --step1-countdown-s 8 倒计时提示音）：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port <port> --dmm scpi://<dmm-ip>:5025 --operator <name> --serial <sn>

# 3. 可选：独立执行 Normal 模式电流线性度验证（例如 CH0=1GΩ, CH1=2GΩ RI80）：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port <port> --verify-current-only --verify-current 0:1e9,1:2e9
```

**专家手动 REPL 备选工具（`psb-factory`）：** 如需单寄存器调试或手工录入两点拟合系数，可运行 `host/bin/psb-factory -p <port>`（源码位于 `host/factory/`）。完整 REPL 命令参考见 [`psb-factory-reference.zh.md`](psb-factory-reference.zh.md)，手算原理与示例见 [`calibration-theory.zh.md`](calibration-theory.zh.md) 第 1–2 节。

---

## 快速参考——完整命令序列

```bash
# jw_hvb（官方正式流程——有 2000 V 万用表时直接跳过阶段 6！）
tools/factory/01_flash/flash.sh --board jw_hvb --build-dir <dir>
tools/factory/02_bringup/factory_bringup.sh --build-dir <dir> --port <port>
tools/factory/03_feature_test/board_test.sh --port <port>
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>
tools/factory/05_sweep_test/dac_sweep_test.sh --port <port>
python3 tools/factory/07_instrumental_cal/jw_hvb_cal.py --port <port> --dmm <uri>     # 官方自动校准（替代阶段 6）
# 仅在无 2000 V 万用表时作为应急备选（严禁在 jw_hvb_cal.py 后执行）：
# python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port>
# 手动 REPL 备选：
# host/bin/psb-factory -p <port>

# jw_lvb
tools/factory/01_flash/flash.sh --board jw_lvb --build-dir <dir>
tools/factory/02_bringup/factory_bringup.sh --build-dir <dir> --port <port>
tools/factory/03_feature_test/board_test.sh --port <port>
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port>            # 官方正式流程，无需外部仪表
```

## 相关文档

- [`psb-calib-guide.zh.md`](psb-calib-guide.zh.md) —— 产线操作员校准 SOP（`psb-calib` 向导与单页 A4 打印盖章）
- [`calibration-theory.zh.md`](calibration-theory.zh.md) —— 三轴数学模型、`LO → GND1` 电路原理与 `HDM3065` 规格
- [`psb-factory-reference.zh.md`](psb-factory-reference.zh.md) —— 专家 `psb-factory repl/cli` 与脚本参考
- [`../test-tools.md`](../test-tools.md) —— 阶段 2–5 测试工具详解
- [`../flashing-and-debug-guide.md`](../flashing-and-debug-guide.md) —— 阶段 1 烧录与调试器配置
- [`../build-tools.md`](../build-tools.md) —— 上位机工具构建指南
