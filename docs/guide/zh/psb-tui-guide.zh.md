# PSB TUI 用户指南（`psb-tui`）

`psb-tui` 是面向工程调试、上电联调与 SSH 终端控制的
Tier 2 交互式终端面板，支持通过 Modbus RTU 同时监控和控制一块或多块 Jianwei 电压
控制板（`jw_hvb` / `jw_lvb`）。它**不是**出厂校准工具，不包含校准模式界面；产线校准请使用
`psb-calib`（[`psb-calib-guide.zh.md`](psb-calib-guide.zh.md)），底层命令行与原理请参阅
[`psb-factory-reference.zh.md`](psb-factory-reference.zh.md) 与 [`calibration-theory.zh.md`](calibration-theory.zh.md)；需要本地图表与
SQLite 历史记录的图形界面请使用 `psb-desktop`（参见 [`../psb-monitor-guide.md`](../psb-monitor-guide.md)）。

*(English version: [../psb-tui-guide.md](../psb-tui-guide.md))*

---

## 1. 编译与启动

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-tui -j
host/bin/psb-tui
```

`psb-tui` 仅接受 `--version` 与 `--help`（不再支持 `-p`/`-b`/`-i`/`-t`/`-s` 等
命令行连接参数）。每次启动都会打开模式选择弹窗：

| 模式 | 适用场景 | 持久化文件 |
|---|---|---|
| `Single Board` | 单串口单板快速联调（立即弹出 Quick Connect 表单并在确认后自动连接）。 | `~/.config/psb/last_single.toml`（兼容回退 `~/.psb_demo_app/`） |
| `Multi-Board Topology` | 由多条串口总线、多块板卡及可选操作员通道分组组成的命名拓扑。 | `~/.config/psb/topology.toml`（或在拓扑向导中指定的任意文件） |

连接超时（Timeout）和空闲轮询间隔（Poll Interval）等应用级运行偏好通过顶部菜单栏的
`[Preferences]` 按钮编辑，独立保存在 `~/.config/psb/preferences.toml`（兼容回退
`~/.psb_demo_app/preferences.toml`）中。

---

## 2. 界面布局

```
┌ [Topology] [Group] [Preferences] [Connect All] [Disconnect All]  PSB Demo TUI (vX.Y.Z)          [Quit] ┐
├────────────────────────────────────────────────────────────────────────────────────────────────────────┤
│ Groups       │  board1  │ 2 Ch @ jw_hvb         ● 20m 34s  |  T: 24.1C  H: 41.2%  [Disconnect] [Remove]│
│  detector    ├─────────────────────────────────────────────────────────────────────────────────────────┤
│ Boards       │ Monitor    CH0    CH1                                                                   │
│  board1      ├─────────────────────────────────────────────────────────────────────────────────────────┤
│  board2      │                                                                                         │
│              │                      （所选板卡标签页内容，或所选通道分组面板）                         │
│              │                                                                                         │
├────────────────────────────────────────────────────────────────────────────────────────────────────────┤
│ OK: Target V                                    FW:v0.92.0  Proto:3.3   /dev/ttyUSB0 @115200 #1 [Setting]│
└────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

| 区域 | 内容 |
|---|---|
| 应用菜单栏（顶栏） | 全局操作：`Topology`、`Group`、`Preferences`、多板模式下的 `Connect All` / `Disconnect All`、居中应用标题与版本号、`Quit` |
| 侧边栏 | 先列出分组面板（`Groups`），再列出单板面板（`Boards`）；当仅有单块板卡且未配置分组时自动隐藏 |
| 板卡菜单栏 | 可直接编辑的板卡昵称（按 Enter 重命名）、通道数与型号摘要（`N Ch @ <variant>`，离线时为 `-- --`）、连接状态圆点 + 运行时间 + 温湿度（具备 `ENV_SENSOR` 时显示）、`[ Connect / Disconnect / Abort ]` 切换按钮，以及多板模式下的 `[ Remove ]` 按钮。*（工作模式与系统级 `Save` 位于右下角 `[Setting]` 弹窗中，不在板卡菜单栏重复放置。）* |
| 标签栏 | `Monitor` + 所选板卡上报的每个通道各一个 `CHn` 标签 |
| 主内容区 | 所选板卡的 `Monitor` 总表、单通道 `CHn` 详情页，或所选分组的总览表 |
| 状态栏 | 上一次操作的状态提示；单板视图下还会显示 `FW:vX.Y.Z`、`Proto:M.m`、串口连接信息与 `[Setting]` 按钮 |

导航方式：**Tab** 在控件间移动焦点，方向键在同行内移动并切换选择器，**Enter** 提交文
本框或非自动提交选择器的修改，**Space**/**←**/**→** 也可切换选择器。全程支持鼠标点
击。**Esc** 关闭当前打开的弹窗。

---

## 3. 建立连接

启动时选择 **`Single Board`** 会立即打开 Quick Connect 快速连接窗口（自动回填上次保
存在 `~/.psb_demo_app/last_single.toml` 中的参数），点击 **[ Connect ]** 后**立即自动
发起连接并扫描通道**。若会话中途断开连接后再次点击板卡菜单栏上的 **[ Connect ]**，则
会打开该板的 `Connection Settings` 弹窗：

```
┌ Connection Settings ─────────────┐
│ Port  : [/dev/ttyUSB0 ▾] [Rescan]│
│ Baud  : [115200]                 │
│ Slave : [1]                      │
│                                   │
│      [ Connect ]  [ Cancel ]     │
└───────────────────────────────────┘
```

- **Rescan** 重新枚举可用串口（Linux 下识别 `/dev/ttyUSB*`、`/dev/ttyACM*`、`/dev/ttyS*`；Windows 下识别 `COM*`）。
- 填写 Baud/Slave 后点击 **[ Connect ]**。板卡菜单栏上的同一按钮在连接进行中显示为
  **[ Abort ]**，连接成功后显示为 **[ Disconnect ]**。
- 连接状态圆点：空心灰点 = 离线，黄色沙漏 = 连接中，绿色呼吸灯 = 正常在线（若系统状
  态轮询连续超过 10 秒无响应则变为实心红点）。
- 断开连接后，所有通道标签页会自动收起，仅保留 `Monitor`；下次成功连接并完成通道扫描
  后重新展开。

在 **`Multi-Board Topology`** 模式下，向导中点击 `Connect Now` 同样会自动连接所有已
配置板卡；每块板卡保留独立的连接切换按钮，且顶栏额外提供 `Connect All` /
`Disconnect All`。

---

## 4. 双层菜单栏

应用菜单栏始终固定在最顶部，即使在单板模式下也不会合并进板卡菜单栏。

### 应用菜单栏

| 元素 | 行为 |
|---|---|
| `[Topology]` | 打开拓扑配置向导，可在运行中新增/移除串口总线与板卡 |
| `[Group]` | 打开分组向导，管理面向操作员的跨板逻辑通道分组 |
| `[Preferences]` | 编辑连接超时与轮询间隔，保存到 `~/.psb_demo_app/preferences.toml` |
| `[Connect All]` / `[Disconnect All]` | 仅在配置了多块板卡时显示；一键连接或断开全部板卡 |
| 居中标题 | 应用名称与 `psb-tui` 版本号 |
| `[Quit]` | 退出应用 |

### 板卡菜单栏

| 元素 | 行为 |
|---|---|
| 板卡昵称输入框 | 行内直接编辑，按 **Enter** 提交重命名（自动同步更新分组引用与拓扑文件） |
| `N Ch @ <variant>` | 板卡上报的通道数与变体型号（如 `2 Ch @ jw_hvb` 或 `10 Ch @ jw_lvb`；未连接时为 `-- --`） |
| 中间遥测区 | 连接指示圆点、可读运行时间，以及板载温湿度（仅在具备 `SYS_CAP_ENV_SENSOR` 的板卡如 `jw_hvb` 上显示） |
| `[ Connect / Disconnect / Abort ]` | 启动、中止或关闭该板的连接（见第 3 节） |
| `[ Remove ]` | 仅当拓扑中存在多于 1 块板卡时显示；安全地从运行拓扑中移除该板 |

*（工作模式 `[Normal ▾]` / `[Automatic ▾]` 及系统级 `[Save]` / `[Load]` / `[Factory]` 均位于状态栏右下角的 `[Setting]` 弹窗内——见第 7 节。）*

---

## 5. 板卡 Monitor 标签页

每个通道占一行，通道标识固定使用固件上报的硬件通道号（`CH0`、`CH1`、...）：

```
┌────┬──────────┬────────┬────────┬───────┬────────┬─────┬─────┬────────────┬───────┬───────┬──────┐
│    │ Vset (V) │ Status │  Vop   │ V (V) │ I (nA) │ Ru  │ Rd  │ Limit (nA) │ Fault │ Clear │ Save │
╞════╪══════════╪════════╪════════╪═══════╪════════╪═════╪═════╪════════════╪═══════╪═══════╪══════╡
│CH0 │  +500.0  │ [ ON ] │ +500.0 │+499.8 │ +12.3  │ 5.0 │ 5.0 │    1000    │  --   │ Clear │ Save │
│CH1 │   +0.0   │ [ OFF ]│  +0.0  │ +0.0  │  +0.0  │ 5.0 │ 5.0 │    1000    │  --   │ Clear │ Save │
└────┴──────────┴────────┴────────┴───────┴────────┴─────┴─────┴────────────┴───────┴───────┴──────┘
```

| 列 | 含义 | 是否可编辑 |
|---|---|---|
| `Vset (V)` / `En` | 在 DAC 通道（具备 `CH_CAP_RAW_OUTPUT_DRIVE`，如 `jw_hvb`）上为设定目标电压（V），输入后按 **Enter** 写入；在可开关固定电压通道（仅具备 `CH_CAP_OUTPUT_ENABLE`，如 `jw_lvb` CH1–CH9）上显示为自动提交的 `Off`/`On` 启动状态选择器（`CFG_OUTPUT_ENABLED`）；在常开锁定通道（`jw_lvb` CH0）上显示 `n/a`。 | 是（视能力而定） |
| `Status` | `[ OFF ]` / `[  ON  ]` / `[ RAMP ]`（常开锁定通道显示 `n/a`） | 点击切换 |
| `Vop` | 当前运行目标电压（实时向 `Vset` 斜坡逼近；固定电压通道显示 `n/a`） | 只读 |
| `V (V)` | 测量电压 | 只读 |
| `I (<单位>)` | 测量电流——列头单位（`nA`、`uA`、`mA` 或 `A`）根据板卡上报的 `CurrentUnitExp` 自动决定（`jw_hvb` 为 `nA`，`jw_lvb` 为 `mA`） | 只读 |
| `Ru` / `Rd` | 斜坡上升 / 下降步进（V/间隔；固定电压通道显示 `n/a`） | 输入后按 **Enter** 写入 |
| `Limit (<单位>)` | 过流保护阈值，单位与 `I (<单位>)` 列一致 | 输入后按 **Enter** 写入 |
| `Fault` | 与保护模式相关的故障简码，见下文 | 只读 |
| `Clear` | 清除故障——目标取决于保护模式，见下文 | 点击 |
| `Save` | 将**该通道**的运行配置（`vc/chN/cfg`）保存到 NVS（`CH_PARAM_ACTION = SAVE`） | 点击 |

当通道缺少某项硬件能力时，对应单元格显示 `n/a`。

**Status 按钮点击行为**——基于能力感知的 `channelIsOn()` 在使能与平滑关断间切换：

| 当前状态 | 点击后的动作 |
|---|---|
| 关闭（`!channelIsOn`） | 发送 `Enable`（DAC 通道开启使能并向 `Vset` 斜坡；固定电压通道闭合输出开关） |
| 正在斜坡中（`RAMP`） | 无动作（等待斜坡完成） |
| 已开启（`channelIsOn`） | 发送 `DisableGraceful`（DAC 通道平滑降压关断；固定电压通道立即断开开关） |

**Fault 列与 Clear 按钮语义**取决于该通道当前的过流保护模式（见第 6 节）：

| 保护模式 | Fault 列显示 | Clear 按钮清除对象 |
|---|---|---|
| `Apply-Action` | **当前故障**（保护已实际切断输出） | 当前故障阻断（Active Fault Block） |
| `FlagOnly` | **故障历史**（输出未被动过，仅留下历史记录） | 故障历史（Fault History） |
| `Disabled` | 当前故障，暗色显示（对非过流硬件故障仍有意义） | 当前故障阻断 |

故障代码：`CL` 过流、`MI` 测量无效、`HW` 硬件故障、`IL` 安全联锁、`RE` 重试耗尽、
`CI` 配置无效、`ST` 数据陈旧。多个代码可同时出现（如 `CL RE`）。

---

## 6. 单通道标签页（`CHn`）

```
 Live │ Vop:+500.0 V  V:+499.8 V  I:+12.3 nA  Status:ON  Retries:0 │ Control │ [Enable] [Disable] [Kill] │ Name: [bias] [detector/bias]

┌ Startup Policy ───────────┐  ┌ Recovery Policy ────────────┐
│ Vset    : +500.0      V  │  │ Policy : [AutoRetry ▾]      │
│ Ramp up : 5.0        V/s │  │ Max    : 3    Win: 60    s │
│ Ramp dn : 5.0        V/s │  │ Delay  : 10               s │
└───────────────────────────┘  │ Derate : 0               LSB│
┌ Protection Policy ────────┐  │ Band   : 10                %│
│ Limit  : 1000        nA  │  └─────────────────────────────┘
│ Mode   : [Apply-Action ▾]│  ┌ Setting ────────────────────┐
│ Action : [Dis-Graceful ▾]│  │ [Save] [Load] [Factory]    │
│              [ClrActive] │  └─────────────────────────────┘
│              [ClrHist]   │
└───────────────────────────┘
```

### Live 行与分组别名控件（`Name`）
显示运行目标电压、实测电压/电流、状态徽标（`OFF` / `ON` / `RAMP` / `ON RAMP` /
`FAULT` / `COOL` / `STALE`）与当前滑动窗口重试次数。`[Enable]` / `[Disable]` /
`[Kill]` 点击即刻发送 `Enable` / `DisableGraceful` / `DisableImmediate`（无输出开关能
力的通道隐藏此区）。若该通道已加入某个分组，行尾会显示 `Name:` 别名输入框与
`[group/alias]` 跳转按钮，修改别名会双向同步到分组视图。

### Startup Policy 面板
- **DAC 通道**（`jw_hvb`）：`Vset`、`Ramp up`、`Ramp dn` 文本框，各自按 **Enter** 提交。
- **可开关固定电压通道**（`jw_lvb` CH1–CH9）：显示 `Startup : [Off/On ▾] (AUTOMATIC-mode desired state)`，切换后自动提交 `CFG_OUTPUT_ENABLED`。
- **常开锁定通道**（`jw_lvb` CH0）：显示只读说明 `"fixed output, always on — no configurable setpoint"`。

### Protection Policy 面板
仅当通道同时具备电压与电流测量能力时显示。`Limit` 单位随 `CurrentUnitExp` 自动匹配
（`jw_hvb` 为 `nA`，`jw_lvb` 为 `mA`），按 **Enter** 提交。`Mode` 与 `Action` 选择器
切换后**不会自动写入**——必须按 **Enter** 提交。`[ClrActive]` 与 `[ClrHist]` 分别直
接清除当前故障阻断与故障历史。

### Recovery Policy 面板
`Policy` 在 `ManualLatch` / `AutoRetry` / `AutoDerate` / `NeverRetry` 间切换（按
**Enter** 提交）；`Max`、`Win`、`Delay`、`Derate`、`Band` 各自按 **Enter** 提交。行
为定义详见 [`../operating-mode-guide.md`](../operating-mode-guide.md) 第 4 节。

### Setting 面板（单通道持久化）
`[Save]` / `[Load]` / `[Factory]` 发送单通道级 `CH_PARAM_ACTION`：
- `[Save]`：仅将该通道的 `vc/chN/cfg` 保存到 NVS（不影响其他通道，也不触碰 `vc/chN/cal`）。
- `[Load]`：从 NVS 重新加载该通道的 `vc/chN/cfg` 与 `vc/chN/cal`。
- `[Factory]`：仅将该通道 RAM 中的运行参数恢复默认并重读 NVS 中的 `vc/chN/cal`（**保留出厂校准系数**）。

---

## 7. System Config 弹窗（`[Setting]`）

通过状态栏右下角的 **[Setting]** 打开：

```
┌──────────── System Config — board1 ────────────┐
│ Working Mode  : [Normal ▾]                     │
│ Startup Policy: [Load NVS Config ▾]            │
│────────────────────────────────────────────────│
│          [Save]    [Load]    [Factory]         │
│────────────────────────────────────────────────│
│              Modbus (next boot)                │
│ Slave Address : [1       ]                     │
│ Baud Rate     : [115200 ▾]                     │
│                 [ Save Modbus ]                │
│────────────────────────────────────────────────│
│                   [ Reset ]                    │
│────────────────────────────────────────────────│
│                   [ Close ]                    │
└────────────────────────────────────────────────┘
```

| 控件 | 作用 |
|---|---|
| Working Mode | `[Normal ▾]` / `[Automatic ▾]` —— **切换后立即自动提交生效** |
| Startup Policy | `Load NVS Config` 或 `Factory Default`（切换后按 **Enter** 提交）——决定板卡下次启动时加载哪套通道运行参数 |
| `[Save]` | 发送 `SYS_PARAM_ACTION = SAVE`：**仅将系统级配置（`vc/sys`：工作模式与启动策略）保存到 NVS，不会保存各通道的 `vc/chN/cfg`**——通道运行配置请使用第 5/6 节中的按通道 `[Save]`！ |
| `[Load]` | 发送 `SYS_PARAM_ACTION = LOAD`：从 NVS 重新加载 `vc/sys`（及下次启动的 `mb/cfg`） |
| `[Factory]` | **严重警告：**发送 `SYS_PARAM_ACTION = FACTORY_RESET`，固件会执行 `erase_all()` **擦除整块 NVS 的所有键值——包括所有通道的 `vc/chN/cal` 出厂校准系数**！若只需重置通道运行参数，请使用第 6 节中的单通道 `[Factory]` |
| Slave Address / Baud Rate + `[ Save Modbus ]` | 写入下次启动生效的 Modbus 从站地址与波特率（FC06 写入时即持久化到 NVS `"mb/cfg"`）。**当前连接保持旧参数不变，复位后才切换为新参数** |
| `[ Reset ]` | 发送软件复位（`SYS_PARAM_ACTION = 255`）并断开当前会话；待板卡重启后手动重连 |
| `[ Close ]` / Esc | 关闭弹窗 |

---

## 8. 状态栏

| 元素 | 含义 |
|---|---|
| 消息区 | 最近一次操作结果，成功为绿色（`OK: ...`），错误/警告为红色（`Error: ...`） |
| `FW:` / `Proto:` | 固件 SemVer 版本与协议版本（仅在单板视图已连接时显示，如 `FW:v0.92.0  Proto:3.3`） |
| 连接字符串 | `<port> @<baud> #<slave>`、`Connecting...` 或 `offline`（单板视图显示） |
| `[Setting]` | 打开第 7 节的 System Config 弹窗（单板视图显示） |

分组面板（Group Dashboard）可能聚合了来自多块板卡的通道，因此只显示状态消息，不显示单板专属的固件版本或串口字符串。

---

## 9. 多板拓扑机制（Topology）

拓扑定义了硬件连接关系：有哪些串口总线（Bus）、每条总线上挂载了哪些板卡（Board），以及每块板卡的唯一昵称。

| 概念 | 含义 |
|---|---|
| Bus（总线） | 一个物理串口设备加波特率。同一 RS-485 总线上的多块板卡共享唯一的工作线程串行化收发。 |
| Board（板卡） | 总线上的一个 Modbus 从站，在界面中以唯一昵称标识。 |
| Channel（通道） | 板卡固件上报的硬件通道索引，单板视图中固定显示为 `CHn`。 |

推荐配置顺序：**先配拓扑，再建分组**——先连接板卡让固件上报真实通道数，再用 `[Group]` 向导把具体板卡通道编入业务分组。

---

## 10. 操作员通道分组（Group）

分组是在硬件拓扑之上构建的操作员逻辑视图，不会额外发起重复轮询；每一行直接映射到底层某块板卡的某个通道。分组 Monitor 表第一列显示组内通道别名，最后一列 `Go` 按钮显示硬件标识 `board_nickname/CHn`，点击即可跳转到对应的单板通道页。组内添加通道采用“先选板卡、再选通道”的两级选择器，已被任意分组占用的通道会自动隐藏。

---

## 11. 命名规则

| 名称 | 唯一性范围 | 规则 |
|---|---|---|
| 板卡昵称（Board nickname） | 整个拓扑全局唯一 | 必填且不可重复 |
| 板卡通道 ID | 整个拓扑全局唯一 | `board_nickname/CHn`（`CHn` 为固件通道号） |
| 分组名（Group name） | 整个拓扑全局唯一 | 必填且不可重复 |
| 组内通道别名（Alias） | 单个分组内唯一 | 同一分组内不可重名；不同分组间允许使用相同名称 |
| 分组通道 ID | 整个拓扑全局唯一 | `group_name/alias` |

每个硬件通道最多只能归属一个分组（也可以不加入任何分组）；未自定义别名时默认为 `CHn`。

---

## 12. 拓扑配置文件格式与 `psb-svc` 协同

默认路径：

| 文件 | 用途 |
|---|---|
| `~/.psb_demo_app/topology.toml` | 多板拓扑默认保存路径 |
| `~/.psb_demo_app/last_single.toml` | 单板快速连接记忆文件 |
| `~/.psb_demo_app/preferences.toml` | 超时与轮询间隔等运行偏好 |
| `/etc/psb/topology.toml` | `psb-svc` 守护进程 systemd 部署推荐路径（与 TUI 使用完全相同的 TOML 格式） |

拓扑文件示例：

```toml
[[bus]]
name = "rack-a"
port = "/dev/ttyUSB0"
baud_rate = 115200

  [[bus.board]]
  nickname = "hvb-left"
  slave_id = 1

  [[bus.board]]
  nickname = "hvb-right"
  slave_id = 2

[[bus]]
name = "rack-b"
port = "/dev/ttyUSB1"
baud_rate = 115200

  [[bus.board]]
  nickname = "lvb-aux"
  slave_id = 1

[[group]]
name = "detector"

  [[group.channel]]
  board = "hvb-left"
  channel = 0
  alias = "bias"

  [[group.channel]]
  board = "hvb-right"
  channel = 1
  alias = "guard"
```

### 将 TUI 编排好的拓扑交付给 `psb-svc`

`psb-svc`、`psb-desktop`、`psb-tui` 与 `psb-factory`（`psb-factory cli`）共用 `Psb::Core`（`host/libs/psb_core/`）中的同一套 TOML 解析与校验规则：

```sh
sudo install -m 0644 ~/.psb_demo_app/topology.toml /etc/psb/topology.toml
sudo systemctl restart psb-svc
psbctl topology
psbctl health
```

---

## 13. 典型操作流程

在 `jw_hvb` 上将通道 0 升压至 500 V，观察运行后再平滑关断：

1. 启动 `psb-tui` → 选择 `Single Board` → 在 Quick Connect 中确认串口并点击 `[ Connect ]`（自动连接并扫描通道）。
2. 在 `Monitor` 标签页（或 `CH0` 标签页）的 CH0 `Vset (V)` 中输入 `500.0`，按 **Enter**。
3. 点击 `Status` 按钮（`[ OFF ]` → 触发使能），斜坡期间显示 `[ RAMP ]`，`Vop` 到达 `Vset` 后变为 `[  ON  ]`。
4. 实时观察 `V (V)` 与 `I (<单位>)`。
5. 若 `Fault` 出现故障码：排查外部原因后按第 5/6 节规则点击 `Clear` / `[ClrActive]`。
6. 再次点击 `Status` 平滑降压关断，或在 `CH0` 页使用 `[Disable]` / `[Kill]`。

---

## 14. 与其他工具的关系

| 工具 | 可执行文件 | 用途 |
|---|---|---|
| Terminal TUI（本文档） | `psb-tui` | 交互式多板监控、控制与拓扑/分组可视化编排 |
| Production Calibration Wizard | `psb-calib` | 产线全屏向导、工装提示、闭环自检与单页 A4 PDF 证书导出 — 见 [`psb-calib-guide.zh.md`](psb-calib-guide.zh.md) |
| Factory CLI & REPL | `psb-factory` (`cli` / `repl`) | 可脚本化单次命令与专家校准 REPL；支持 `--topology`/`--board` 或 `-p`/`-b`/`-i` — 见 [`psb-factory-reference.zh.md`](psb-factory-reference.zh.md) |
| PSB Service / Gateway | `psb-svc` / `psbctl` / `psb-gateway` | 生产环境后台守护进程、本地控制 CLI 与 Web 网关 |

若需开发或维护主机端客户端，请一并阅读 [`../client-architecture-and-pitfalls.md`](../client-architecture-and-pitfalls.md)。

---

## 15. 故障排查

| 现象 | 原因 / 处理方法 |
|---|---|
| 连接立即失败 | 串口选错、板卡未上电，或另一进程（如 `psb-svc`、`psb-factory`）已持有串口锁——同一物理串口同一时刻只能由一个进程独占。 |
| 输入新数值后又跳回原值 | 未按 **Enter** 就移开了焦点，修改未发送。重新输入后按 Enter。 |
| 切换了选择器但板卡未变化 | 切换了 Mode/Action/Policy/Startup Policy 选择器但未按 **Enter**——只有 `[Setting]` 中的 Working Mode 和固定电压通道的 `En`/`Startup` 会自动提交（见第 6–7 节）。 |
| 通道标签页消失 | 连接已断开，自动收起为仅剩 `Monitor`；重连并完成扫描后会恢复。 |
| 单板模式的串口参数与此前多板配置不一致 | 单板快速连接与多板拓扑刻意分离存储在 `last_single.toml` 与 `topology.toml` 两个文件中。 |
| 修改从站地址或波特率后板卡无响应 | 新通信参数在执行复位后生效（第 7 节）——板卡重启后请改用*新*地址/波特率重新连接。 |
