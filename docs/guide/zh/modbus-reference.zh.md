# Modbus 寄存器参考 — Jianwei 电压控制板

本文档是 Jianwei 电压控制板家族（`jw_hvb`、`jw_lvb`）的权威线协议参考：传输层、
寄存器地图、编码方式与枚举定义。面向**自行实现主机端工具的第三方开发者**（不复用
`host/libs/psb_core` / `Psb::Core`）——不假设读者熟悉本仓库的 C++ 代码。如果你正在本仓库内开
发，下面的寄存器偏移量均直接由 `include/reg_store/reg_map.h` 与
`include/reg_store/modbus_view.def` 生成，它们是唯一的真实来源；本文档与固件实现
严格保持一致。

*(English version: [../modbus-reference.md](../modbus-reference.md))*

建立连接后可进一步参考：[`psb-cal-guide.zh.md`](psb-cal-guide.zh.md) /
[`calibration-theory.zh.md`](calibration-theory.zh.md) /
[`psb-factory-reference.zh.md`](psb-factory-reference.zh.md)
（出厂校准流程与原理）、[`../operating-mode-guide.md`](../operating-mode-guide.md)
（Normal 与 Automatic 模式、保护/恢复语义）、
[`../parameter-reference.md`](../parameter-reference.md)（逐字段默认值与推导）、
[`../version-management-guide.md`](../version-management-guide.md)
（`Protocol`/`FW Version`/`Variant ID`/`Board HW Revision` 含义、兼容性校验与版本标签）。
本文档只定义通信所需的线协议格式，不重复展开产品策略细节。

---

## 1. 协议概览

| 项目 | 规范 |
|---|---|
| 协议版本 | **3.4**（`Protocol Major`=3，`Protocol Minor`=4——在解读任何其他寄存器前务必先读取并校验） |
| 传输方式 | Modbus RTU |
| 物理层 | RS-485 半双工（当前全部板卡变体） |
| 串口格式 | 8N1 |
| 波特率 | 默认 115200，备选 9600/19200/38400（运行时可切换，复位生效，见第 7 节） |
| 从站地址 | 默认 1，运行时可设为 1–247；0 为广播地址 |
| 功能码 | `0x03`（读保持寄存器）、`0x04`（读输入寄存器）、`0x06`（写单个保持寄存器）——仅此三种；不支持 FC10，无线圈/离散输入 |

**主版本号不匹配意味着寄存器不兼容——此时严禁继续通信。** 协议 3 相对协议 2 为破坏
性变更；按本文档实现的客户端遇到板卡上报 `Protocol Major` ≠ 3 时必须拒绝通信。同一
主版本号内的次版本号递增均为**纯增量扩展**（在此前的保留槽位新增寄存器），客户端可
安全忽略不认识的高次版本新增字段：

- **v3.1（增量）**：在通道保持寄存器偏移 `26–28` 新增三个校准十进制指数寄存器
  （`*_CAL_K_EXP`，第 10 节），将固定除数推广为 `raw × K × 10^K_EXP + B`；默认指
  数完全复现旧版固定除数公式。
- **v3.2（增量）**：在系统输入寄存器偏移 `15` 新增 `Current Unit Exp`（第 6 节），
  声明测量电流与过流阈值的十进制单位指数 `10^exp A/LSB`（如 `jw_hvb` 为 `-10` 即
  `0.1 nA/LSB`，`jw_lvb` 为 `-3` 即 `1 mA/LSB`）。仅识别 ≤v3.1 的旧客户端无法读
  取该寄存器，会假定通用 `-10`（对 v3.2 之前的板卡恒成立，但不能用于 `jw_lvb`）。
- **v3.3（增量）**：在系统输入寄存器偏移 `16` 新增 `Board HW Revision`（第 6 节），
  上报 Zephyr `board.yml` 硬件修订号索引（`0` = `rev A`，`1` = `rev B`）；同时将 `FW Version`
  （偏移 `10–11`）规范为打包的 3 段式 SemVer 编码。
- **v3.4（增量）**：在 System Capability Flags 新增 `SYS_CAP_EXT_ENV_SENSOR`（`0x0008`，
  第 12.1 节）；在系统输入寄存器偏移 `17–20` 新增外部环境传感器遥测（`EXT_ENV_TEMPERATURE`、
  `EXT_ENV_HUMIDITY`、`EXT_ENV_PRESSURE`、`EXT_ENV_STATUS`，第 6 节与第 13.3 节）；
  在系统保持寄存器偏移 `4` 新增 `EXT_ENV_POLL_INTERVAL`（`0`=暂停，`1..3600 s`，第 7 节）。
  未启用 `CONFIG_ENV_MONITOR` 的板卡（如 `jw_hvb@A`、`jw_lvb`）该能力位为 `0`，输入偏移
  `17–20` 与保持偏移 `4` 读回 `0`，写保持偏移 `4` 返回异常 `0x02`。

---

## 2. 传输层帧格式

采用标准 Modbus RTU 帧格式，无板卡私有变种：

- 帧结构：`[从站地址: 1字节] [功能码: 1字节] [数据: N字节] [CRC16: 2字节]`
- CRC16 使用标准 Modbus CRC（多项式 `0xA001`，初始值 `0xFFFF`，帧中低字节在前发送）。
- 寄存器 16 位字在线上采用大端序（高字节在前）。
- 帧边界由线路上 `≥3.5` 个字符时间的静默间隔判定。使用标准 RTU 主站库（如
  `ModbusLib`、`minimalmodbus`、`pymodbus`、`libmodbus`）时由库自动处理。
- **RS-485 半双工**：板卡端收发器方向切换（DE）由固件驱动自动控制；除特殊 USB-RS485
  转换器自身需求外，主机无需额外插入非标帧间延时。
- **广播**（从站地址 `0`）：仅写不回包；禁止向地址 `0` 发送读请求。

---

## 3. 数据约定

- **所有寄存器均为单个 16 位字**（`UINT16` 或补码 `INT16`）。
- **32 位数值**（运行时间、固件版本、故障时间戳、原始 ADC 码）拆分为相邻两个寄存器，
  先 `_HI`（地址 `N`）后 `_LO`（地址 `N+1`）：`value = (HI << 16) | LO`。原始 ADC
  码合并后按有符号 `int32_t` 解释。
- **电压**：原始值 × **0.1 V/LSB**（即 `100 mV/LSB`）。原始值 `5000` = `500.0 V`。
  统一适用于所有变体的全部电压寄存器（设定目标电压、运行目标电压、测量电压、斜坡步
  进、自动降额步进）。
- **电流**：原始值 × **`10^Current Unit Exp` A/LSB**（见第 6 节偏移 15，v3.2+）——
  **因板卡变体而异，严禁写死单一比例**。`jw_hvb` 上报 `-10`（`0.1 nA/LSB`，原始值
  `10000` = `1000.0 nA`）；`jw_lvb` 上报 `-3`（`1 mA/LSB`，原始值 `6000` = `6.0 A`）。
  同时适用于测量电流、过流保护阈值和电流校准偏移 `B`。
- **时间间隔与延时/窗口**：**整数秒（`1 s/LSB`）**。斜坡间隔（`Ramp Up/Down Interval`，
  偏移 5、7，固件按 `interval_ms = interval * 1000` 计时）以及自动重试延时与时间窗
  口（`Auto Retry Delay` / `Auto Retry Window`，偏移 9、11）均为整秒单位，无 `×0.1`
  缩放。
- **百分比**：普通 `UINT16` 整数百分比（如 `10` = `10%`）。
- **校准系数**：采用十进制尾数与指数公式 `raw × K × 10^K_EXP + B`（见第 10 节）。
- **保留寄存器**：始终读回 `0`，写入始终拒绝并返回异常 `0x02`。切勿依赖保留偏移量。

---

## 4. 地址空间

```
0      系统块（System）        输入 + 保持，40 个寄存器
40     通道 0 块               输入 + 保持，40 个寄存器
80     通道 1 块               输入 + 保持，40 个寄存器
120    通道 2 块               输入 + 保持，40 个寄存器  （2 通道变体上未实现）
...
640    通道 15 块              输入 + 保持，40 个寄存器  （协议上限；未实现通道不可访问）
680    扩展块（Extension）     仅保持寄存器，80 个寄存器
```

```
CH_BASE(ch) = 40 + ch × 40
EXT_BASE    = 40 + 16 × 40 = 680
```

协议固定预留 16 个通道槽位。**访问 0 号以外的通道前，必须先读取 `Supported Channels`
与 `Active Channel Mask`（第 6 节）**——访问不存在通道块中的任意寄存器都会直接返回
异常 `0x02`。

**块布局不变量（连续前段发现前缀）：** 在系统块及每个活跃通道块内部，无条件可读的
发现字段与核心状态字段均集中排布在起始连续前段（front slice），受能力位门控的可选
字段排布在后段。因此客户端可以用单笔多寄存器 FC04 批量读取发现前缀，而不会因某项可
选能力缺失导致整批读取触发 `0x02`。

---

## 5. 快速上手——推荐建连流程

1. 以 `115200 8N1`、从站地址 `1` 打开串口（通用出厂默认值）。
2. **FC04 读取 System Input 偏移 `0–1`**（`Protocol Major`/`Minor`）。若 `Major` ≠ 3
   立即中止；若客户端依赖 v3.4 特性则同时检查 `Minor >= 4`。
3. **FC04 读取 System Input 偏移 `0–20`**（共 21 个寄存器），获取 `Variant ID`、
   `Capability Flags`、`Supported Channels`、`Active Channel Mask`、
   `Current Unit Exp`（偏移 15）、`Board HW Revision`（偏移 16）以及（当 `0x0008`
   置位时）外部环境传感器遥测（偏移 17–20）。切勿写死通道数
   或电流单位（例如 `jw_hvb` 为 2 通道、`0.1 nA/LSB`，而 `jw_lvb` 为 10 通道、
   `1 mA/LSB`）。
4. **对每个活跃通道，先通过 FC04 读取 Channel Input 偏移 `9`（`Capability Flags`）**
   并缓存结果，随后仅批量访问该通道能力位允许的寄存器区间（第 9–10 节）。只要单笔多
   寄存器读请求中包含任意一个不支持的受保护寄存器，整笔事务都会返回异常 `0x02`。
5. 按**轮询类别**规划读写节奏：`REALTIME` 可高频轮询（`~100 ms+`）；`CONFIG` 低频或
   按需读取；`FIXED` 连接时读取一次即可；`COMMAND` 为只写触发器，严禁轮询。

### 自清零命令是同步执行的

所有 `COMMAND` 寄存器（`Output Action`、`Fault Command`、`Param Action`、校准会话命
令）均在 **FC06 响应帧发出之前**同步执行完毕，成功写入后立即读回 `0`；若返回 Modbus
异常则表示命令被拒绝且未产生副作用。

---

## 6. System Input 块（FC04，偏移 0–39）

| 偏移 | 寄存器 | 类型 | 轮询类别 | 说明 |
|---:|---|---|---|---|
| 0 | Protocol Major | UINT16 | FIXED | 务必最先校验（当前为 `3`）——见第 1 节 |
| 1 | Protocol Minor | UINT16 | FIXED | 当前为 `4`；同一主版本内仅做增量扩展 |
| 2 | Variant ID | UINT16 | FIXED | 板卡变体标识：`1`=`jw_hvb`，`2`=`jw_lvb`（第 14 节） |
| 3 | Capability Flags | UINT16 | FIXED | `0x0001`=Automatic 模式，`0x0002`=板载环境传感器，`0x0004`=Calibration 模式，`0x0008`=外部环境传感器——见第 12.1 节 |
| 4 | Supported Channels | UINT16 | FIXED | 该板卡固件编址的通道总数 |
| 5 | Active Channel Mask | UINT16 | REALTIME | 第 `N` 位置位表示通道 `N` 当前可寻址 |
| 6 | Board Temperature | INT16 | REALTIME | `×0.1 °C`。未编译板载环境传感器（如 `jw_lvb`，`CONFIG_SYS_STATUS_BOARD_ENV=n`）时读回 `0`；启用 `CONFIG_SYS_STATUS_BOARD_ENV=y`（`board-env-sensor` DT 别名，如 `jw_hvb`）但传感器未插或读取故障时返回哨兵值 **`0x8000`（`INT16_MIN`）** |
| 7 | Board Humidity | UINT16 | REALTIME | `×0.1 %RH`。`CONFIG_SYS_STATUS_BOARD_ENV=n` 时读回 `0`；传感器未插或读取故障时返回哨兵值 **`0xFFFF`** |
| 8–9 | Uptime HI/LO | UINT32 | REALTIME | 开机运行秒数 |
| 10–11 | FW Version HI/LO | UINT32 | FIXED | 打包的 SemVer（v3.3）：`bits 31..24 = major`，`bits 23..16 = minor`，`bits 15..0 = patch`（编译时由 `firmware-vX.Y.Z` Git 标签生成；无标签构建读回 `0.0.0`） |
| 12 | Active Operating Mode | UINT16 | REALTIME | 当前实际生效的工作模式——见第 11.1 节 |
| 13 | System Status | UINT16 | REALTIME | 全局状态位掩码（预留，当前恒为 `0`） |
| 14 | Fault Cause | UINT16 | REALTIME | 所有通道活跃故障的按位或汇总（位定义见第 13.2 节） |
| 15 | Current Unit Exp | INT16 | FIXED | 电流单位十进制指数（v3.2 新增）：`MEASURED_CURRENT` 与 `CURRENT_LIMIT_THRESHOLD` 的 LSB 单位为 `10^exp A`。`jw_hvb` 为 `-10`（`0.1 nA/LSB`），`jw_lvb` 为 `-3`（`1 mA/LSB`）。电压无类似指数，所有变体固定为 `0.1 V/LSB`。 |
| 16 | Board HW Revision | UINT16 | FIXED | 板卡变体内部的 Zephyr `board.yml` 硬件修订索引（v3.3 新增，`0` = `rev A`，`1` = `rev B`） |
| 17 | Ext Env Temperature | INT16 | REALTIME | 外部环境温度，`×0.1 °C`（v3.4 新增）。仅在 `SYS_CAP_EXT_ENV_SENSOR`（`0x0008`）置位（`CONFIG_ENV_MONITOR=y`）时有效；未插或故障时返回 **`0x8000`（`INT16_MIN`）**，未编译时读回 `0` |
| 18 | Ext Env Humidity | UINT16 | REALTIME | 外部环境相对湿度，`×0.1 %RH`（v3.4 新增）。未插或故障时返回 **`0xFFFF`**，未编译时读回 `0` |
| 19 | Ext Env Pressure | UINT16 | REALTIME | 外部环境气压，`×0.1 hPa`（`10 Pa/LSB`，v3.4 新增，如 `10132` = `1013.2 hPa`）。未插或故障时返回 **`0xFFFF`**，未编译时读回 `0` |
| 20 | Ext Env Status | UINT16 | REALTIME | 外部环境传感器状态位掩码（v3.4 新增，见第 13.3 节：`PRESENT`/`VALID`/`STALE`/`FAULT`/`PAUSED`）；未编译时读回 `0` |
| 21–39 | Reserved | — | — | 读回 `0`，拒绝写入（`0x02`） |

---

## 7. System Holding 块（FC03/FC06，偏移 0–39）

| 偏移 | 寄存器 | 访问 | 轮询类别 | 说明 |
|---:|---|---|---|---|
| 0 | Operating Mode | RW | CONFIG | `0`=Normal，`1`=Automatic，`2`=Calibration——见第 11.1 节。写入 `2` 前必须先完成第 8 节的两步解锁序列；若任意通道存在活跃故障，从 Normal 切入 Automatic 会被拒绝（`0x03`） |
| 1 | Startup Channel Policy | RW | CONFIG | `0`=上电时从 NVS 加载通道运行参数，`1`=上电时加载编译期默认运行参数 |
| 2 | Slave Address | RW | CONFIG | `1–247`。FC06 写入后**立即持久化至 NVS `"mb/cfg"`**，但须复位后才在总线上生效——见下方说明 |
| 3 | Baud Rate Code | RW | CONFIG | `0`=115200，`1`=9600，`2`=19200，`3`=38400。持久化与复位生效规则同偏移 2 |
| 4 | Ext Env Poll Interval | RW | CONFIG | 外部环境传感器轮询周期（v3.4 新增，`CONFIG_ENV_MONITOR=y`）：整数秒 `1 s/LSB`，`0`=暂停轮询，`1..3600 s`=生效周期（默认 `5 s`）。写入立即在 RAM 生效；执行系统级 `Param Action = Save (1)` 时通过 `VC_SYS_PARAM_HOOK_DEFINE` 持久化到 NVS（`env/poll_s`）。未启用模块时写返回 `0x02`，超出 `3600` 返回 `0x03` |
| 5–38 | Reserved | — | — | 读回 `0`，拒绝写入（`0x02`） |
| 39 | Param Action | RW | COMMAND | `1`=Save，`2`=Load，`3`=Factory Reset，`255`=Software Reset——见第 11.4 节 |

### 修改从站地址或波特率（ADR 002）

```
1. 通过 FC06 将新值写入偏移 2（Slave Address）和/或偏移 3（Baud Rate Code）。
2. 每笔合法的 FC06 写入都会**立即持久化**到 NVS 的 `"mb/cfg"`（更新下次启动配置
   `boot_cfg`），且随后 FC03 读回偏移 2/3 会立即返回 `boot_cfg` 供客户端核对；
   当前正在运行的 Modbus 服务（`active_cfg`）继续保持旧地址与旧波特率不变。
3. 发送复位命令（向偏移 39 写入 `Param Action = 255`，或断电重启），待板卡重启后使
   用**新**从站地址/波特率重新连接。
```

> **关于 `Param Action` 的交互说明：** 系统级 `Param Action = Save (1)` 仅保存
> `vc/sys`，对 `"mb/cfg"` 是**空操作**（因为偏移 2/3 的 FC06 写入本身已经立即写
> 入 NVS，无需再额外执行 `Save`）。`Param Action = Load (2)` 会从 NVS 重读 `"mb/cfg"`
> 到 `boot_cfg`；系统级 `Param Action = Factory Reset (3)` 会把 `"mb/cfg"` 重置为编
> 译期默认通信参数（同样在下次重启后生效），**但同时会擦除全板 NVS 校准数据**（见第
> 11.4 节警告）！

---

## 8. Extension Holding 块（FC03/FC06，绝对地址 680–759）

| 偏移 | 绝对地址 | 寄存器 | 访问 | 说明 |
|---:|---:|---|---|---|
| 0 | 680 | Calibration Unlock | RW | 两步防误触解锁寄存器，始终读回 `0` |
| 1 | 681 | Calibration Exit | RW | 写入 `1` 退出 Calibration 模式，恢复进入前的工作模式 |
| 2–79 | 682–759 | Reserved | R | 读回 `0`，拒绝写入（`0x02`） |

**Calibration Unlock 解锁序列**（易失性防误触锁，非加密认证）：

```
1. FC06 向绝对地址 680 写入 0xCA1B
2. FC06 向绝对地址 680 写入 0xA11B
3. FC06 向 System Holding 偏移 0（Operating Mode）写入 2（Calibration）
```

第 1 步或第 2 步写入任何其他数值都会立即清零解锁状态，必须从第 1 步重来；成功进入
Calibration 模式后解锁状态同样清零。Calibration 模式本身不落盘，断电重启绝不会恢复
到 Calibration 模式。

---

## 9. Channel Input 块（FC04，基址 `CH_BASE(ch)`，偏移 0–39）

| 偏移 | 寄存器 | 类型 | 轮询类别 | 能力位保护 | 说明 |
|---:|---|---|---|---|---|
| 0 | Status Bits | UINT16 | REALTIME | — | 见第 13.1 节 |
| 1 | Active Fault Cause | UINT16 | REALTIME | — | 当前正在阻断运行的故障位；见第 13.2 节 |
| 2 | Fault History Cause | UINT16 | REALTIME | — | 自上次清除故障历史以来记录到的故障位 |
| 3 | Last Protection Output Action | UINT16 | REALTIME | — | 最近一次保护触发执行的动作枚举（第 11.2 节） |
| 4 | Auto Retry Count | UINT16 | REALTIME | — | 当前滑动重试窗口内累计的重试次数 |
| 5 | Auto Cooldown Remaining | UINT16 | REALTIME | — | 距下次允许自动重试的剩余冷却秒数（非冷却期为 `0`） |
| 6–7 | Last Fault Timestamp HI/LO | INT32 | REALTIME | — | 最近一次故障发生时的板卡开机秒数 |
| 8 | Operational Target Voltage | INT16 | REALTIME | — | 实时运行目标电压（向设定目标斜坡逼近），`×0.1 V` |
| 9 | Capability Flags | UINT16 | FIXED | — | 访问该通道任何受保护寄存器前务必先读取缓存——见第 12.2 节 |
| 10 | Measured Voltage | INT16 | REALTIME | `VOLTAGE_MEASUREMENT` | 已校准电压，`×0.1 V` |
| 11 | Measured Current | INT16 | REALTIME | `CURRENT_MEASUREMENT` | 已校准电流，单位由第 6 节偏移 15 `Current Unit Exp` 决定（`10^exp A/LSB`） |
| 12–13 | Raw ADC Voltage HI/LO | INT32 | REALTIME | `VOLTAGE_MEASUREMENT`（**且仅限 Calibration 模式**） | 未校准的原始电压 ADC 码。**在非 Calibration 模式下读取偏移 12–15 会直接返回异常 `0x02`**——常规模式批量 FC04 读取必须在偏移 `11`（数量 `12`）截止！ |
| 14–15 | Raw ADC Current HI/LO | INT32 | REALTIME | `CURRENT_MEASUREMENT`（**且仅限 Calibration 模式**） | 未校准的原始电流 ADC 码。非 Calibration 模式下读取返回异常 `0x02` |
| 16–39 | Reserved | — | — | — | 读回 `0`，拒绝写入（`0x02`） |

---

## 10. Channel Holding 块（FC03/FC06，基址 `CH_BASE(ch)`，偏移 0–39）

### 命令（偏移 0–2）

| 偏移 | 寄存器 | 轮询类别 | 说明 |
|---:|---|---|---|
| 0 | Output Action | COMMAND | 输出控制命令——见第 11.2 节 |
| 1 | Fault Command | COMMAND | `1`=清除当前故障阻断（Clear Active Fault Block），`2`=清除故障历史（Clear Fault History）——见第 11.3 节 |
| 2 | Param Action | COMMAND | 单通道参数持久化：`1`=Save，`2`=Load，`3`=Factory Reset（仅作用于当前通道）。**`255`（Software Reset）在通道级非法**，写入返回异常 `0x03`——见第 11.4 节 |

### 运行配置（偏移 3–17）

| 偏移 | 寄存器 | 能力位保护 | 说明 |
|---:|---|---|---|
| 3 | Configured Target Voltage | `RAW_OUTPUT_DRIVE` | 设定目标电压，`×0.1 V`（使能后通道向该值斜坡逼近；Automatic 模式下非零值表示期望开启） |
| 4 | Ramp Up Step | `RAW_OUTPUT_DRIVE` | 升压斜坡每步电压变化量，`×0.1 V`（默认 `150` = `15.0 V`） |
| 5 | Ramp Up Interval | `RAW_OUTPUT_DRIVE` | 升压斜坡每步间隔时间，**整数秒 `1 s/LSB`**（默认 `1` 秒） |
| 6 | Ramp Down Step | `RAW_OUTPUT_DRIVE` | 降压斜坡每步电压变化量，`×0.1 V`（默认 `150` = `15.0 V`） |
| 7 | Ramp Down Interval | `RAW_OUTPUT_DRIVE` | 降压斜坡每步间隔时间，**整数秒 `1 s/LSB`**（默认 `1` 秒） |
| 8 | Recovery Policy Mode | — | `0`=ManualLatch，`1`=AutoRetry，`2`=AutoDerateRetry，`3`=NeverRetry——见第 11.5 节 |
| 9 | Auto Retry Delay | — | 自动重试冷却延时，整数秒 `1 s/LSB` |
| 10 | Auto Retry Max Count | — | 滑动窗口内最大允许重试次数（上限受编译期 `CONFIG_VC_MAX_RETRY_HISTORY` 约束，默认 `8`），耗尽后锁存 `RETRY_EXHAUST` |
| 11 | Auto Retry Window | — | 统计重试次数的滑动时间窗口宽度，整数秒 `1 s/LSB` |
| 12 | Current Safe Band % | — | `UINT16` 整数百分比（常规范围 `0–50`；安全清除门限为 `threshold × (100 − pct) / 100`） |
| 13 | Current Protection Mode | `CURRENT_MEASUREMENT` | `0`=Disabled，`1`=FlagOnly，`2`=ApplyOutputAction——见第 11.6 节 |
| 14 | Current Protection Output Action | `CURRENT_MEASUREMENT` | 保护触发动作枚举（按 **Protection** 上下文校验——见第 11.2 节） |
| 15 | Current Limit Threshold | `CURRENT_MEASUREMENT` | 过流保护阈值，单位与 `Measured Current` 相同（`10^Current Unit Exp A/LSB`） |
| 16 | Auto Derate Step | `RAW_OUTPUT_DRIVE` **且** `VOLTAGE_MEASUREMENT` | `AutoDerateRetry` 策略下每次重试从目标电压扣减的步进，`×0.1 V` |
| 17 | Configured Output Enabled (`CFG_OUTPUT_ENABLED`) | **无** `RAW_OUTPUT_DRIVE` **且有** `OUTPUT_ENABLE` | 固定电压可开关通道（如 `jw_lvb` CH1–CH9）的上电 / Automatic 模式期望输出状态：`0`=关闭，`1`=开启。与偏移 3 `Configured Target Voltage` 按能力位严格互斥，绝不会在同一通道上同时可访问 |
| 18–19 | Reserved | — | 读回 `0`，拒绝写入（`0x02`） |

### 校准系数（偏移 20–28）

任意模式下均可通过 FC03 读取；**仅在 Calibration 模式下允许 FC06 写入**（其他模式
下写入返回异常 `0x03`）。

| 偏移 | 寄存器 | 能力位保护 | 说明 |
|---:|---|---|---|
| 20 | Output Cal K | `RAW_OUTPUT_DRIVE` | `UINT16` 尾数（`1–65535`），默认 `32768` |
| 21 | Output Cal B | `RAW_OUTPUT_DRIVE` | `INT16` 偏移量，单位为原始 DAC 码，默认 `0` |
| 22 | Measured Voltage Cal K | `VOLTAGE_MEASUREMENT` | `UINT16` 尾数（`1–65535`） |
| 23 | Measured Voltage Cal B | `VOLTAGE_MEASUREMENT` | `INT16` 偏移量，单位为 `×0.1 V` |
| 24 | Measured Current Cal K | `CURRENT_MEASUREMENT` | `UINT16` 尾数（`1–65535`） |
| 25 | Measured Current Cal B | `CURRENT_MEASUREMENT` | `INT16` 偏移量，单位与该板电流单位一致（`10^Current Unit Exp A/LSB`） |
| 26 | Output Cal K Exp | `RAW_OUTPUT_DRIVE` | `INT16` 十进制指数，范围 `-9..4`，默认 `-4`（v3.1 新增） |
| 27 | Measured Voltage Cal K Exp | `VOLTAGE_MEASUREMENT` | `INT16` 十进制指数，范围 `-9..4`，默认 `-6`（v3.1 新增） |
| 28 | Measured Current Cal K Exp | `CURRENT_MEASUREMENT` | `INT16` 十进制指数，范围 `-9..4`，通用默认 `-6`（`jw_lvb` 默认 `-3`，v3.1 新增） |
| 29 | Reserved | — | 读回 `0`，拒绝写入（`0x02`） |

**校准换算公式：** `calibrated = raw × K × 10^K_EXP + B`，其中测量轴的 `raw` 为未
校准原始 ADC 码，输出轴的 `raw` 为目标电压原始值（`×0.1 V`），换算结果为原始 DAC 码。
完整推导见 [`../parameter-reference.md`](../parameter-reference.md)，原理与实操见
[`calibration-theory.zh.md`](calibration-theory.zh.md) 与 [`psb-factory-reference.zh.md`](psb-factory-reference.zh.md)。

### 校准会话命令（偏移 30–33）

**仅在 Calibration 模式下可写（其他模式下写入返回 `0x03`）。**

| 偏移 | 寄存器 | 能力位保护 | 说明 |
|---:|---|---|---|
| 30 | Cal Output Enable | `RAW_OUTPUT_DRIVE` | `1`=开启校准输出，`0`=关闭并将 DAC 归零。全板同一时刻仅允许一个通道开启 |
| 31 | Cal DAC Code | `RAW_OUTPUT_DRIVE` | 原始 DAC 码（`0–65535`，受固件编译期 `CONFIG_VC_CAL_MAX_RAW_DAC` 上限约束） |
| 32 | Cal Sample Command | `VOLTAGE_MEASUREMENT` 或 `CURRENT_MEASUREMENT` | 写入 `1` 同步触发一次新鲜 ADC 采样，完成后读回 `0` |
| 33 | Cal Commit Command | 任意校准能力位 | 写入 `1` 将当前通道的校准系数（偏移 `20–28`）持久化到 NVS（**`vc/chN/cal` 的唯一 NVS 写入路径**；要求输出已关闭且 DAC 码为 0） |
| 34–39 | Reserved | — | 读回 `0`，拒绝写入（`0x02`） |

---

## 11. 命令与模式枚举

### 11.1 Operating Mode

| 值 | 名称 |
|---:|---|
| 0 | Normal |
| 1 | Automatic |
| 2 | Calibration |

### 11.2 Output Action

| 值 | 固件枚举名 | 作为主机命令（通道偏移 0） | 作为过流保护动作（通道偏移 14） | 说明 |
|---:|---|:---:|:---:|---|
| 0 | `NONE` | 是 | 是 | 无动作 |
| 1 | `ENABLE` | 是 | **否**（`0x03`） | 使能通道输出（若缺少 `OUTPUT_ENABLE` 则为常开通道） |
| 2 | `DISABLE_GRACEFUL` | 是 | 是 | DAC 通道平滑降压至 0 V 后关断 `HV_EN`；无 DAC 通道直接关断 |
| 3 | `DISABLE_IMMEDIATE` | 是 | 是 | DAC 立即归零，在 DAC 通道上保持 `HV_EN`（进入 `DISABLED_HV_ON`）；无 DAC 通道直接关断 |
| 4 | `DISABLE_FORCE`（主机库称 `ForceOutputZero`） | 固件接受（注：`Psb::Core` 客户端在主机侧主动拦截） | 是 | DAC 立即归零并同时切断 `HV_EN`（进入 `DISABLED_SAFE`） |

注：对于缺少 `CH_CAP_OUTPUT_ENABLE` 的常开锁定通道（如 `jw_lvb` CH0），任何主机侧
显式关断命令（`2`/`3`/`4`）均会被固件以 `0x03` 拒绝，但内部过流保护动作仍可正常切
断输出以保障硬件安全。

### 11.3 Channel Fault Command

| 值 | 名称 |
|---:|---|
| 0 | None（执行后读回值） |
| 1 | Clear Active Fault Block（若故障条件仍不安全，如电流高于安全带，则拒绝并返回 `0x03`） |
| 2 | Clear Fault History |

### 11.4 Param Action（务必区分系统级与通道级 NVS 语义！）

| 值 | 名称 | 系统级（System Holding 偏移 39） | 通道级（Channel Holding 偏移 2） |
|---:|---|---|---|
| 0 | None | 无动作（执行后读回 0） | 无动作（执行后读回 0） |
| 1 | Save | **仅保存系统配置 `vc/sys`**（**不会**保存 `vc/chN/cfg` 或 `vc/chN/cal`，对 `mb/cfg` 为空操作） | **仅保存该通道运行配置 `vc/chN/cfg`**（**不会**保存 `vc/chN/cal`） |
| 2 | Load | 从 NVS 重新加载 `vc/sys` 与 `mb/cfg`（`boot_cfg`） | 从 NVS 重新加载该通道的 `vc/chN/cfg` 与 `vc/chN/cal` |
| 3 | Factory Reset | **危险警告：调用 `erase_all()` 擦除整块 NVS——会抹掉所有通道已校准的 `vc/chN/cal` 系数**，并将 `vc/sys` 与 `mb/cfg` 恢复默认！ | 仅将该通道 RAM 运行配置恢复编译期默认，并重新加载已保存的 `vc/chN/cal`（**保留 NVS 校准系数**） |
| 255 | Software Reset | 先发送 FC06 响应再执行 MCU 软件复位 | **非法**（返回异常 `0x03`） |

### 11.5 Recovery Policy Mode

| 值 | 名称 |
|---:|---|
| 0 | Manual Latch |
| 1 | Auto Retry |
| 2 | Auto Derate Retry |
| 3 | Never Retry |

仅在 Automatic 工作模式下生效；详见 [`../operating-mode-guide.md`](../operating-mode-guide.md) 第 4 节。

### 11.6 Protection Mode

| 值 | 名称 |
|---:|---|
| 0 | Disabled |
| 1 | Flag Only（仅记录故障历史，不切断输出） |
| 2 | Apply Output Action（记录故障历史并按偏移 14 执行保护动作） |

---

## 12. 能力标志位

底层固件门控契约详见 [`../channel-capability-model.md`](../channel-capability-model.md)。

### 12.1 System Capability Flags（System Input 偏移 3）

| 位 | 掩码 | 含义 |
|---:|---:|---|
| 0 | `0x0001` | 支持 Automatic 工作模式 |
| 1 | `0x0002` | 板载环境传感器存在（`CONFIG_SYS_STATUS_BOARD_ENV=y`，偏移 6/7 温湿度有效） |
| 2 | `0x0004` | 支持 Calibration 模式 |
| 3 | `0x0008` | 外部环境传感器监测模块存在（`CONFIG_ENV_MONITOR=y`，偏移 17–20 遥测与保持偏移 4 轮询周期有效，v3.4 新增） |

### 12.2 Channel Capability Flags（Channel Input 偏移 9）

| 位 | 掩码 | 名称 | 含义 |
|---:|---:|---|---|
| 0 | `0x0001` | `CH_CAP_OUTPUT_ENABLE` | 通道输出可开关（缺失则表示常开锁定，禁止显式关闭） |
| 1 | `0x0002` | `CH_CAP_RAW_OUTPUT_DRIVE` | 具备 DAC 连续可调输出驱动能力 |
| 2 | `0x0004` | `CH_CAP_VOLTAGE_MEASUREMENT` | 具备电压采样测量能力 |
| 3 | `0x0008` | `CH_CAP_CURRENT_MEASUREMENT` | 具备电流采样测量能力 |
| 4 | `0x0010` | `CH_CAP_HARDWARE_STATUS` | 预留硬件故障证据位 |

---

## 13. 状态位与故障位字段

### 13.1 Channel Status Bits（Channel Input 偏移 0）

| 位 | 掩码 | 含义 |
|---:|---:|---|
| 0 | `0x0001` | 输出驱动电平非零（`OUTPUT_DRIVE_NONZERO`） |
| 1 | `0x0002` | 输出使能已激活（`OUTPUT_ENABLE_ACTIVE`） |
| 2 | `0x0004` | 正在斜坡过程中（`RAMPING_ACTIVE`） |
| 3 | `0x0008` | 存在当前故障阻断（`ACTIVE_FAULT`） |
| 4 | `0x0010` | 存在故障历史记录（`FAULT_HISTORY`） |
| 5 | `0x0020` | Automatic 重试冷却计时中（`COOLDOWN_ACTIVE`） |
| 6 | `0x0040` | 测量数据陈旧（`MEASUREMENT_STALE`） |

### 13.2 Fault Cause Bits（Channel Input 偏移 1/2，System Input 偏移 14）

| 位 | 掩码 | 含义 |
|---:|---:|---|
| 1 | `0x0002` | 电流超限（`VC_FAULT_CURRENT`） |
| 2 | `0x0004` | 测量无效（`VC_FAULT_MEASUREMENT`） |
| 3 | `0x0008` | 输出硬件故障（`VC_FAULT_HARDWARE`） |
| 4 | `0x0010` | 变体安全联锁（`VC_FAULT_INTERLOCK`） |
| 5 | `0x0020` | 自动重试次数耗尽（`VC_FAULT_RETRY_EXHAUST`） |
| 6 | `0x0040` | 自动启动配置无效（`VC_FAULT_CFG_INVALID`） |
| 7 | `0x0080` | 测量数据陈旧（`VC_FAULT_STALE`） |

第 0 位（`0x0001`）当前未分配；多个故障位可同时置位（如 `0x0022` = 过流 + 重试耗尽）。

### 13.3 External Environment Status Bits（System Input 偏移 20，v3.4+）

| 位 | 掩码 | 名称 | 含义 |
|---:|---:|---|---|
| 0 | `0x0001` | `EXT_ENV_STATUS_PRESENT` | 传感器探测（`device_init`）成功，当前总线上在线 |
| 1 | `0x0002` | `EXT_ENV_STATUS_VALID` | 偏移 17–19 当前持有至少一次有效 T/RH/P 采样值 |
| 2 | `0x0004` | `EXT_ENV_STATUS_STALE` | 最近采样失败，偏移 17–19 暂时保留上次有效值，正在重试/恢复 |
| 3 | `0x0008` | `EXT_ENV_STATUS_FAULT` | 连续失败达到阈值，已触发总线恢复并将偏移 17–19 置回无效哨兵值（`0x8000` / `0xFFFF`） |
| 4 | `0x0010` | `EXT_ENV_STATUS_PAUSED` | 轮询已暂停（`EXT_ENV_POLL_INTERVAL == 0`），恢复前不再产生 I2C 总线通信 |

---

## 14. 已量产板卡变体档案

客户端切勿在代码中写死下表参数，必须在连接时通过第 5 节发现寄存器动态读取。

### 14.1 `jw_hvb`（高压板，`Variant ID = 1`）

| 字段 | 取值 |
|---|---|
| Variant ID / HW Revision | `1` / `0`（`jw_hvb@A`，`rev A`）或 `1`（`jw_hvb@B`，`rev B`，默认） |
| 通道数与能力 | 默认 2 通道（支持 `jw_hvb_1ch.overlay` 单通道构建）；每通道 `0x000F`（全能力 DAC + V/I 测量） |
| 电压 / 电流量程 | `0.1 V/LSB` / `0.1 nA/LSB`（`Current Unit Exp = -10`） |
| 默认工作模式 / 斜坡 | `Normal`；默认斜坡步进 `150`（`15.0 V`）/ 间隔 `1 s` |
| 环境传感器 | 板载 SHT3x（`SYS_CAP_ENV_SENSOR = 0x0002`）；`jw_hvb@B` 另含外部 BME280 监测（`SYS_CAP_EXT_ENV_SENSOR = 0x0008`，`I2C3 @ 0x76`） |

### 14.2 `jw_lvb`（低压板，`Variant ID = 2`）

| 字段 | 取值 |
|---|---|
| Variant ID / HW Revision | `2` / `0`（`rev A`） |
| 通道数与能力 | 10 通道固定电压（无 DAC）：CH0 为 `0x000C`（常开锁定 + V/I 测量），CH1–CH9 为 `0x000D`（可开关 + V/I 测量，通过偏移 17 `CFG_OUTPUT_ENABLED` 控制默认开关） |
| 电压 / 电流量程 | `0.1 V/LSB` / **`1 mA/LSB`（`Current Unit Exp = -3`）**，默认过流阈值 `6000`（`6.0 A`） |
| 默认工作模式 | `Automatic`（上电默认使能各通道） |
| 板载环境传感器 | 无（`CONFIG_SYS_STATUS=n`，温湿度读回 `0`） |

---

## 15. 异常码

| 代码 | 名称 | 返回时机（及对应固件内部状态） |
|---:|---|---|
| `0x01` | Illegal Function | 功能码不是 `0x03`/`0x04`/`0x06` |
| `0x02` | Illegal Data Address | 访问保留寄存器、不存在的通道、当前通道缺少所需能力位的受保护寄存器、在非 Calibration 模式下读取原始 ADC（偏移 12–15），或写入只读寄存器（`REG_NOT_FOUND`、`REG_UNSUPPORTED`、`REG_READ_ONLY`、`VC_ERR_UNSUPPORTED_CHANNEL`、`VC_ERR_UNSUPPORTED_CAPABILITY`） |
| `0x03` | Illegal Data Value | 数值超范围、非法枚举、上下文不合法的动作、通道存在故障时切入 Automatic、不安全状态下清除故障、非 Calibration 模式下写校准寄存器、通道级 Software Reset（`REG_INVALID_VALUE`、`VC_ERR_INVALID_VALUE`、`VC_ERR_INVALID_COMMAND`、`VC_ERR_UNSAFE_STATE`） |
| `0x04` | Slave Device Failure | 内部存储或运行时故障，如 NVS 读写失败（`REG_IO_ERROR`、`VC_ERR_STORAGE`） |

---

## 16. 字节级帧示例

以下均以从站地址 `1` 为例（修改任意字节后须重算 CRC16）：

**读取前 15 个 System Input 寄存器（FC04，起始地址 `0`，数量 `15`；注：v3.3 客户端建议读取数量 `17` 即 `0x0011` 以一并获取偏移 15–16）：**

```
请求  : 01 04 00 00 00 0F B0 0E
响应  : 01 04 1E 00 03 00 00 00 01 00 07 00 02 00 03 00 F5 01 C2
        00 00 02 58 00 00 01 02 00 00 00 00 00 00 2B 7C
```
（字节数 `0x1E` = 30 字节 = 15 个寄存器；在 v3.3 固件上偏移 1 将返回 `0x0003`，偏移 10–11 返回打包 SemVer 如 `v0.92.0` = `0x005C0000`。）

**写入 System Holding 偏移 0（Operating Mode）= 1（Automatic），FC06：**

```
请求  : 01 06 00 00 00 01 48 0A
响应  : 01 06 00 00 00 01 48 0A   （FC06 成功时原样回显请求）
```

**写入通道 0 的 Configured Target Voltage（holding 偏移 3，绝对地址 `43` = `0x002B`）= `5000`（`500.0 V`），FC06：**

```
请求  : 01 06 00 2B 13 88 F4 94
响应  : 01 06 00 2B 13 88 F4 94
```

**尝试写入不支持/保留寄存器（在无 `SYS_CAP_EXT_ENV_SENSOR` 的板卡上写 System Holding 偏移 4，或任意保留偏移 5–38）——被拒绝（异常 `0x02`）：**

```
请求  : 01 06 00 04 00 01 09 CB
响应  : 01 86 02 C3 A1
```

---

## 17. 自行实现客户端——检查清单

- [ ] 最先校验 `Protocol Major` == `3`（并按需检查 `Protocol Minor >= 4`）。
- [ ] 先读 `Supported Channels` / `Active Channel Mask` 再访问通道块；先读并缓存每通道 `Capability Flags`（偏移 9）再按能力裁剪批量读写区间。
- [ ] 常规模式下通道 FC04 批量读取在偏移 `11`（数量 `12`）截止——偏移 `12–15` 原始 ADC 在非校准模式下会返回 `0x02`。
- [ ] 切勿轮询 `COMMAND` 类寄存器。
- [ ] 按字段应用正确比例：电压固定 `0.1 V/LSB`，**电流按偏移 15 `Current Unit Exp`（`10^exp A/LSB`）动态换算**，斜坡间隔与重试延时/窗口及外部环境轮询周期均为整数秒 `1 s/LSB`，外部气压为 `0.1 hPa/LSB`，校准增益为 `K × 10^K_EXP + B`。
- [ ] 处理环境传感器缺失/故障：既兼容 `0`（无传感器模块），也识别 `0x8000`（温度故障）与 `0xFFFF`（湿度/气压故障）；仅在 `SYS_CAP_EXT_ENV_SENSOR`（`0x0008`）置位时解读偏移 `17–20` 与写保持偏移 `4`。
- [ ] 牢记 NVS 边界：FC06 写从站地址/波特率（偏移 2/3）会**立即写入 NVS `"mb/cfg"`** 并于复位后生效；系统级 `Save` 仅保存 `vc/sys`（通道配置须对各通道单独执行通道级 `Save`）；`Cal Commit`（通道偏移 33）是校准系数的唯一落盘路径；系统级 `Factory Reset` 会抹除全板校准系数！
