# PSB TUI User Guide (`psb-tui`)

A quick-start reference for `psb-tui`, the Tier 2 interactive terminal dashboard for
live monitoring and control of one or more Jianwei voltage-control boards over
Modbus RTU. This is an **engineering / bring-up / SSH terminal tool**, not the
factory calibration tool — it has no calibration-mode UI. For calibrating a
board, use [`psb-calib`](psb-calib-guide.md) (or [`psb-factory-reference.md`](psb-factory-reference.md)); for the full desktop
graphical monitor with SQLite history and charts, see
[`psb-monitor-guide.md`](psb-monitor-guide.md).

*(中文版本: [zh/psb-tui-guide.zh.md](zh/psb-tui-guide.zh.md))*

---

## 1. Build and launch

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-tui -j
host/bin/psb-tui
```

`psb-tui` accepts only `--version` and `--help` (no `-p`/`-b`/`-i`/`-t`/`-s`
command-line connection flags). Every launch opens the interactive mode
selector:

| Mode | Use it for | Saved file |
|---|---|---|
| `Single Board` | Quick bring-up of one board on one serial port (opens the Quick Connect form immediately and auto-connects). | `~/.config/psb/last_single.toml` (with legacy `~/.psb_demo_app/` fallback) |
| `Multi-Board Topology` | A named topology of buses, boards, and optional channel groups. | `~/.config/psb/topology.toml` (or legacy `~/.psb_demo_app/topology.toml`, or any file selected in the topology wizard) |

App-level runtime preferences, such as connection timeout and poll interval,
are saved separately in `~/.config/psb/preferences.toml` (falling back to
`~/.psb_demo_app/preferences.toml`) from the `[Preferences]` button.

---

## 2. Screen layout

```
┌ [Topology] [Group] [Preferences] [Connect All] [Disconnect All]  PSB Demo TUI (vX.Y.Z)          [Quit] ┐
├────────────────────────────────────────────────────────────────────────────────────────────────────────┤
│ Groups       │  board1  │ 2 Ch @ jw_hvb         ● 20m 34s  |  T: 24.1C  H: 41.2%  [Disconnect] [Remove]│
│  detector    ├─────────────────────────────────────────────────────────────────────────────────────────┤
│ Boards       │ Monitor    CH0    CH1                                                                   │
│  board1      ├─────────────────────────────────────────────────────────────────────────────────────────┤
│  board2      │                                                                                         │
│              │              (selected board tab, or selected group dashboard)                          │
│              │                                                                                         │
├────────────────────────────────────────────────────────────────────────────────────────────────────────┤
│ OK: Target V                                    FW:v0.92.0  Proto:3.3   /dev/ttyUSB0 @115200 #1 [Setting]│
└────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

| Region | Contents |
|---|---|
| App menu bar | Top-level actions: `Topology`, `Group`, `Preferences`, multi-board `Connect All` / `Disconnect All`, centered app title/version, `Quit` |
| Sidebar | Group dashboards first, then board dashboards; hidden when there is only one board and no groups |
| Board menu bar | Editable board nickname (Enter to rename), channel/variant summary (`N Ch @ <variant>`, `-- --` while offline), live connection indicator + uptime + temperature/humidity (when `ENV_SENSOR` present), `[ Connect / Disconnect / Abort ]` toggle, and `[ Remove ]` (when >1 board exists). *(Working Mode and system `Save` live in the `[Setting]` popup, not on the board menu bar.)* |
| Tab bar | `Monitor` + one `CHn` tab per channel the selected board reports |
| Main content | The selected board Monitor table, selected board channel tab, or selected group dashboard |
| Status bar | Last operation's result message; board dashboards also show `FW:vX.Y.Z`, `Proto:M.m`, connection string, and `[Setting]` |

Navigation: **Tab** moves focus between controls, arrow keys move within a
row and cycle selector values, **Enter** commits a text field or a cycler,
**Space**/**←**/**→** also cycle a selector. Mouse click works everywhere.
**Esc** closes whichever modal is open.

---

## 3. Connecting

Choosing **`Single Board`** at launch opens the Quick Connect form immediately
(pre-filled from `~/.psb_demo_app/last_single.toml`) and **auto-connects** as
soon as you click **[ Connect ]**. If you later disconnect (or reconnect to a
different port/baud/slave mid-session), click **[ Connect ]** on the board menu
bar to open the board's `Connection Settings` modal:

```
┌ Connection Settings ─────────────┐
│ Port  : [/dev/ttyUSB0 ▾] [Rescan]│
│ Baud  : [115200]                 │
│ Slave : [1]                      │
│                                   │
│      [ Connect ]  [ Cancel ]     │
└───────────────────────────────────┘
```

- **Rescan** re-lists available serial ports (`/dev/ttyUSB*`, `/dev/ttyACM*`, `/dev/ttyS*` on Linux; `COM*` on Windows).
- Fill in Baud/Slave, then **[ Connect ]**. The board menu-bar button reads
  **[ Abort ]** while a connection attempt is in flight, and **[ Disconnect ]**
  once connected — it's the same button throughout.
- The connection indicator dot: hollow gray = offline, yellow hourglass =
  connecting, breathing green = connected (turns solid red if system status polls
  go stale for >10 s).
- On disconnect, all channel tabs collapse back to just `Monitor` — they
  reappear after the next successful connect and channel scan.

In **`Multi-Board Topology`** mode, clicking `Connect Now` in the launch wizard
likewise auto-connects every configured board. Each board has its own
board-local connection toggle, and the app menu bar exposes `Connect All` /
`Disconnect All` when more than one board is configured.

---

## 4. Menu bars

The app menu bar is always a dedicated top-level bar. It does not collapse into
the selected board's menu, even in single-board mode.

### App menu bar

| Element | Behavior |
|---|---|
| `[Topology]` | Opens the topology wizard for single-board or multi-board hardware configuration |
| `[Group]` | Opens the group wizard for operator-facing channel groups |
| `[Preferences]` | Edits app runtime preferences such as timeout and poll interval (`~/.psb_demo_app/preferences.toml`) |
| `[Connect All]` / `[Disconnect All]` | Multi-board mode only; starts or stops every board session |
| Center title | App title and TUI version |
| `[Quit]` | Exits the application |

### Board menu bar

| Element | Behavior |
|---|---|
| Board nickname | Editable inline input (press **Enter** to rename the board across the topology and groups) |
| `N Ch @ <variant>` | Channel count and variant name reported by the board (e.g. `2 Ch @ jw_hvb` or `10 Ch @ jw_lvb`; `-- --` until connected) |
| Center telemetry | Connection dot, human-readable uptime, and (on boards with `SYS_CAP_ENV_SENSOR` such as `jw_hvb`) board temperature and humidity — shown when connected |
| `[ Connect / Disconnect / Abort ]` | Starts, aborts, or closes this board's session (see §3) |
| `[ Remove ]` | Shown only when more than one board exists; removes this board from the live topology cleanly |

*(Working Mode `[Normal ▾]` / `[Automatic ▾]` and system-level `[Save]` / `[Load]` / `[Factory]` live in the `[Setting]` (`System Config`) popup — see §7.)*

---

## 5. Board Monitor tab

One row per board channel, all key control fields in one table. Board view uses
the firmware-reported channel index (`CH0`, `CH1`, ...) as the channel's
canonical name.

```
┌────┬──────────┬────────┬────────┬───────┬────────┬─────┬─────┬────────────┬───────┬───────┬──────┐
│    │ Vset (V) │ Status │  Vop   │ V (V) │ I (nA) │ Ru  │ Rd  │ Limit (nA) │ Fault │ Clear │ Save │
╞════╪══════════╪════════╪════════╪═══════╪════════╪═════╪═════╪════════════╪═══════╪═══════╪══════╡
│CH0 │  +500.0  │ [ ON ] │ +500.0 │+499.8 │ +12.3  │ 5.0 │ 5.0 │    1000    │  --   │ Clear │ Save │
│CH1 │   +0.0   │ [ OFF ]│  +0.0  │ +0.0  │  +0.0  │ 5.0 │ 5.0 │    1000    │  --   │ Clear │ Save │
└────┴──────────┴────────┴────────┴───────┴────────┴─────┴─────┴────────────┴───────┴───────┴──────┘
```

| Column | Meaning | Editable? |
|---|---|---|
| `Vset (V)` / `En` | On DAC channels (`CH_CAP_RAW_OUTPUT_DRIVE`, e.g. `jw_hvb`): configured target voltage (V), type + **Enter** to write. On switchable fixed-voltage channels (`CH_CAP_OUTPUT_ENABLE` only, e.g. `jw_lvb` CH1–CH9): `Off`/`On` auto-committing startup/Automatic-mode cycler (`CFG_OUTPUT_ENABLED`). On locked always-on channels (`jw_lvb` CH0): `n/a`. | Yes (when supported) |
| `Status` | `[ OFF ]` / `[  ON  ]` / `[ RAMP ]` — see click behavior below (`n/a` if locked always-on) | Click to toggle |
| `Vop` | Operational target voltage (live, ramps toward `Vset`; `n/a` on fixed-voltage channels) | read-only |
| `V (V)` | Measured voltage | read-only |
| `I (<unit>)` | Measured current — column unit (`nA`, `uA`, `mA`, or `A`) is derived automatically from the board's `CurrentUnitExp` (`nA` on `jw_hvb`, `mA` on `jw_lvb`) | read-only |
| `Ru` / `Rd` | Ramp-up / ramp-down step (V per interval; `n/a` on fixed-voltage channels) | Type, **Enter** to write |
| `Limit (<unit>)` | Current-protection threshold in the same board-specific current unit (`nA`, `uA`, `mA`, or `A`) | Type, **Enter** to write |
| `Fault` | See mode-dependent semantics below | read-only |
| `Clear` | Clears a fault — target depends on protection mode, see below | Click |
| `Save` | Persists **this channel's** operational config (`vc/chN/cfg`) to NVS (`CH_PARAM_ACTION = SAVE`) | Click |

A cell shows `n/a` instead of a control when the channel lacks the underlying
capability (e.g. no `RAW_OUTPUT_DRIVE` → `n/a` for `Vop`, `Ru`, `Rd`; no
`CURRENT_MEASUREMENT` → `n/a` for `I`, `Limit`, `Fault`, `Clear`).

**Status button click behavior** — a single click toggles between enable and
graceful disable based on capability-aware `channelIsOn()`:

| Current state | Click does |
|---|---|
| Off (`!channelIsOn`) | Sends `Enable` (on DAC channels with `Vset = 0`, output enables at 0 V; on fixed-voltage channels, closes the output switch) |
| Ramping | Nothing (no-op — wait for it to settle) |
| On (`channelIsOn`) | Sends `DisableGraceful` (ramps down on DAC channels; switches off immediately on fixed-voltage channels) |

**Fault column** is mode-dependent — it shows different things depending on
that channel's current-protection mode (set on the channel tab, §6):

| Protection mode | Fault column shows | Clear button targets |
|---|---|---|
| `Apply-Action` | The **active** fault (protection actually disabled the output) | Active fault block |
| `FlagOnly` | **Fault history** (the only trace left — the output was never touched) | Fault history |
| `Disabled` | Active fault, dimmed (still meaningful for non-current faults) | Active fault block |

Fault codes: `CL` current, `MI` measurement, `HW` hardware, `IL` interlock,
`RE` retry-exhausted, `CI` config-invalid, `ST` stale. Multiple codes can
appear together (e.g. `CL RE` after auto-retry gives up).

---

## 6. Per-channel tab (`CHn`)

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

### Live panel
Read-only: operational target, measured V/I, status badge (`OFF` / `ON` /
`RAMP` / `ON RAMP` / `FAULT` / `COOL` / `STALE`), and the current auto-retry
count in the sliding window. `[Enable]` / `[Disable]` / `[Kill]` send
`Enable` / `DisableGraceful` / `DisableImmediate` immediately on click. Hidden
if the channel has no output capability.

### Startup Policy panel
- **DAC channels** (`CH_CAP_RAW_OUTPUT_DRIVE`, e.g. `jw_hvb`): `Vset`, `Ramp up`, `Ramp dn` — text fields, **Enter** to commit each.
- **Switchable fixed-voltage channels** (`CH_CAP_OUTPUT_ENABLE` without `RAW_OUTPUT_DRIVE`, e.g. `jw_lvb` CH1–CH9): `Startup : [Off/On ▾] (AUTOMATIC-mode desired state)` — auto-commits `CFG_OUTPUT_ENABLED` on change.
- **Locked always-on channels** (`jw_lvb` CH0): displays `"fixed output, always on — no configurable setpoint"`.

### Name control
Shown at the end of the Live row when this board channel belongs to a group.
Editing the name changes the group-channel alias and syncs to the group
dashboard. The adjacent group/name button jumps back to that group channel.
Ungrouped board channels do not show a group jump button.

### Protection Policy panel
Shown only if the channel has both voltage and current measurement
capability. `Limit` is a text field in the board's `CurrentUnitExp`-derived
unit (`nA` on `jw_hvb`, `mA` on `jw_lvb`; **Enter** to commit). `Mode` and
`Action` are cyclers: click, Space, or ←/→ steps through the options, and
**unlike Working Mode in `[Setting]` (or fixed-voltage `Startup`), these do not
auto-commit** — press **Enter** after cycling to actually write the change.
`[ClrActive]` / `[ClrHist]` clear the active fault block / fault history
directly, independent of the Monitor tab's mode-dependent Clear button.

### Recovery Policy panel
`Policy` cycles through `ManualLatch` / `AutoRetry` / `AutoDerate` /
`NeverRetry` (same commit-on-Enter rule as Mode/Action above). `Max`, `Win`,
`Delay`, `Derate`, `Band` are text fields, each committed independently on
Enter. See [`operating-mode-guide.md`](operating-mode-guide.md) §4 for what
each field controls — the UI here is a direct mirror of that model, with no
extra behavior of its own.

### Setting panel
`[Save]` / `[Load]` / `[Factory]` — per-channel operational config persistence
(`CH_PARAM_ACTION = SAVE | LOAD | FACTORY_RESET`, **this channel only**):
- `[Save]` persists this channel's `vc/chN/cfg` to NVS (never touches `vc/chN/cal`).
- `[Load]` reloads this channel's `vc/chN/cfg` and `vc/chN/cal` from NVS.
- `[Factory]` resets only this channel's RAM operational config to defaults and reloads its saved `vc/chN/cal` (**preserves calibration in NVS**).

---

## 7. System Config popup

Opened via **[Setting]** on the status bar (bottom-right):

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

| Control | Effect |
|---|---|
| Working Mode | `[Normal ▾]` / `[Automatic ▾]` — **auto-commits immediately on change**. See [`operating-mode-guide.md`](operating-mode-guide.md) |
| Startup Policy | `Load NVS Config` or `Factory Default` (press **Enter** to commit) — what the board loads on the *next* boot |
| `[Save]` | Sends `SYS_PARAM_ACTION = SAVE`: persists **system config (`vc/sys`) only** (operating mode & startup policy) to NVS. **Does NOT save per-channel `vc/chN/cfg`** — use each channel's `[Save]` button (§5/§6) for channel op-configs! |
| `[Load]` | Sends `SYS_PARAM_ACTION = LOAD`: reloads `vc/sys` (and next-boot `mb/cfg`) from NVS |
| `[Factory]` | **CAUTION:** Sends `SYS_PARAM_ACTION = FACTORY_RESET`, which calls `erase_all()` in firmware and **wipes ALL NVS keys — including every channel's `vc/chN/cal` factory calibration coefficients**! Use per-channel `[Factory]` (§6) instead if you only want to reset channel op-config |
| Slave Address / Baud Rate + `[ Save Modbus ]` | Writes new Modbus comm settings (`boot_cfg`, persisted immediately to `"mb/cfg"` in NVS). **Takes effect only after a reset** — reconnect at the new address/baud afterward |
| `[ Reset ]` | Sends a software reset (`SYS_PARAM_ACTION = 255`) and disconnects. Reconnect manually once the board has rebooted |
| `[ Close ]` / Esc | Closes the popup without further action |

---

## 8. Status bar

| Element | Meaning |
|---|---|
| Message | Result of the last write, colored green (`OK: ...`) or red (`Error: ...`) |
| `FW:` / `Proto:` | Firmware version and protocol version, shown on board dashboards only when connected |
| Connection string | `<port> @<baud> #<slave>`, `Connecting...`, or `offline`, shown on board dashboards |
| `[Setting]` | Opens the System Config popup (§7), shown on board dashboards |

Group dashboards have the same message area but no firmware/protocol or board
connection string because a group may contain channels from multiple boards.

---

## 9. Topology mechanism

Topology is the hardware-facing configuration. It answers: which serial buses
exist, which boards sit on each bus, and what nickname identifies each board.

| Concept | Meaning |
|---|---|
| Bus | One serial port plus baud rate. Boards on the same bus share one serialized Modbus transaction path. |
| Board | One Modbus slave on a bus, identified in the UI by a user-defined nickname. |
| Channel | One firmware-reported channel index on a board, displayed as `CHn` in board view. |

The normal configuration sequence is topology first, groups second:

1. Use `Single Board` for quick one-board work, or `Multi-Board Topology` for a saved topology.
2. In the topology wizard, define buses and boards before defining groups.
3. Connect the boards. Channel tabs appear only after a board connects and reports its channel count.
4. Use the group wizard to build operator-facing channel groups from those board channels.

Single-board mode and multi-board mode use the same topology runtime. The
difference is only persistence and UI: single-board mode writes a small
`last_single.toml`; multi-board mode uses the topology file.

---

## 10. Group mechanism

Groups are operator-facing channel views over the topology. A group does not
create another hardware channel and does not poll independently; each group row
points back to one underlying board channel.

The group dashboard monitor table uses the group channel name as its first
column. The final `Go` column is labeled with the hardware identity
`board_nickname/CHn`; clicking it jumps to the matching board channel tab.
Editing the group channel name in the group dashboard syncs back to the board
channel tab. Editing it from the board channel tab syncs back to the group
dashboard.

The group wizard's Add Channel dialog is organized as a two-level picker:
board, then channel. Channels already assigned to any group are hidden until
they are removed from their current group.

---

## 11. Naming rules

| Name | Scope | Rule |
|---|---|---|
| Board nickname | Whole topology | Required for practical use; must be unique. |
| Board channel ID | Whole topology | `board_nickname/CHn`, where `CHn` is the firmware channel index. |
| Group name | Whole topology | Required; must be unique. |
| Group channel name | One group | Must be unique inside that group. The same text may be reused in another group. |
| Group channel ID | Whole topology | `group_name/name`; globally unique because group names are unique and names are unique within each group. |

Additional rules:

- A group channel always references an existing board channel.
- A board channel may be ungrouped.
- A board channel may belong to at most one group.
- The default group channel name is `CHn` when the user has not customized it.
- Duplicate group-channel names in the same group are rejected with an error
  message and no rename/add action is applied.

---

## 12. Topology config file format

Default paths:

| File | Purpose |
|---|---|
| `~/.psb_demo_app/topology.toml` | Default multi-board topology. |
| `~/.psb_demo_app/last_single.toml` | Last single-board quick-connect settings. |
| `~/.psb_demo_app/preferences.toml` | App runtime preferences such as timeout and poll interval. |
| `/etc/psb/topology.toml` | Recommended installed topology path for `psb-svc` systemd deployments. It uses the same file format as the TUI topology. |

Example topology:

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

Format rules:

| Field | Rule |
|---|---|
| `[[bus]]` | Required top-level array. A topology file without any bus entries is ignored. |
| `bus.name` | Optional; defaults to `bus1`, `bus2`, ... by file order when missing. |
| `bus.port` | Serial device path. Missing/empty can be saved, but the bus cannot connect usefully until a real port is selected. |
| `bus.baud_rate` | Optional; defaults to `115200`. |
| `[[bus.board]]` | Nested under a bus. Each entry defines one Modbus slave. |
| `board.nickname` | Board UI name and stable reference used by groups. Keep it unique across the whole topology. |
| `board.slave_id` | Optional; defaults to `1`. |
| `board.channel_aliases` | Legacy/display alias array indexed by board channel. Group channel names are stored under `[[group.channel]]` instead. |
| `[[group]]` | Optional top-level array. Topologies without groups are valid. |
| `group.name` | Group UI name. Keep it unique across the whole topology. |
| `[[group.channel]]` | Nested under a group. Each entry references one board channel. |
| `group.channel.board` | Must match a board nickname. |
| `group.channel.channel` | Zero-based board channel index from firmware. |
| `group.channel.alias` | Operator-facing name in that group. Missing or empty aliases load as `CHn` and are written explicitly on the next save. |

Malformed TOML, missing files, or files without a `[[bus]]` array fail to load.
Use the topology and group wizards when possible; they apply the uniqueness and
membership checks before writing the file.

### Using a TUI topology with `psb-svc`

`psb-svc`, `psb-desktop`, `psb-tui`, and `psb-factory` (`psb-factory cli`) share
the same topology model and TOML parser from `Psb::Core` (`host/libs/psb_core/`).
The only intentional difference is the default path: interactive desktop/TUI apps
write user-owned files under `~/.config/psb/` (with legacy `~/.psb_demo_app/`
fallback on Linux, `%APPDATA%\Jianwei\PSB\` on Windows), while `psb-svc`
defaults to `/etc/psb/topology.toml` for systemd-friendly ownership.

Recommended daemon workflow:

1. Create or edit the topology in the TUI.
2. Install the same topology content for the daemon:

   ```sh
   sudo install -m 0644 ~/.psb_demo_app/topology.toml /etc/psb/topology.toml
   ```

3. Keep `/etc/psb/psb-svc.toml` pointed at that file:

   ```toml
   topology_path = "/etc/psb/topology.toml"
   ```

4. Restart the daemon and verify:

   ```sh
   sudo systemctl restart psb-svc
   psbctl topology
   psbctl health
   ```

For bench testing, `psb-svc --topology <path>` can point directly at any TUI
topology file. For installed service use, prefer the `/etc/psb` copy so the
daemon does not depend on an interactive user's home directory.

---

## 13. Typical workflow

Bring channel 0 up to 500 V on a `jw_hvb` board, watch it, then take it back down:

1. Launch `psb-tui` → select `Single Board` → fill in port in Quick Connect → click `[ Connect ]` (auto-connects and scans channels).
2. Select the `Monitor` tab (or `CH0` for the full control/protection view).
3. Type `500.0` into `Vset (V)` for CH0, press **Enter**.
4. Click the `Status` button (`[ OFF ]` → enables). It shows `[ RAMP ]` while
   ramping, then `[  ON  ]` once `Vop` reaches `Vset`.
5. Watch `V (V)` / `I (<unit>)` update continuously.
6. If `Fault` shows a code: check the channel tab's Protection Policy panel
   for the mode, then use the matching Clear button (§5) once the
   underlying condition is resolved.
7. Click `Status` again to gracefully disable, or use `CH0`'s `[Disable]` /
   `[Kill]` for a graceful vs. immediate stop.

---

## 14. Relationship to other tools

| Tool | Binary | Purpose |
|---|---|---|
| Terminal TUI (this guide) | `psb-tui` | Interactive terminal monitoring/control & topology authoring (FTXUI) |
| Desktop Monitor GUI | `psb-desktop` | Zero-port standalone WebView monitor with SQLite history & charts — see [`psb-monitor-guide.md`](psb-monitor-guide.md) |
| Production Calibration Wizard | `psb-calib` | Guided FTXUI production calibration wizard, `JW_HVB_CAL_FIXTURE` prompts & A4 PDF certificates — see [`psb-calib-guide.md`](psb-calib-guide.md) |
| Factory CLI & REPL | `psb-factory` (`cli` / `repl`) | Scriptable one-shot CLI verbs & expert calibration REPL — see [`psb-factory-reference.md`](psb-factory-reference.md) |
| Central Service Stack | `psb-svc`, `psb-gateway`, `psbctl` | Headless RS-485 owner daemon, HTTP/SSE web gateway, and gRPC operator CLI |

Building or maintaining a client (this TUI, `psb-desktop`, or your own
`find_package(Psb)` integration)?
See [`client-architecture-and-pitfalls.md`](client-architecture-and-pitfalls.md)
for the threading/polling architecture and every non-obvious bug found
hardening it against real hardware.

---

## 15. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| Connect fails immediately | Wrong port, board not powered, or another process (e.g. `psb-factory`, `psb-svc`) already holds the serial port. Only one tool can hold the port at a time. |
| A field reverts after you type a new value | You navigated away or the field lost focus before pressing **Enter** — nothing was sent. Re-enter the value and press Enter. |
| Cycler shows a new value but nothing happened on the board | You cycled a Mode/Action/Policy/Startup Policy selector without pressing **Enter** — only Working Mode (in `[Setting]`) and fixed-voltage `En`/`Startup` cyclers auto-commit on change (see §6–§7). |
| Channel tabs disappear | The connection dropped. Reconnect; channel tabs reappear after a successful channel scan. |
| Single-board port/baud/slave do not match a previous multi-board setup | Single-board quick-connect and multi-board topology are deliberately stored in separate files: `last_single.toml` and `topology.toml`. |
| Changed slave address or baud but board stopped responding | Those changes only take effect after a reset (§7) — reconnect using the *new* settings once it reboots. |
