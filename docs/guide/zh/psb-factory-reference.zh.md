# 专家校准 CLI/REPL（`psb-factory`）与自动化脚本参考

*(English version: [../psb-factory-reference.md](../psb-factory-reference.md))*

本文档面向研发、上板 Bring-Up 与 CI/自动化测试工程师，提供 Tier 1 底层命令行/交互控制台 **`psb-factory`**（`repl` / `cli` 模式）以及 `tools/factory/` 下 Python 自动化校准脚本的完整参考。

> **三类校准工具定位对照：**
> | 工具 | 目标用户 | 用途定位 | 参考文档 |
> | --- | --- | --- | --- |
> | **`psb-calib`**（`psb-calib.exe`） | 产线校准员 / 质检 | 全屏向导式引导、专用工装提示、闭环自检与单页 A4 PDF 证书导出 | [`psb-calib-guide.zh.md`](psb-calib-guide.zh.md) |
> | **`psb-factory`**（`host/factory/`） | 研发与调测工程师 | Cisco 风格底层 `repl` 与可脚本化单次命令 `cli`（`Psb::Core` + `Psb::Calibration`） | **本文档** |
> | **`tools/factory/*.py`** | 自动化与 CI 工程师 | 批处理/流水线 Python 校准脚本（`jw_hvb_cal.py`、`jw_hvb_selfcal.py`、`jw_lvb_calibrate.py`） | **本文档第 5 节** |
>
> *三轴数学推导、`LO → GND1` 电路原理与 `HDM3065` 实测特性见 [`calibration-theory.zh.md`](calibration-theory.zh.md)。*

---

## 1. 编译与启动 `psb-factory`

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-factory -j

# 启动交互式校准 REPL：
host/bin/psb-factory -p /dev/ttyACM2 -b 115200 -i 1
# 或显式指定：
host/bin/psb-factory repl -p /dev/ttyACM2

# 单次 CLI 命令模式（供 board_test.sh / dac_sweep_test.sh 调用）：
host/bin/psb-factory ports
host/bin/psb-factory -p /dev/ttyACM2 info
host/bin/psb-factory -p /dev/ttyACM2 status
host/bin/psb-factory cli -p /dev/ttyACM2 measure 0
```

> **说明：** 旧版下划线兼容别名（`psb_factory_tui`、`psb_demo_cli`、`psb_demo_tui`）已全面下线，请统一使用 `psb-factory` 与 `psb-tui`。

REPL 会话仅在启动时连接一次串口，会话内无重连命令；输入 `exit` 或 `quit` 退出。

---

## 2. `psb-factory repl` 命令全集

### 根级命令（任意工作模式可用）

| 命令 | 作用 |
| --- | --- |
| `info` | 协议 / 固件 / 型号 / 硬件修订版 / 模式 / 运行时间概览 |
| `ch <n>` | 选择当前活跃通道（与 `cal ch` 共用） |
| `target <V>` | 设置目标电压（仅限具备 `CH_CAP_RAW_OUTPUT_DRIVE` 的 DAC 通道） |
| `enable-cfg <0\|1>` | 设置上电 / Automatic 模式期望开关状态（如 `jw_lvb` CH1–CH9） |
| `output on\|off\|immed\|zero` | 使能 / 平滑关断 / 立即关断（主机侧拒绝 `zero` 强制保护指令） |
| `fault clear\|clear-history` | 清除当前故障阻断 / 清除故障历史 |
| `measure` | 读取当前通道 `Vmeas`、`Imeas`、目标电压与状态位 |
| `sys status` | 系统工作模式 + 各通道单行概览 |
| `sys mode normal\|auto` | 切换运行模式 |
| `sys save` / `sys load` | 仅保存/加载 `vc/sys`（绝不写入 `vc/chN/cal`） |
| `sys factory-reset` | **危险：** 调用 `erase_all()` 擦除全部 NVS，**清空所有通道校准系数** |
| `sys reset` | 软件复位板卡（`SoftwareReset`）并断开串口 |

### 校准子菜单（`cal ...`，需先执行 `cal unlock`）

| 命令 | 作用 |
| --- | --- |
| `cal unlock` | 原子化执行两步解锁（`0xCA1B` → `0x5AFE`）并进入校准模式 |
| `cal ch <n>` | 选择当前校准通道 |
| `cal enable` / `cal disable` | 使能校准输出 / 阶梯降压至 0 并关断输出 |
| `cal dac <code>` | 写入原始 DAC 码（`0–65535`，受固件 `CONFIG_VC_CAL_MAX_RAW_DAC` 限制） |
| `cal sample` | 触发同步采样（`CH_CAL_SAMPLE_CMD`），打印 `dac` / `adc_v` / `adc_i` |
| `cal read` | 只读打印上一次采样快照 |
| `cal sweep <min> <max> <step> [settle_ms]` | 批量扫描 DAC 码区间（供 `dac_sweep_test.sh` 调用） |
| `cal coeff out\|meas-v\|meas-i <k> <b> [<exp>]` | 写入 `k`、`b` 与可选指数 `exp`（`-9..4`）至 RAM |
| `cal coeff show` | 打印当前通道三轴系数 |
| `cal commit` | 持久化当前通道 `vc/chN/cal` 至 NVS（要求输出已关且 `dac = 0`） |
| `cal status` | 全板校准模式状态概览（只读） |
| `cal safe` | 对全板所有通道安全降压清零并关断校准输出 |
| `cal watch adc\|measure\|status\|all [interval]` | 只读实时监控（不重置 300 s 看门狗） |
| `cal exit-cal` | 安全归零、退出校准模式并恢复进入前的工作模式 |

---

## 3. 手动校准与验证示例

![校准会话](../assets/calibration-session-zh.png)

```text
host/bin/psb-factory -p /dev/ttyACM2
factory> cal unlock
factory> cal ch 0
factory> cal enable
factory> cal dac 616
factory> cal sample        # 配对记录 adc_v 与外接 HDM3065 读数 (HI->TP4, LO->GND1!)
... 重复采集 30/50/70/90% 点位 ...
factory> cal disable
factory> cal coeff meas-v 2399 -2
# 彻底拔除 DMM 与负载后空载扫点，以校准后的 meas-v 拟合 out 与 i_cal_b：
factory> cal coeff out 32437 -4
factory> cal coeff meas-i 14901 -23
factory> cal coeff show
factory> cal commit
factory> cal exit-cal
```

退出校准后在 Normal 模式验证（流程图见 [`calibration-verify-zh.mmd`](../assets/calibration-verify-zh.mmd)）：

![校准后验证](../assets/calibration-verify-zh.png)

```text
factory> ch 0
factory> target 500.0
factory> output on
factory> measure
factory> output off
```

---

## 4. NVS 持久化规则速查矩阵

| 操作 / 命令 | 暴露入口 | 作用范围 | 对 `vc/chN/cal` 的影响 |
| --- | --- | --- | --- |
| **`cal commit`** | `psb-factory`、`psb-calib` | `vc/chN/cal` | **`vc/chN/cal` 的唯一 NVS 写入路径** |
| `sys save` | `psb-factory`、Modbus/TUI | 仅 `vc/sys` | 绝不写入校准系数 |
| `sys load` | `psb-factory`、Modbus/TUI | `vc/sys` + `mb/cfg` | 绝不影响校准系数 |
| 通道 `Save` | Modbus / `psb-tui` / `psb-factory cli` | `vc/chN/cfg` | 绝不写入校准系数 |
| 通道 `Load` | Modbus / `psb-tui` / `psb-factory cli` | `vc/chN/cfg` + `vc/chN/cal` | 从 NVS 重新加载上次 `cal commit` 的系数 |
| 通道 `Factory Reset` | Modbus / `psb-tui` / `psb-factory cli` | 单通道 RAM 运行参数 | **保留 NVS 中已提交的 `vc/chN/cal`** |
| **`sys factory-reset`** | `psb-factory`、Modbus/TUI | 整块 NVS | **警告：清空全板所有校准系数！** |

---

## 5. Python 自动化校准脚本（`tools/factory/`）

### 5.1 `jw_hvb` 官方两步仪器校准脚本（`tools/factory/07_instrumental_cal/jw_hvb_cal.py`）

```bash
# 1. 预检连通性与 2000 V 档位（支持 LAN TCP 或 USBTMC，不上高压）：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --dmm scpi://192.168.101.9:5025 --dry-run

tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --dmm usb --dry-run

# 2. 执行两步自动校准（手动持表笔时可加 --step1-countdown-s 8 蜂鸣倒计时）：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --slave 1 --dmm usbtmc://auto \
  --step1-countdown-s 8 --operator yong --serial jw_hvb_revB_01

# 3. 单独执行 Normal 模式 1GΩ / 2GΩ 电流线性度复检：
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --verify-current-only --verify-current 0:1e9,1:2e9
```

`--dmm` 支持：`scpi://<ip>[:5025]`、`usb`、`usbtmc://auto`（Linux `/dev/usbtmc*`，Windows 运行时动态加载 `visa64.dll`）、`usbtmc:///dev/usbtmc0`、`serial://<port>?baud=115200` 与 `manual`。

### 5.2 `jw_lvb` 10 通道官方零偏脚本（`tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py`）

```bash
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyACM0 --dry-run
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyACM0
```

### 5.3 `jw_hvb` 无仪表应急自校准脚本（`tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py`）

> **注意：** 仅在现场确实无 `2000 V` 万用表时使用；严禁在 `jw_hvb_cal.py` 或 `psb-calib` 仪器校准后运行。

```bash
python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port /dev/ttyACM2 --dry-run
```

---

## 6. 故障排查速查

| 现象 | 原因与处理 |
| --- | --- |
| `Error: not connected` | 检查 `-p`/`-b`/`-i` 并确认串口未被 `psb-svc` / `psb-calib` 占用，然后重连。 |
| `Error: no active channel` | 先执行 `ch <n>` 或 `cal ch <n>`。 |
| `cal enable` 失败 | 其他通道仍使能或 DAC 非零——先 `cal disable` 或执行 `cal safe`。 |
| `cal commit` 被拒 | 输出仍开启或 DAC 未清零——务必先 `cal disable`。 |
| 校准模式自动退出 | 300 s 写操作看门狗超时（`cal watch` 等只读命令不续期），重新 `cal unlock` 即可。 |
| `cal dac <code>` 被截断或拒绝 | 超出固件编译上限 `CONFIG_VC_CAL_MAX_RAW_DAC`。 |
