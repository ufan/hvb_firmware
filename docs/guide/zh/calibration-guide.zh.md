# 出厂校准指南 — `psb-factory`（`psb_factory_tui`）

本指南面向使用 Tier 1 **工厂校准工具**（`psb-factory`，兼容别名 `psb_factory_tui`）
对 Jianwei 电压控制板（`jw_hvb` / `jw_lvb`）进行校准的生产/技术人员。按
[ADR 010](../../adr/010-four-tier-host-architecture-and-sdk.md) 架构边界，校准模式仅
在 Tier 1 `psb-factory` 中提供（`psb-desktop`、`psb-tui`、`psb-svc`、`psb-gateway`
均不暴露校准入口）。

*(English version: [../calibration-guide.md](../calibration-guide.md))*

---

## 1. 校准的作用

每个通道通过一组三元线性系数 `y = x × k × 10^exp + b`，在三条独立轴上将原始硬件
码转换为物理量：

| 轴 | 系数字段 | 含义 |
|---|---|---|
| 输出 | `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `raw_dac = target × k × 10^exp + b` |
| 电压测量 | `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `measured_v = raw_adc_v × k × 10^exp + b` |
| 电流测量 | `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `measured_i = raw_adc_i × k × 10^exp + b` |

其中 `k` 为 `uint16_t` 尾数（`1–65535`）；`exp` 为 `int16_t` 十进制指数（合法范围
**-9 至 4**）；`b` 为 `int16_t` 偏移量。总增益为 `k × 10^exp`——这是一种十进制浮
点表示而非固定除数，因此同一套字段既能表达小于 1 的衰减前端（如 `jw_hvb` 的测量轴，
增益约 `0.001–0.015`），也能表达大于 1 的放大或粗分辨率前端（例如无衰减分压的 ADC
前端，或需要更高每伏 DAC 分辨率的低压输出级）。完整推导见
[`../parameter-reference.md`](../parameter-reference.md)。

各轴默认的 `exp` 与协议 v3.1 之前的固定除数完全等价：输出轴默认 `-4`（原 `/10000`），
两条测量轴默认 `-6`（原 `/1000000`，`jw_lvb` 电流轴默认 `-3`）。如果你校准的板卡保
持默认 `exp` 不变，可以完全忽略 `exp`，直接沿用第 5–6 节的两点拟合流程——只有当拟
合出的 `k` 超出当前指数下的 `uint16_t` 范围时才需要调整 `exp`。

**出厂（未校准）默认值**——板卡出厂时带有这些默认值，校准的目标是将其替换为单板实测值：

| 字段 | 通用 Kconfig 默认值 | `jw_hvb` 默认值 | `jw_lvb` 默认值 | 说明 |
|---|---|---|---|---|
| `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `32768 / -4 / 0` | `32768 / -4 / 0` | *（无 DAC，不使用）* | 近似 1:1 的标称 DAC 增益，未校准 |
| `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `1 / -6 / 0` | `2387 / -6 / 0` | `45177 / -6 / 0` | 原理图标称分压增益 |
| `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `1 / -6 / 0` | `14901 / -6 / 0` | `16113 / -3 / 按通道 DTS` | `jw_lvb` 使用 `1 mA/LSB`（`Current Unit Exp = -3`）及 `jw_lvb.dts` 中各通道的 `calib-current-b`——见第 7 节 |

---

## 2. 所需准备

- 板卡已上电，并通过 USB 转串口 / RS-485 Modbus RTU 适配器连接（例如
  `/dev/ttyUSB0`，115200 8N1，从站地址 1——均为默认值）。
- 已编译好的 `psb_factory_tui`（见第 3 节）。
- 对于 `jw_hvb`：一台经过校准的外部基准表——电压轴用高精度万用表（DMM），电流轴用
  基准电流源或精密负载（板卡自身的 ADC 读数正是被校准对象，不能作为真值基准）。
  （对于 `jw_lvb`：无需外部仪器，见第 7 节。）
- 一次只校准一个通道；固件在同一时刻只允许一个通道开启校准输出。

---

## 3. 编译与启动

```bash
cmake --preset linux-desktop -S host       # BUILD_FACTORY 默认已开启
cmake --build host/build/linux-desktop --target psb-factory -j
host/bin/psb-factory -p /dev/ttyUSB0       # 或兼容别名：host/bin/psb_factory_tui -p /dev/ttyUSB0
```

```
Usage: psb_factory_tui -p <port> [-b <baud>] [-i <slaveId>]
  -p, --port   串口设备（必填，如 /dev/ttyUSB0）
  -b, --baud   波特率（默认 115200）
  -i, --id     Modbus 从站地址（默认 1）
```

连接只在启动时建立一次。工具内部没有 `connect` 命令——如果端口或接线有误，请修复后
重新启动。退出会话输入 `exit`（或 `quit`）；同样没有 `disconnect` 命令，因为会话断
开后无法在 REPL 内重连。

---

## 4. 命令参考

以下命令均在启动后的 `factory>` 提示符下使用。

### 根级命令（任意工作模式下均可用）

| 命令 | 作用 |
|---|---|
| `info` | 协议/固件/型号/硬件版本/模式/运行时间概览 |
| `ch <n>` | 选择当前活跃通道（下方所有按通道操作的命令共用该选择） |
| `target <V>` | 设置当前通道的目标电压（仅限具备 `CH_CAP_RAW_OUTPUT_DRIVE` 的 DAC 通道） |
| `enable-cfg <0\|1>` | 设置当前通道的上电 / Automatic 模式期望开关状态 `CFG_OUTPUT_ENABLED`（仅限可开关固定电压通道，如 `jw_lvb` CH1–CH9） |
| `output on\|off\|immed\|zero` | 使能 / 平滑关断 / 立即关断（注：`zero` 映射为 `ForceOutputZero`，`PsbBoardSession` 在主机侧会拒绝该值，请使用 `off` 或 `immed`） |
| `fault clear\|clear-history` | 清除当前故障阻断 / 清除故障历史 |
| `measure` | 读取当前通道的 Vmeas、Imeas、目标值与状态 |
| `sys status` | 当前模式 + 各通道单行概览 |
| `sys mode normal\|auto` | 设置工作模式 |
| `sys save` / `sys load` | 将**系统配置（仅 `vc/sys`）**保存到 NVS / 从 NVS 重新加载——**绝不会**写入通道运行配置 `vc/chN/cfg` 或校准系数 `vc/chN/cal`（见第 9 节） |
| `sys factory-reset` | **警告：**调用 `erase_all()` 擦除整块 NVS——**会清空所有通道已保存的 `vc/chN/cal` 出厂校准系数**，并将系统配置恢复为默认值！ |
| `sys reset` | 对板卡执行软件复位，随后断开连接 |

### 校准子菜单（`cal ...`，需先解锁）

| 命令 | 作用 |
|---|---|
| `cal unlock` | 两步解锁并进入校准模式（原子操作） |
| `cal ch <n>` | 选择当前活跃通道（与根级 `ch` 共用同一通道选择） |
| `cal enable` / `cal disable` | 使能校准输出 / 禁用校准输出并将 DAC 清零 |
| `cal dac <code>` | 写入原始 DAC 码（`0–65535`，若配置了夹具安全上限则更低） |
| `cal sample` | 触发一次新鲜 ADC 采样，打印 `dac` / `adc_v` / `adc_i` |
| `cal read` | 打印上一次采样快照，不触发新采样（只读） |
| `cal coeff out\|meas-v\|meas-i <k> <b>` | 写入 `k` 与 `b`，保持当前 `exp` 不变 |
| `cal coeff out\|meas-v\|meas-i <k> <b> <exp>` | 同时写入 `k`、`b` 和十进制指数 `exp`（`-9..4`） |
| `cal coeff show` | 打印当前通道的三轴系数（`k` / `exp` / `b`） |
| `cal commit` | 将当前通道的校准系数持久化到 NVS（`vc/chN/cal` 唯一写入路径） |
| `cal status` | 当前模式 + 各通道校准输出/DAC/ADC 概览（只读） |
| `cal safe` | 禁用**所有**通道的校准输出并将 DAC 清零 |
| `cal watch adc\|measure\|status\|all [interval]` | 实时刷新监控（只读）；按任意键停止 |
| `cal exit-cal` | 退出校准模式，恢复进入前的工作模式 |

---

## 5. 校准流程走查（`jw_hvb`）

![校准会话](../assets/calibration-session-zh.png)

1. **解锁**：`cal unlock` —— 两步解锁与进入校准模式作为一条原子命令执行，成功后会
   打印简要命令提示。
2. **逐通道**重复以下步骤：
   - `cal ch <n>` 选择通道，`cal enable` 使能校准输出。
   - 至少采集两个 DAC 点（点数越多线性拟合越稳健）：`cal dac <code>`，随后执行
     `cal sample` 触发并打印原始读数；每次采样同时记录外部基准表的读数。
   - 按轴离线计算 `k`（若当前 `exp` 下无法容纳则一并调整 `exp`）和 `b`（见第 6 节）。
   - 写回系数：使用三参数形式 `cal coeff out <k> <b>`、`cal coeff meas-v <k> <b>`、
     `cal coeff meas-i <k> <b>`（保持 `exp` 不变），或四参数形式
     `cal coeff out <k> <b> <exp>` 一并更新指数；用 `cal coeff show` 确认。
   - `cal disable`（提交前必须执行——输出使能或 DAC 码非零时 `cal commit` 会被拒绝），
     然后执行 `cal commit`。
3. **退出**：`cal exit-cal` 恢复进入校准模式之前的工作模式。

### 固定基准仪表：汉泰 `HDM3065-2000V-50A` 参数与使用说明

实验室用于 `jw_hvb` 校准的固定基准表为 **Hantek `HDM3065-2000V-50A`**（六位半台式万用表，本机局域网 IP 记录于 git 忽略文件 `tests/bench.local.md`）：

- **高压直流电压（`2000 V` 专用端子）：** 实测输入阻抗 **`25.12 MΩ`**（在 `jw_hvb` 串联电阻 `R12–R15 = 400 kΩ` 上产生 `-1.57%` 压降，即 `1800 V` 时约 `-28.2 V`）。**必须使用 `2000 V` 耐压表笔**并接入 `2000 V` HI / `LO` 端子；`LO` 对大地浮地电压严禁超过 `500 Vpk`。低量程（`≤ 10 V`）支持 **`> 10 GΩ`** 自动高阻模式。
- **电阻与电流档限制：** 电阻最大量程 `100 MΩ`（无法直接测量 `1 GΩ`/`2 GΩ` RI80 电阻，但可用 `1 MΩ` 档约 `0.015%` 精度支撑低压注入备选方案）；该 `2000V-50A` 定制型号直流电流档固定锁定为 **`50 A`**（`SENS:CURR:DC:RANG? MIN/MAX = +50`），不可用于 `µA`/`nA` 电流校准，因此 `jw_hvb` 保留板载 `0.1%` `R26` 出厂 `i_cal_k = 14901 × 10⁻⁶`。
- **网口 SCPI 使用方式（TCP 端口 `5025`）：** 在 `jw_hvb_cal.py` 中指定 `--dmm scpi://<dmm-ip>:5025`。核心 SCPI 序列：`*CLS` → `CONF:VOLT:DC 2000` → `VOLT:DC:NPLC 10`（约 `425 ms`/次，抑制工频干扰）→ 通过 **`SENS:VOLT:DC:RANG?`** 校验返回 `+2.000000E+03` *（固件已知特性：`CONF?` 在 `2000 V` 档仍返回 `+1.000000E+03`，切勿用 `CONF?` 判档）* → `READ?` / `SYST:ERR?`。

### `jw_hvb` 高压万用表接线注意事项（`LO → GND1`，切勿接 `TP6`）

**推荐自动化工具：** `tools/factory/07_instrumental_cal/jw_hvb_cal.py` 自动完成下述两步电压校准（支持 `HDM3065-2000V-50A` SCPI 或手动输入）、空载 `i_cal_b` 零偏校准、可选的 Normal 模式电流线性度验证（`--verify-current` / `--verify-current-only`），并输出 JSON + Markdown + SVG 校准证书（详见 `tools/factory/07_instrumental_cal/README.md`）。

在 `jw_hvb`（`HV1_HV_MOD` / `HV2_HV_MOD`，见 `ref/jw_hvb/schematic_1v1_rev_b.pdf`）上，高压回流端 `TP6 (Vout-)` **并非**直接接 `GND1`，而是经 `200 kΩ` 电流采样电阻 `R26` 回到 `GND1`，并由 `3.3 V` TVS 二极管 `D1`（`UDD32C03L01`）钳位：

```text
  DW-P202 (M1)        R12–R15 (400 kΩ)         TP4 (Vout+)  ◄── DMM HI
  [ HV Out ] ─────────/\/\/\/\/\─────────┬───────●
                                         │
                                  R16+R17+R20
                                  (400 MΩ 高压分压 → 板载电压 ADC)
                                         │
  [ Pin 2: HGND ] ───────────────────────┴───────● GND1     ◄── DMM LO（正确）
                                         │
                                    ┌────┴────┐
                              R26 (200 kΩ)   D1 (3.3 V TVS)
                                    └────┬────┘
                                         ● TP6 (Vout-)      ◄── 禁止将 LO 接此处
```

- **正确接法：`DMM HI → TP4 (Vout+)`，`DMM LO → GND1`**（当前被校通道隔离侧的 `M1` Pin 2 `HGND`，或 `R23`/`R29` 的 `GND1` 焊盘）。
- **严禁将 `DMM LO` 接至 `TP6 (Vout-)`：** 高压万用表输入阻抗通常为 `10–25 MΩ`（实测 `HDM3065-2000V` 的 `2000 V` 端子为 **`25.12 MΩ`**），在 `200–1800 V` 下抽取 `8–180 µA` 电流，流经 `R26 (200 kΩ)` 会产生 `1.6–36 V` 压降并立即导通 `D1`，将 `TP6` 钳位在高于 `GND1` 约 **`3.3–5.5 V`**。由于板载 `400 MΩ` 分压器以 `GND1` 为参考，接 `TP6` 会导致万用表读数非线性偏低 `3.3–5.5 V` 并使电流 ADC 饱和。
- **电气隔离：** `CH0`（`HV1`）、`CH1`（`HV2`）与 MCU 数字地之间彼此隔离，校准哪一通道就必须将 `DMM LO` 接到**该通道自己的 `GND1`**，切勿接数字地或另一通道的 `GND1`。
- **必须采用两步电压校准（消除 `10–25 MΩ` 压降）：** 接入万用表时，`R12–R15 (400 kΩ)` 会造成 `-1.57%`（`25.12 MΩ` 下 `@2000 V` 约 `-31 V`）至 `-3.85%`（`10 MΩ` 下约 `-77 V`）的输出压降。
  1. **步骤 A（`meas-v`）：** 接上万用表（`HI → TP4, LO → GND1`），万用表与板载分压器同时测量 `TP4`（压降 100% 抵消）→ 拟合并提交 `v_cal_*`。
  2. **步骤 B（`out` + `i_cal_b`）：** **断开万用表**以及任何 `1 GΩ`/`2 GΩ` 测试负载，使 `TP4` 完全空载 → 扫描 DAC 码，以步骤 A 校准后的 `meas-v` 为真值拟合 `out_cal_*` 并求取空载 `i_cal_b`。

### `jw_hvb` 电流校准（`i_cal_k` 与 `i_cal_b` 方案对比）

`jw_hvb` 电流采样前端（`R26 = 200 kΩ 0.1%` → 单位增益 `AD8220` → `ADS1232` + `ADR4550BRZ 0.02%` 基准，`0.1 nA/LSB`）在出厂默认 `i_cal_k = 14901 × 10⁻⁶` 下硬件精度已达 **`~0.15–0.2%`**。

| 方案 | 精度 | 所需器材 | 说明 |
| --- | --- | --- | --- |
| **1. 保留出厂 `i_cal_k = 14901 × 10⁻⁶` + 空载校准 `i_cal_b` *(推荐默认)*** | 增益 `~0.15–0.2%`；零偏 `< 1 nA` | 空载通道 + RI80 `2 W` `1 GΩ`/`2 GΩ` `±5%`（`1GJ`/`2GJ`）仅作验证负载 | RI80 `2 W` 玻璃釉电阻耐压 `5–10 kV`（`@2000 V` 功耗 `2–4 mW`），非常适合 `0.1–1.8 µA` 线性度验证，但 **`±5%` 严禁用于覆盖 `i_cal_k`**；校准 `i_cal_b` 前须断开负载。 |
| **2. 低压 `1 MΩ` 注入 `TP6`–`GND1` *(备选 `< 0.1%` 方案)*** | `~0.02–0.05%` | 低温漂 `1 MΩ` 薄膜/金属箔电阻 + `0.5–3.6 V` 稳压电源 + 六位半万用表 | **高压关闭（`dac = 0`）**：`PSU(+) → 1 MΩ → TP6 → R26(200 kΩ) → GND1 ← PSU(-)`。用万用表 `1 MΩ` 档直测 `R_ref`（`~0.015%`），`> 10 GΩ` 高阻 `1 V` 档测 `V_TP6`（`< 0.6 V`），`I_true = (V_PSU − V_TP6) / R_ref`。 |
| **3. 高压精密 `1 GΩ` 电阻（高压开启）** | 标称 `0.1%–1%` | Caddock `MG`/`TG`、Ohmite `Super-MOX` 或 Vishay `HPS`/`FHV` | 无法被 `100 MΩ` 上限的万用表复测，且 `1 GΩ` 易受湿度/助焊剂漏电/VCR 影响。 |
| **4. 皮安表 / SMU** | `0.05%–0.2%` | Keithley `6485`/`6514`（低压侧串联于 `TP6`）或 `6220`/`2450` SMU | 实验室已有设备时的金标准，无需关心负载电阻精度。 |

---

## 6. 计算 k、exp 和 b 的示例

三条轴使用同一套两点线性拟合。给定两组 `(x, y)`，其中 `x` 是工具上报的原始码，`y`
是外部基准测量值（换算为寄存器的原始 LSB 单位），令 `D = 10^(-exp)`（通道当前的
`exp`——通常保持默认：输出轴 `-4`，`jw_hvb` 测量轴 `-6`）：

```
k = D × (y2 − y1) / (x2 − x1)
b = y1 − x1 × k / D
```

**若拟合出的 `k` 超出 `1..65535`（超出 `uint16_t` 范围）**，则需要调整 `exp`：选择
新的 `exp_new ≈ exp_old + floor(log10(k_old / 60000))` 使 `k` 落在约 `10000..65535`
区间内以保留足够有效数字，然后用 `D_new = 10^(-exp_new)` 重新计算 `k`，并通过四参
数命令 `cal coeff <type> <k> <b> <exp_new>` 写回。

写回前将 `k`、`exp`、`b` 四舍五入为整数（`k` 为 `uint16_t`，`exp` 为 `-9..4` 的
`int16_t`，`b` 为 `int16_t`）。

**输出轴示例**（`x` = 下发的 DAC 码，`y` = DMM 测得的输出电压，换算为 `0.1 V/LSB`
原始单位）：

| 点 | DAC 码 (x) | DMM 读数 | y（原始，×0.1 V） |
|---|---|---|---|
| 1 | 32768 | 995.0 V | 9950 |
| 2 | 49152 | 1490.0 V | 14900 |

```
k = 10000 × (49152 − 32768) / (14900 − 9950) = 10000 × 16384 / 4950 ≈ 33108
b = 32768 − 9950 × 33108 / 10000 ≈ −174
```

在默认 `exp = -4`（`D = 10000`）下 `k` 落在 `uint16_t` 范围内，使用三参数命令：

→ `cal coeff out 33108 -174`

**电压测量轴示例**（`x` = `cal sample` 打印的 `adc_v`，`y` 为上述 DMM 读数原始值）：

| 点 | adc_v (x) | y（原始，×0.1 V） |
|---|---|---|
| 1 | 4,140,000 | 9950 |
| 2 | 6,205,000 | 14900 |

```
k = 1000000 × (14900 − 9950) / (6205000 − 4140000) ≈ 2397
b = 9950 − 4140000 × 2397 / 1000000 ≈ 26
```

在默认 `exp = -6`（`D = 1000000`）下无需调整指数：

→ `cal coeff meas-v 2397 26`

**电流测量轴示例**（`x` = `cal sample` 打印的 `adc_i`，`y` = 基准电流源读数原始值。
本例针对 `jw_hvb` 的 `0.1 nA/LSB`；校准其他变体前请先检查该板的 `Current Unit Exp`
寄存器［[`modbus-reference.zh.md`](modbus-reference.zh.md) 第 6 节偏移 15］——例如
`jw_lvb` 为 `-3` 即 `1 mA/LSB`，此时 `y` 以毫安为单位）：

| 点 | adc_i (x) | 基准值 | y（原始，×0.1 nA） |
|---|---|---|---|
| 1 | 335,000 | 500.0 nA | 5000 |
| 2 | 1,342,000 | 2000.0 nA | 20000 |

```
k = 1000000 × (20000 − 5000) / (1342000 − 335000) ≈ 14896
b = 5000 − 335000 × 14896 / 1000000 ≈ 10
```

→ `cal coeff meas-i 14896 10`

**以上数字仅为示例**——请替换为夹具实际的 `cal sample` 输出和基准表读数。

---

## 7. `jw_lvb` 快速自校准（仅电流零点偏移，无需扫点）

`jw_lvb` 没有 DAC（不具备 `CH_CAP_RAW_OUTPUT_DRIVE`）——10 个通道均为固定电压输出，
仅支持开关控制。它没有输出轴需要校准，电压轴的固定分压电阻标称增益也足够准确；唯一
需要逐板校准的是**电流轴零点偏移**，因为 ACS712 霍尔电流传感器的静态零电流输出
（`Vout(Q)`）存在显著的芯片间离散性，而灵敏度（增益）一致性较好。因此 `jw_lvb` 的
官方出厂校准流程是**逐通道空载零点偏移测量**，无需外部标准电流表、精密负载或 DAC 扫点。

**自动化脚本（推荐）：** `tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py`
（详见 `tools/factory/06_self_cal/jw_lvb/README.md`）。建议先加 `--dry-run` 预览：

```bash
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyUSB0 --dry-run
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyUSB0
```

**为什么必须在通道真正开启（继电器闭合）且空载时测量：** 进入 Calibration 模式会强
制关闭所有通道输出（且 `jw_lvb` 无 `CH_CAP_RAW_OUTPUT_DRIVE`，无法在校准模式内重新
闭合继电器）。实测表明，ACS712 在继电器断开与闭合（12 V 母线带电及自热/EMI）状态下
的真实零偏存在差异。因此**必须在校准模式之外、通道实际开启且完全空载时**读取已换算
的 `Measured Current`（单位 `1 mA/LSB`）来计算新偏移：

1. 确认通道已开启（`ch <n>` → `measure` → 检查 `Status` 为 `[ON]`）且**输出端未接
   任何外部负载**。
2. 间隔约 1 秒连续读取多次 `measure` 并对 `Imeas`（原始 `mA` 值）求平均（自动化脚
   本默认取 12 次平均）。解锁后用 `cal coeff show` 查看当前 `b_old` 与 `k`。
3. 直接计算新的零点偏移：
   ```
   b_new = b_old − Imeas_avg
   ```
4. 进入校准模式写入并持久化：`cal unlock` → `cal ch <n>` →
   `cal coeff meas-i <k> <b_new>` → `cal commit`。所有通道完成后执行 `cal exit-cal`
   恢复原工作模式，并用 `sys status` 确认各通道恢复输出。

**带载误校准风险：** 若通道接有真实外部负载，`Imeas` 会呈现稳定、低噪声的非零值；若
据此计算 `b_new`，会把真实负载电流永久抵消进零偏中！自动化脚本会检测“均值大、相对噪
声小”的特征并拒绝校准该通道；手工操作时请务必确认所有通道处于空载状态。

---

## 8. 校准后验证

提交并退出校准模式后，可用根级命令（无需解锁）验证结果：

![校准后验证](../assets/calibration-verify-zh.png)

```
factory> ch 0
factory> target 500.0
factory> output on
factory> measure
CH0:
  Vmeas:  499.8 V  (raw=4998)
  Imeas:  12.0 nA  (raw=120)
  Target: 500.0 V
  Status: 0x0003 [ON]
factory> output off
```

建议在工作量程内选取多个测试点与外部基准表比对，而不仅限于拟合时使用的两个点。

---

## 9. 持久化与 NVS 规则

`psb_factory_tui` 提供 `cal commit` 与 `sys save|load|factory-reset`。注意：按通道
的 `CH_PARAM_ACTION`（通道保持寄存器偏移 2 的 `Save`/`Load`/`Factory Reset`）是协
议层及 `psb_demo_tui` / `psb_demo_cli` 暴露的操作，**`psb_factory_tui` 中没有
`ch save`、`ch load` 或 `ch factory-reset` 命令**（REPL 中的 `ch <n>` 仅用于切换当前
通道）：

| 命令 / 动作 | 暴露位置 | 作用范围 | 效果 |
|---|---|---|---|
| `cal commit` | `psb_factory_tui` | `vc/chN/cal`（当前通道） | **`vc/chN/cal` 的唯一 NVS 写入路径**——将该通道校准系数持久化到 NVS |
| `sys save`（`SYS_PARAM_ACTION = SAVE`） | `psb_factory_tui`、Modbus/TUI | 仅 `vc/sys` | 仅保存系统配置（`vc/sys`）——**绝不会**写入 `vc/chN/cfg` 或 `vc/chN/cal` |
| `sys load`（`SYS_PARAM_ACTION = LOAD`） | `psb_factory_tui`、Modbus/TUI | `vc/sys`（及 `mb/cfg`） | 从 NVS 重新加载已保存的系统配置 |
| 通道 `Save`（`CH_PARAM_ACTION = SAVE`） | Modbus / `psb_demo_tui` / `psb_demo_cli` | `vc/chN/cfg`（单通道） | 仅保存该通道的运行参数——**绝不会**写入 `vc/chN/cal` |
| 通道 `Load`（`CH_PARAM_ACTION = LOAD`） | Modbus / `psb_demo_tui` / `psb_demo_cli` | `vc/chN/cfg` + `vc/chN/cal` | 从 NVS 重新加载该通道的运行参数与已提交的校准系数 |
| 通道 `Factory Reset`（`CH_PARAM_ACTION = FACTORY_RESET`） | Modbus / `psb_demo_tui` / `psb_demo_cli` | 单通道 RAM 运行参数 | 将该通道 RAM 运行参数恢复默认并重新加载已保存的 `vc/chN/cal`；**保留 NVS 中的校准系数** |
| `sys factory-reset`（`SYS_PARAM_ACTION = FACTORY_RESET`） | `psb_factory_tui`、Modbus/TUI | **整块 NVS（`storage->erase_all()`）** | **严重警告：擦除全部 NVS 键——包括所有通道的 `vc/chN/cal` 校准系数——并将系统配置恢复默认！** |

- **`cal commit` 是将校准系数写入 NVS 的唯一途径。** 任何 `Param Action = Save` 都不会持久化 `vc/chN/cal`。
- **试算系数会话行为：** 如果在校准模式下修改了 `k`/`b`/`k_exp`，但**未执行
  `cal commit`** 就直接退出校准模式，修改后的系数在当前上电周期内仍保留在 RAM 中生
  效（便于在 Normal 模式下先实测验证再决定是否提交），但在执行通道 `Load` 或断电重
  启后会回退到上一次 `cal commit` 保存的 NVS 值。

---

## 10. 安全规则（由固件强制执行）

- 进入校准模式需要两步解锁（`cal unlock` 会自动完成这两步）。
- **进入校准模式时的故障门控与历史保留：** 若任意通道存在活跃的硬件故障或联锁故障
  （`VC_FAULT_HARDWARE` / `VC_FAULT_INTERLOCK`），进入校准模式会被**拒绝**；软过流锁
  存在进入校准模式并将各通道安全归零时会被清除，但故障历史 `fault_history_cause` 在进
  入与退出校准模式全过程中均予保留。
- 全板同一时刻只能有一个通道使能校准输出——另一通道仍处于使能或非零 DAC 状态时执行
  `cal enable` 会失败。
- 写入非零 DAC 码要求该通道校准输出已处于使能状态。
- 输出仍处于使能状态或 DAC 码非零时，`cal commit` 会被拒绝——请先执行 `cal disable`。
- 无论处于何种模式，硬件/联锁故障都会阻止任何非零校准输出。
- **空闲看门狗（默认 300 秒，`CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`）：** 只有**校准写操
  作**（`cal enable`/`cal disable`、`cal dac`、`cal sample`、`cal coeff <type> ...`、
  `cal commit`）会重置固件看门狗计时器！只读查看命令（`cal watch`、`cal read`、
  `cal status`、`cal coeff show`）仅发送 FC03/FC04 读请求，**不会**重置看门狗——因
  此挂着 `cal watch` 超过 300 秒而不下发任何校准写命令，固件仍会自动退出校准模式。
- 校准模式是易失的，重启后绝不会保留；上电后始终从 Normal 或 Automatic 模式启动。

---

## 11. 故障排查

| 现象 | 原因 / 处理方法 |
|---|---|
| `Error: not connected` | 工具启动时建连失败。检查 `-p`/`-b`/`-i` 参数后重新启动——会话内不支持重连。 |
| `Error: no active channel (use 'cal ch <n>')` | 执行任何按通道操作前，先运行 `ch <n>`（或 `cal ch <n>`）。 |
| `cal enable` 失败 | 另一通道的校准输出仍处于使能或非零状态——对其执行 `cal disable`，或运行 `cal safe` 清零所有通道。 |
| `cal commit` 失败 | 当前通道校准输出仍使能或 DAC 码非零——先执行 `cal disable`。 |
| 校准模式自动退出 | 空闲看门狗超时（默认 300 秒无校准写操作——注意 `cal watch`/`cal read`/`cal status` 为只读命令，不会重置计时器）——重新执行 `cal unlock`。 |
| `cal dac <code>` 在某个值以上被拒绝 | 触及固件编译期的 `CONFIG_VC_CAL_MAX_RAW_DAC` 上限（夹具安全限制）——由固件编译配置决定，运行时不可调。 |

---

## 速查表

```
host/bin/psb_factory_tui -p /dev/ttyUSB0

cal unlock
  cal ch <n>
  cal enable
    cal dac <code>
    cal sample                       # 重复采集 >= 2 个点
  cal coeff out     <k> <b> [<exp>]
  cal coeff meas-v  <k> <b> [<exp>]
  cal coeff meas-i  <k> <b> [<exp>]
  cal coeff show
  cal disable
  cal commit
cal exit-cal

ch <n>
target <V>
output on
measure
output off
```
