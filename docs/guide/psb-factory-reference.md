# Expert Calibration CLI/REPL (`psb-factory`) & Automation Scripts Reference

*(中文版本: [zh/psb-factory-reference.zh.md](zh/psb-factory-reference.zh.md))*

Technical reference for R&D, hardware bring-up, and CI/test automation engineers using **`psb-factory`** (`repl` and `cli` subcommands) and the scripted calibration automation under `tools/factory/`.

> **Choosing the Right Calibration Tool:**
> | Tool | Audience | Purpose | Guide |
> | --- | --- | --- | --- |
> | **`psb-calib`** (`psb-calib.exe`) | Batch factory operators & QC | Full-screen FTXUI guided wizard + fixture prompts + closed-loop self-test + single-page A4 PDF certificate | [`psb-calib-guide.md`](psb-calib-guide.md) |
> | **`psb-factory`** (`host/factory/`) | R&D & bring-up engineers | Low-level Cisco-style `repl` + scriptable one-shot `cli` verbs (`Psb::Core` + `Psb::Calibration`) | **This reference** |
> | **`psb-calib --headless`** (`host/factory/psb_calib/`) | Automation & CI engineers | Single-source headless CLI (`Psb::Calibration`) for scripted `jw_hvb` / `jw_lvb` calibration + A4 PDF/JSON/ledger | **This reference (§5)** |
> | **`tools/factory/*.py`** | Legacy scripts | Thin compatibility wrappers delegating to `psb-calib --headless` | **This reference (§5)** |
>
> *Theory, math derivations, and `LO → GND1` / `HDM3065` circuit physics live in [`calibration-theory.md`](calibration-theory.md).*

---

## 1. Building & Launching `psb-factory`

Built automatically on every host preset (`BUILD_FACTORY=ON`, including headless `linux-service-only`):

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-factory -j

# Enter interactive calibration REPL:
host/bin/psb-factory -p /dev/ttyACM2 -b 115200 -i 1
# or explicitly:
host/bin/psb-factory repl -p /dev/ttyACM2

# Run one-shot CLI verbs (used by board_test.sh / dac_sweep_test.sh):
host/bin/psb-factory ports
host/bin/psb-factory -p /dev/ttyACM2 info
host/bin/psb-factory -p /dev/ttyACM2 status
host/bin/psb-factory cli -p /dev/ttyACM2 measure 0
```

> **Note:** Legacy underscore aliases (`psb_factory_tui`, `psb_demo_cli`, `psb_demo_tui`) have been retired. Use `psb-factory` (`repl` / `cli`) and `psb-tui` directly.

In `repl` mode, the RS-485 connection is opened once at startup; there is no in-session `connect`/`disconnect` command (`exit` or `quit` leaves the REPL cleanly).

---

## 2. `psb-factory repl` Command Reference

### Root-Level Commands (Any Operating Mode)

| Command | Effect |
| --- | --- |
| `info` | Protocol / firmware / variant / hardware revision / mode / uptime summary |
| `ch <n>` | Select active channel (shared across per-channel & `cal` commands) |
| `target <V>` | Set configured target voltage (`CH_CAP_RAW_OUTPUT_DRIVE` DAC channels only) |
| `enable-cfg <0\|1>` | Set startup / Automatic desired output state (`CFG_OUTPUT_ENABLED`, switchable channels e.g. `jw_lvb` CH1–CH9) |
| `output on\|off\|immed\|zero` | Enable / graceful disable / immediate disable (`ForceOutputZero` rejected in host context; use `off`/`immed`) |
| `fault clear\|clear-history` | Clear active fault block / clear fault history |
| `measure` | Read `Vmeas`, `Imeas`, target, and status bits on active channel |
| `sys status` | Operating mode + per-channel one-line overview |
| `sys mode normal\|auto` | Switch operating mode |
| `sys save` / `sys load` | Save/load `vc/sys` only (never persists `vc/chN/cal`) |
| `sys factory-reset` | **DANGER:** Calls `erase_all()`, **wiping ALL NVS keys including every channel's calibration coefficients** |
| `sys reset` | Software reset the board (`ParamAction::SoftwareReset`) and disconnect |

### Calibration Submenu (`cal ...`, Requires `cal unlock`)

| Command | Effect |
| --- | --- |
| `cal unlock` | Atomic two-step unlock (`0xCA1B` → `0x5AFE`) + enter Calibration Mode |
| `cal ch <n>` | Select active channel |
| `cal enable` / `cal disable` | Enable calibration output / stepped ramp-down to `0` & disable |
| `cal dac <code>` | Write raw DAC code (`0–65535`, capped by `CONFIG_VC_CAL_MAX_RAW_DAC`) |
| `cal sample` | Trigger synchronous sample (`CH_CAL_SAMPLE_CMD`), print `dac` / `adc_v` / `adc_i` |
| `cal read` | Read cached snapshot without sampling (read-only) |
| `cal sweep <min> <max> <step> [settle_ms]` | Step DAC range via `Psb::Calibration` and collect sample array (`dac_sweep_test.sh`) |
| `cal coeff out\|meas-v\|meas-i <k> <b> [<exp>]` | Write `k`, `b`, and optional `exp` (`-9..4`) to RAM |
| `cal coeff show` | Display active channel's `out` / `meas-v` / `meas-i` coefficients |
| `cal commit` | Persist active channel's coefficients (`vc/chN/cal`) to NVS (requires output OFF, `dac = 0`) |
| `cal status` | Print mode + all channels' cal state |
| `cal safe` | Stepped ramp-down & disable calibration output on all channels |
| `cal watch adc\|measure\|status\|all [interval]` | Read-only live monitor (does NOT reset the 300 s calibration watchdog) |
| `cal exit-cal` | Safe all channels, exit Calibration Mode, restore previous mode |

---

## 3. Manual Calibration & Post-Cal Verification Walkthrough

![Calibration session](assets/calibration-session-en.png)

```text
host/bin/psb-factory -p /dev/ttyACM2
factory> cal unlock
factory> cal ch 0
factory> cal enable
factory> cal dac 616
factory> cal sample        # record adc_v, adc_i alongside HDM3065 reading (HI->TP4, LO->GND1!)
... repeat at 30/50/70/90% ...
factory> cal disable
factory> cal coeff meas-v 2399 -2
# Disconnect DMM + load, re-run unloaded sweep against calibrated meas-v for out & i_cal_b:
factory> cal coeff out 32437 -4
factory> cal coeff meas-i 14901 -23
factory> cal coeff show
factory> cal commit
factory> cal exit-cal
```

Verify in Normal mode (also see [`calibration-verify-en.mmd`](assets/calibration-verify-en.mmd)):

![Post-calibration verification](assets/calibration-verify-en.png)

```text
factory> ch 0
factory> target 500.0
factory> output on
factory> measure
factory> output off
```

---

## 4. NVS Persistence Matrix

| Action / Command | Where Exposed | Scope | Effect on `vc/chN/cal` |
| --- | --- | --- | --- |
| **`cal commit`** | `psb-factory`, `psb-calib` | `vc/chN/cal` | **Sole NVS write path for calibration coefficients** |
| `sys save` | `psb-factory`, Modbus/TUI | `vc/sys` only | Never touches `vc/chN/cal` |
| `sys load` | `psb-factory`, Modbus/TUI | `vc/sys` + `mb/cfg` | Never touches `vc/chN/cal` |
| Channel `Save` | Modbus / `psb-tui` / `psb-factory cli` | `vc/chN/cfg` | Never touches `vc/chN/cal` |
| Channel `Load` | Modbus / `psb-tui` / `psb-factory cli` | `vc/chN/cfg` + `vc/chN/cal` | Reloads last committed `vc/chN/cal` from NVS |
| Channel `Factory Reset` | Modbus / `psb-tui` / `psb-factory cli` | One ch RAM op-config | Preserves committed `vc/chN/cal` in NVS |
| **`sys factory-reset`** | `psb-factory`, Modbus/TUI | Entire NVS partition | **WIPES ALL `vc/chN/cal` calibration coefficients!** |

Trial coefficients edited in Calibration Mode without `cal commit` remain active in RAM for the current boot cycle until reboot or Channel `Load`.

---

## 5. Headless Calibration CLI (`psb-calib --headless`) & Compatibility Wrappers

`psb-calib --headless` is the single canonical automated calibration engine (sharing `Psb::Calibration` directly with the interactive FTXUI wizard, emitting single-page A4 PDF + companion JSON + `batch_ledger.csv`). The legacy Python scripts under `tools/factory/` are thin stdlib-only compatibility wrappers delegating to `psb-calib --headless` (no duplicate `minimalmodbus`/SCPI/OLS logic):

```bash
# 1. Dry-run connectivity & 2000 V range check (LAN or USB):
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port /dev/ttyACM2 --dmm scpi://192.168.101.9:5025 --dry-run

# 2. Live 2-step instrumental calibration (supports --step1-countdown-s 8 and --barrier-cmd):
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port /dev/ttyACM2 --slave 1 --dmm usbtmc://auto \
  --verify-loads 0:1e9,1:2e9 --step1-countdown-s 8 --operator yong --sn jw_hvb_revB_01

# 3. Standalone Normal-mode current linearity verification (no DMM):
host/bin/psb-calib --verify-only --port /dev/ttyACM2 --verify-loads 0:1e9,1:2e9

# 4. Official jw_lvb 10-CH zero-offset calibration:
host/bin/psb-calib --headless --mode self --expect-board lvb --port /dev/ttyACM0

# 5. Fallback jw_hvb self-calibration (only when no 2000 V DMM is available!):
host/bin/psb-calib --headless --mode self --expect-board hvb --port /dev/ttyACM2 --dry-run
```

Deprecated Python wrappers (override binary location with `PSB_CALIB_BIN=/path/to/psb-calib`):
- `tools/factory/07_instrumental_cal/jw_hvb_cal.py` → `psb-calib --headless --mode instrumental --expect-board hvb`
- `tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py` → `psb-calib --headless --mode self --expect-board lvb` (clamps `--interval < 2.0` up to `2000 ms`)
- `tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py` → `psb-calib --headless --mode self --expect-board hvb`

Supported `--dmm` transports: `scpi://<ip>[:5025]`, `usb`, `usbtmc://auto` (`/dev/usbtmc*` on Linux, runtime `visa64.dll` / WinUSB on Windows), `usbtmc:///dev/usbtmc0`, `serial://<port>?baud=115200`, `manual`, and `none`.

> **Warning:** Fallback `jw_hvb` self-calibration must never be run *after* instrumental calibration, as it overwrites DMM-referenced `v_cal_*` with a DAC-referenced fit.

---

## 6. Expert REPL Troubleshooting

| Symptom | Cause & Fix |
| --- | --- |
| `Error: not connected` | Check `-p`/`-b`/`-i` flags and ensure no other tool (`psb-svc`, `psb-calib`) owns the port; relaunch. |
| `Error: no active channel` | Run `ch <n>` or `cal ch <n>` first. |
| `cal enable` fails | Another channel still has calibration output active — run `cal disable` on it or `cal safe`. |
| `cal commit` rejected | Calibration output still enabled or `dac != 0` — always run `cal disable` first. |
| Calibration Mode auto-exited | 300 s write-inactivity watchdog expired (read-only `cal watch`/`cal status` do not reset it) — run `cal unlock` again. |
| `cal dac <code>` capped | Exceeded firmware build's `CONFIG_VC_CAL_MAX_RAW_DAC` ceiling. |
