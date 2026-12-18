# Shell Command Reference — Jianwei Voltage-Control Board

## Overview

The firmware exposes up to four shell command trees via the Zephyr shell — over the UART console (`USART3`, `115200 8N1`) on `jw_hvb`, or over **Segger RTT** (`CONFIG_SHELL_BACKEND_RTT=y`) on boards without an accessible debug UART such as `jw_lvb`:

| Tree | Purpose | Config | Source |
|------|---------|--------|--------|
| `vc` | Voltage control domain | `CONFIG_VC_SHELL` | `lib/voltage_control/vc_shell.c` |
| `mb` | Modbus adapter config | `CONFIG_MODBUS_ADAPTER_SHELL` | `lib/modbus_adapter/modbus_adapter_shell.c` |
| `ss` | System status | `CONFIG_SYS_STATUS_SHELL` | `lib/sys_status/sys_status_shell.c` |
| `env` | External environment monitor (`jw_hvb@B` BME280) | `CONFIG_ENV_MONITOR_SHELL` | `lib/env_monitor/env_monitor_shell.c` |

---

## `vc` — Voltage Control

### `vc status`

Show a one-liner for the system and each channel.

```
uart:~$ vc status
SYS: mode=NORMAL channels=2 active=0x0003 fault=none
CH0: V=0 I=0 target=5000 fault=none
CH1: V=0 I=0 target=0 fault=none
```

### `vc mode <normal|auto>`

Set the operating mode. Calibration mode is entered exclusively via `vc cal unlock` (not via `vc mode`).

```
vc mode normal
vc mode auto
```

### `vc param <save|load|reset>`

Apply param action to both the system (`vc/sys`) and every channel (`vc/chN/cfg`) sequentially via Zephyr Settings NVS.

```
vc param save       # persist vc/sys and all vc/chN/cfg to NVS (never writes vc/chN/cal)
vc param load       # reload vc/sys and all vc/chN/cfg + vc/chN/cal from NVS
vc param reset      # system + channel factory reset (WARNING: wipes vc/chN/cal!)
```

> [!WARNING]
> `vc param reset` (and `vc sys param reset`) triggers `VC_PARAM_ACTION_FACTORY_RESET` at system scope, which calls `erase_all()` and **permanently deletes all `vc/chN/cal` factory calibration coefficients** alongside `vc/sys` and `vc/chN/cfg`. To reset only a channel's operational config while preserving its calibration, use `vc ch <n> param reset`.

### `vc watch [<ch>] [<interval_ms>]`

Live monitoring loop. Press any key to stop.

```
vc watch            # monitor all channels, default interval
vc watch 0          # monitor channel 0
vc watch 0 200      # channel 0, 200ms interval
```

### `vc sys status`

Detailed system snapshot.

```
uart:~$ vc sys status
Protocol:    3.4
Variant:     1
Caps:        0x000f
Channels:    2
Active:      0x0003
Mode:        NORMAL
Status:      0x0000
Fault:       none
```

### `vc sys config`

Show system configuration.

```
uart:~$ vc sys config
System Configuration
  mode:           NORMAL
  startup_policy: 0
```

### `vc sys param <save|load|reset>`

System-scope param action (`REG_VC_GLOBAL_FIELD_PARAM_ACTION`).

```
vc sys param save   # save vc/sys ONLY (does NOT save vc/chN/cfg)
vc sys param load   # reload vc/sys from NVS
vc sys param reset  # WARNING: erases vc/sys, ALL vc/chN/cfg, AND ALL vc/chN/cal!
```

### `vc sys set <field> <value>`

Set a system config field. Available fields: `mode`, `startup_policy`.

```
vc sys set mode           0       # set to NORMAL mode
vc sys set startup_policy 0       # 0=load from NVS, 1=factory reset
```

### `vc ch <n> status`

Detailed channel snapshot.

```
uart:~$ vc ch 0 status
Channel 0 Status
  caps:         [O,R,V,I]
  enabled:      yes
  target:       5000
  voltage:      4998
  current:      120
  status_bits:  0x0003
  fault:        none
  fault_hist:   none
```

### `vc ch <n> config`

Show channel configuration (fields displayed adapt to the channel's capability flags).

```
uart:~$ vc ch 0 config
Channel 0 Configuration
  target:       5000
  ramp_up:      step=150 interval=1
  ramp_down:    step=150 interval=1
  recovery:     MANUAL
  retry:        delay=0 max=0 window=0
  safe_band:    10%
  protection:   mode=OFF action=IMMEDIATE limit=10000
  derate_step:  0
```

On fixed-voltage channels without `CH_CAP_RAW_OUTPUT_DRIVE` (e.g. `jw_lvb`), `target` / `ramp_up` / `ramp_down` / `derate_step` are replaced by `startup: on|off` (or `startup: locked-on` when `CH_CAP_OUTPUT_ENABLE` is absent, such as `jw_lvb` CH0).

### `vc ch <n> enable`

Enable channel output (rejected while active fault blocks).

```
vc ch 0 enable
```

### `vc ch <n> disable [imd|frc]`

Disable channel output. **Defaults to graceful disable** (`VC_OUTPUT_ACTION_DISABLE_GRACEFUL` — ramps down to `0 V`, then turns `HV_EN` off). Pass `imd` for immediate disable (`VC_OUTPUT_ACTION_DISABLE_IMMEDIATE` — sets DAC to `0` immediately while keeping `HV_EN` asserted) or `frc` for force disable (`VC_OUTPUT_ACTION_DISABLE_FORCE` — sets DAC to `0` and turns `HV_EN` off immediately).

```
vc ch 0 disable           # graceful ramp-down to 0 V (default)
vc ch 0 disable imd       # immediate DAC=0 (HV_EN stays on)
vc ch 0 disable frc       # force DAC=0 and HV_EN off immediately
```

### `vc ch <n> target <voltage>`

Set the configured target voltage in **`×100 mV` (`0.1 V/LSB`)** units (DAC channels only).

```
vc ch 0 target 5000       # set target to 500.0 V
vc ch 0 target 0          # set target to 0.0 V
```

### `vc ch <n> fault <clear|clear-history>`

Clear active fault block or fault history.

```
vc ch 0 fault clear
vc ch 0 fault clear-history
```

### `vc ch <n> param <save|load|reset>`

Channel-only param action (`vc/chN/cfg`). `reset` restores only this channel's RAM operational config to defaults and reloads `vc/chN/cal` from NVS (preserving factory calibration).

```
vc ch 0 param save
vc ch 0 param load
vc ch 0 param reset
```

### `vc ch <n> set <field> <value>`

Set a channel config field. Available fields:

| Shell Field | Description | Unit |
|-------------|-------------|------|
| `target` | Configured target voltage (`RAW_OUTPUT_DRIVE` only) | ×100 mV (`0.1 V/LSB`) |
| `startup` | Startup / Automatic-mode desired state (`!RAW_OUTPUT_DRIVE + OUTPUT_ENABLE` only) | `0`=off, `1`=on |
| `ramp_up_step` | Ramp-up step size | ×100 mV/interval |
| `ramp_up_int` | Ramp-up interval | seconds (`1 s/LSB`) |
| `ramp_dn_step` | Ramp-down step size | ×100 mV/interval |
| `ramp_dn_int` | Ramp-down interval | seconds (`1 s/LSB`) |
| `recovery` | Recovery policy mode | enum (0–3) |
| `retry_delay` | Delay between retry attempts | seconds |
| `retry_max` | Max retry attempts (`≤ CONFIG_VC_MAX_RETRY_HISTORY`, default 8) | count |
| `retry_window` | Retry count sliding window | seconds |
| `safe_band` | Current safe band for clear | percent |
| `prot_mode` | Current protection mode | enum (0–2) |
| `prot_action` | Protection output action | enum (0, 2–4) |
| `i_limit` | Current limit threshold | `10^CURRENT_UNIT_EXP A/LSB` (`0.1 nA` on `jw_hvb`, `1 mA` on `jw_lvb`) |
| `derate_step` | Auto-derate step size | ×100 mV (`0.1 V/LSB`) |

```
vc ch 0 set target       5000   # 500.0 V (DAC channels)
vc ch 1 set startup      1      # 1=on at boot/Auto (fixed-voltage switchable channels)
vc ch 0 set ramp_up_step 150    # 15.0 V per interval
vc ch 0 set ramp_up_int  1      # 1 second per step
vc ch 0 set ramp_dn_step 150    # 15.0 V per interval
vc ch 0 set ramp_dn_int  1      # 1 second per step
vc ch 0 set recovery     0      # 0=Manual, 1=Retry, 2=Derate, 3=Never
vc ch 0 set retry_delay  5      # seconds
vc ch 0 set retry_max    3
vc ch 0 set retry_window 60     # seconds
vc ch 0 set safe_band    10     # percent
vc ch 0 set prot_mode    2      # 0=Off, 1=Flag, 2=Apply
vc ch 0 set prot_action  3      # 0=None, 2=Graceful, 3=Immediate, 4=Force
vc ch 0 set i_limit      10000  # 10^CURRENT_UNIT_EXP A/LSB (1000 nA on jw_hvb)
vc ch 0 set derate_step  500    # 50.0 V per derate
```

---

## `vc cal` — Calibration Commands

> **Syntax rule:** Global session commands take no channel (`vc cal <unlock|exit|status|watch>`), whereas **every per-channel calibration command places `<ch>` BEFORE `<subcmd>`**: `vc cal <ch> <output|dac|sample|commit|config|set> ...`.

### `vc cal unlock`

Two-step calibration unlock (`0xCA1B` → `0xA11B`) followed immediately by mode transition into calibration mode. Prints a session guide on success. The unlock flag self-clears once calibration mode is active.

```
vc cal unlock
```

Example output:
```
Calibration session started.
  vc cal status              -- session overview
  vc cal <ch> output on      -- enable output
  vc cal <ch> dac <code>     -- set raw DAC code
  vc cal <ch> sample         -- read raw ADC (blocking)
  vc cal <ch> set <fld> <v>  -- adjust cal coefficients
  vc cal <ch> commit         -- save to NVS
  vc cal exit                -- end session
```

### `vc cal exit`

Exit calibration mode, returning to the previous operating mode.

```
vc cal exit
```

### `vc cal <ch> output <on|off>`

Enable/disable calibration output on channel `<ch>` (`RAW_OUTPUT_DRIVE` channels only). Only one channel board-wide may have calibration output active (or a non-zero DAC code) at a time.

```
vc cal 0 output on
vc cal 0 output off
```

### `vc cal <ch> dac <code>`

Write raw 16-bit DAC code (`0–65535`). Non-zero codes require `vc cal <ch> output on` and `code <= CONFIG_VC_CAL_MAX_RAW_DAC` (build-time ceiling, default `65535`).

```
vc cal 0 dac 32767
vc cal 0 dac 0
```

### `vc cal <ch> sample`

Trigger an ADC sample capture (blocking up to `CONFIG_VC_CAL_SAMPLE_TIMEOUT_MS`, default `1000 ms`, for a fresh reading). Prints `dac=`, `raw_v=`, and `raw_i=` values (for capabilities supported by `<ch>`) directly in the shell. Raw ADC values are also exposed via Modbus input registers `CH_RAW_ADC_VOLTAGE` (offsets 12–13) and `CH_RAW_ADC_CURRENT` (offsets 14–15) in all operating modes (subject to channel measurement capabilities).

```
vc cal 0 sample
```

Example output:
```
  dac=1000 (0x03e8)
  raw_v=1023 (0x000003ff)
  raw_i=0 (0x00000000)
hint: vc cal 0 set <field> <val>  or  vc cal 0 commit
```

### `vc cal <ch> config`

Show calibration coefficients (`k`, `exp`, `b`) for the axes supported by channel `<ch>`.

```
uart:~$ vc cal 0 config
Channel 0 Calibration Config
  out_cal:  k=32768 exp=-4 b=0
  v_cal:    k=2387 exp=-6 b=0
  i_cal:    k=14901 exp=-6 b=0
```

### `vc cal <ch> set <field> <value>`

Set a calibration coefficient field in RAM. Writable only in Calibration mode (persist to NVS afterward with `vc cal <ch> commit`). Available fields:

| Shell Field | Description | Formula |
|-------------|-------------|---------|
| `out_cal_k` | DAC gain mantissa (`1–65535`) | DAC = target × k × 10^exp + b |
| `out_cal_k_exp` | DAC gain decimal exponent (default `-4`, valid `-9..4`) | |
| `out_cal_b` | DAC offset (raw DAC counts) | |
| `v_cal_k` | Voltage measurement gain mantissa (`1–65535`) | Measured = raw_adc × k × 10^exp + b |
| `v_cal_k_exp` | Voltage measurement decimal exponent (default `-6`, valid `-9..4`) | |
| `v_cal_b` | Voltage measurement offset (`×100 mV`) | |
| `i_cal_k` | Current measurement gain mantissa (`1–65535`) | Measured = raw_adc × k × 10^exp + b |
| `i_cal_k_exp` | Current measurement decimal exponent (`jw_hvb` `-6`, `jw_lvb` `-3`, valid `-9..4`) | |
| `i_cal_b` | Current measurement offset (`10^CURRENT_UNIT_EXP A/LSB`) | |

Gain is a decimal floating-point value (`k × 10^exp`), not a fixed divisor —
each axis's default exponent reproduces the pre-v3.1 fixed-divisor formula
exactly (`-4` ⟺ `÷10000`, `-6` ⟺ `÷1000000`); adjust `*_k_exp` only when
calibrating a board whose gain doesn't fit `uint16_t` at the default exponent.
See `docs/guide/channel-capability-model.md`.

```
vc cal 0 set out_cal_k 32768
vc cal 0 set out_cal_k_exp -4
vc cal 0 set out_cal_b 0
vc cal 0 set v_cal_k   2387
vc cal 0 set v_cal_k_exp -6
vc cal 0 set v_cal_b   0
vc cal 0 set i_cal_k   14901
vc cal 0 set i_cal_k_exp -6
vc cal 0 set i_cal_b   0
```

### `vc cal status`

Show the current calibration session state for all channels: active mode, remaining watchdog timeout, per-channel output enabled flag, raw DAC readback, and raw ADC values.

```
uart:~$ vc cal status
Cal status  mode=CAL  timeout_in=295s
  CH0: out=ON dac=1000 (0x03e8) raw_v=1023 (0x000003ff) raw_i=0 (0x00000000)
  CH1: out=OFF dac=0 (0x0000) raw_v=0 (0x00000000) raw_i=0 (0x00000000)
```

### `vc cal watch [<ch>] [<interval_ms>]`

Continuous raw DAC/ADC monitor. Default interval is 1000 ms (minimum 100 ms). Prints one line per channel per tick. Press any key to stop. *(Read-only: does not reset the 300s calibration inactivity watchdog.)*

```
vc cal watch            # watch all channels, 1s interval
vc cal watch 0          # watch channel 0, 1s interval
vc cal watch 0 500      # watch channel 0, 500ms interval
```

### `vc cal <ch> commit`

Persist channel `<ch>`'s calibration coefficients to NVS (`vc/chN/cal`). Rejected if calibration output is enabled, DAC code is non-zero, or a hard safety fault is active.

```
vc cal 0 commit
```

---

## `mb` — Modbus Adapter

### `mb status`

Show both the active (live server) and next-boot (persisted `"mb/cfg"`) Modbus adapter configurations, appending ` — restart required` when they differ.

```
uart:~$ mb status
Modbus Adapter
  active:    slave=1 baud=0 (115200 Hz)
  next boot: slave=1 baud=0 (115200 Hz)
```

### `mb set slave <1-247>`

Set Active Modbus slave address. Applied immediately — Modbus server restarts with new address. Volatile until `mb save`. Shell console (separate UART or RTT) is unaffected.

```
mb set slave 10
```

### `mb set baud <0-3>`

Set Active baud rate code: `0` = 115200, `1` = 9600, `2` = 19200, `3` = 38400. Applied immediately to the live server; volatile until `mb save`.

```
mb set baud 0     # 115200
mb set baud 1     # 9600
mb set baud 2     # 19200
mb set baud 3     # 38400
```

### `mb save`

Persist current active adapter config to NVS (`"mb/cfg"`).

```
mb save
```

### `mb load`

Reload adapter config from NVS and apply immediately to the live server.

```
mb load
```

### `mb factory`

Reset adapter config to Kconfig build-time defaults, writing defaults to `"mb/cfg"` in NVS and applying immediately to the live server.

```
mb factory
```

---

## `ss` — System Status

### `ss`

Display uptime, firmware SemVer (`major.minor.patch`), and — when `CONFIG_SYS_STATUS=y` (e.g. `jw_hvb`) — board temperature and humidity (`temp:`/`humid:` are omitted when `CONFIG_SYS_STATUS=n`, such as on `jw_lvb`).

```
uart:~$ ss
uptime:  3600 s
temp:    25.5 C
humid:   45.0 %RH
fw:      0.93.0
```

### `ss reset`

Perform a delayed software reset of the system (requires `CONFIG_SYS_RESET=y`).

```
ss reset
```

---

## `env` — External Environment Monitor

Available on boards with `CONFIG_ENV_MONITOR=y` and `CONFIG_ENV_MONITOR_SHELL=y` (e.g. `jw_hvb@B` external BME280 on `J7` / `I2C3`).

### `env status`

Display decoded `EXT_ENV_STATUS` flags (`PRESENT`, `VALID`, `STALE`, `FAULT`, `PAUSED`, or `ABSENT`), external temperature (`°C`), humidity (`%RH`), pressure (`hPa`), and current poll interval (`s`).

```
uart:~$ env status
status:   0x0003 [PRESENT VALID ]
temp:     23.4 C
humid:    42.1 %RH
pressure: 1013.2 hPa
interval: 5 s
```

### `env interval [0..3600]`

Read or update `EXT_ENV_POLL_INTERVAL` (`0` = paused, `1..3600` seconds active).

```
env interval       # show current poll interval
env interval 10    # poll every 10 s
env interval 0     # pause polling (sets PAUSED flag)
```

---

## Enum Reference

### Operating Mode
| Shell (`vc mode`) | Numeric (`vc sys set mode`) | Name |
|-------------------|-----------------------------|------|
| `normal` | 0 | Normal |
| `auto` | 1 | Automatic |
| *(use `vc cal unlock`)* | 2 *(requires prior unlock)* | Calibration |

### Recovery Policy Mode (`recovery`)
| Shell | Value | Name |
|-------|-------|------|
| `0` | 0 | Manual Latch |
| `1` | 1 | Auto Retry |
| `2` | 2 | Auto Derate + Retry |
| `3` | 3 | Never Retry |

### Protection Mode (`prot_mode`)
| Shell | Value | Name |
|-------|-------|------|
| `0` | 0 | Disabled |
| `1` | 1 | Flag Only |
| `2` | 2 | Apply Output Action |

### Protection Output Action (`prot_action`)
| Shell | Value | Name |
|-------|-------|------|
| `0` | 0 | None |
| `2` | 2 | Disable Graceful |
| `3` | 3 | Disable Immediate |
| `4` | 4 | Disable Force (`Force Output Zero`) |

### Baud Rate Code
| Shell | Value | Rate |
|-------|-------|------|
| `0` | 0 | 115200 |
| `1` | 1 | 9600 |
| `2` | 2 | 19200 |
| `3` | 3 | 38400 |

### System Config Fields
| Shell Field | Value | Description |
|-------------|-------|-------------|
| `mode` | 0/1/2 | Operating mode (`2` requires prior calibration unlock) |
| `startup_policy` | 0/1 | 0=load op-config from NVS, 1=factory reset op-config |

## Fault Bitmask Display

Faults shown as comma-separated abbreviations:

| Letter | Fault | Bit |
|--------|-------|-----|
| `I` | Current | 0x0002 |
| `MEAS` | Measurement | 0x0004 |
| `HW` | Hardware | 0x0008 |
| `LOCK` | Interlock | 0x0010 |
| `RETRY` | Retry Exhausted | 0x0020 |
| `CFG` | Config Invalid | 0x0040 |
| `STALE` | Measurement Stale | 0x0080 |

## Capability Display

Capabilities shown as comma-separated letters:

| Letter | Bit | Capability |
|--------|-----|------------|
| `O` | 0x0001 | Output Enable |
| `R` | 0x0002 | Raw Output Drive (DAC) |
| `V` | 0x0004 | Voltage Measurement (ADC) |
| `I` | 0x0008 | Current Measurement (ADC) |
| `H` | 0x0010 | Hardware Status |

## Safety Notes

- `vc cal unlock` performs the two-step unlock and mode entry in one step; `vc mode cal` is rejected. A **300s inactivity watchdog** (`CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`) auto-exits calibration mode if no calibration write command is issued.
- `vc cal <ch> output on` allows only one channel board-wide at a time; cross-channel exclusivity is enforced by `vc_controller`.
- `vc cal <ch> dac` with a non-zero code requires `vc cal <ch> output on` and `code <= CONFIG_VC_CAL_MAX_RAW_DAC`.
- `vc cal <ch> commit` is rejected while calibration output is enabled or the DAC code is non-zero.
- `vc param reset` and `vc sys param reset` erase **all** `vc/*` NVS keys including `vc/chN/cal` factory calibration; use `vc ch <n> param reset` for non-destructive per-channel op-config reset.
- `vc mode auto` (`Normal → Automatic`) is rejected if any channel on the board has an active fault; `vc mode normal` (`Automatic → Normal`) is always permitted.
- `vc ch <n> enable` is rejected while an active fault block is present.
- Hard safety faults (`HW` / `LOCK`) block any non-zero calibration output.
- `mb set slave/baud` restarts the live Modbus server immediately; any connected Modbus clients must reconnect (volatile until `mb save`).
- Modbus config persistence (`mb/cfg`) is separate from VC domain config (`vc/sys`, `vc/chN/cfg`, `vc/chN/cal`).
