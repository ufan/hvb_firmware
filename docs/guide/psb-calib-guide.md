# Production Calibration Operator SOP — `psb-calib`

*(中文版本: [zh/psb-calib-guide.zh.md](zh/psb-calib-guide.zh.md))*

Standard operating procedure for factory operators and QC inspectors using **`psb-calib`** (`psb-calib.exe` on Windows) — the Tier 1 full-screen guided production calibration wizard for `jw_hvb` (high-voltage) and `jw_lvb` (low-voltage) boards.

> **Role Split Across Calibration Tools:**
> - **Production operators (`psb-calib`)**: Follow this guide — guided fixture prompts, automated sweeps, PASS/FAIL verdict, and single-page A4 PDF stamping. Zero manual algebra required.
> - **Principles, circuits & metrology**: [`calibration-theory.md`](calibration-theory.md)
> - **Expert CLI/REPL & Python scripts (`psb-factory` / `tools/factory/*.py`)**: [`psb-factory-reference.md`](psb-factory-reference.md)

---

## 1. Workstation Checklist

| Item | Requirement | Notes |
| --- | --- | --- |
| **Calibration Host Tool** | `psb-calib` (Linux) or `psb-calib.exe` (Windows) | Shipped with bundled SIL OFL `fonts/NotoSansSC-*.otf` in desktop release archives |
| **DUT Power & RS-485 Link** | 24 V bench supply + USB-to-RS-485 adapter | Default `115200 8N1`, Slave ID `1`; add Linux user to `dialout` group |
| **Dedicated HV Fixture** | `JW_HVB_CAL_FIXTURE` (see [`ref/jw_hvb/cal_fixture_design.md`](../../ref/jw_hvb/cal_fixture_design.md)) | Exposes shrouded 4 mm jacks `J_HI0`/`J_GND0`, `J_HI1`/`J_GND1`, and HV load plugs/switches `SW_LOAD0` (`1 GΩ`) / `SW_LOAD1` (`2 GΩ`) |
| **Reference DMM (`jw_hvb` only)** | **Hantek `HDM3065-2000V-50A`** + **`2000 V`-rated leads** | Plug red lead into **`2000 V DC` HI** jack (not `1000 V`) and black lead into **`LO`** |
| **Barcode Scanner (optional)** | USB HID keyboard-wedge scanner | Scans PCB SN directly into Screen 1 Board SN box |
| **A4 Printer & QC Stamp** | Monochrome or color A4 laser printer | Single-page A4 PDF (`合格 PASS` / `不合格 FAIL`) fits cleanly on 1 sheet for wet signature & stamp |

---

## 2. Critical Wiring & DMM Setup (`HDM3065-2000V-50A`)

### 2.1 High-Voltage Safety & Fixture Rules (`jw_hvb`)

1. **NEVER connect DMM `LO` to `TP6 (Vout-)` or digital `GND`.** Always plug the DMM black lead strictly into the fixture's isolated channel ground jack **`J_GND0`** (for CH0) or **`J_GND1`** (for CH1).
2. **Switch loads `SW_LOAD0` / `SW_LOAD1` start `OPEN` (`断开`)** during both calibration sweeps, and are closed **`ON` (`接入`)** ONLY when prompted during the final closed-loop self-test.
3. **Follow the `< 5 V` unplug prompt before Step 2:** When `psb-calib` prompts you to unplug the DMM leads, pull both plugs completely out of `J_HIn`/`J_GNDn` so `TP4` is truly open-circuit. `psb-calib` verifies `< 5 V` on the DMM before advancing.

### 2.2 Connecting the `HDM3065-2000V-50A` (LAN or USB)

Choose one of four DMM transport formats in Screen 1 (or pass `--dmm <uri>` on launch):

1. **LAN Ethernet (Recommended fixed bench):**
   - URI: `scpi://<dmm-ip>:5025` (for example `scpi://192.168.101.9:5025`).
2. **USB Port Auto-Discovery (`usb` / `usbtmc://auto`):**
   - Connect a USB-B cable from PC to the rear `USB Device` port of `HDM3065`.
   - **Linux (`/dev/usbtmc*`):** Uses the kernel `usbtmc` driver directly (zero `pyvisa` / `NI-VISA` needed). Allow non-root bench operators by installing a udev rule:
     ```sh
     echo 'SUBSYSTEM=="usbmisc", KERNEL=="usbtmc*", MODE="0666", GROUP="plugdev"' | \
       sudo tee /etc/udev/rules.d/99-hantek-usbtmc.rules
     sudo udevadm control --reload-rules && sudo udevadm trigger
     ```
   - **Windows (VISA or zero-VISA WinUSB):**
     - **Option 1 (Official VISA):** Install Hantek USB driver / Keysight IO Libraries / NI-VISA. `psb-calib.exe` dynamically loads `visa64.dll` at runtime (`USB?*::INSTR`) — no SDK installation required.
     - **Option 2 (Zero-VISA Standalone WinUSB):** Bind `WinUSB` to the `HDM3065` USB interface once via [Zadig](https://zadig.akeo.ie/). `psb-calib.exe` speaks USBTMC (IVI-6.2) directly through Windows inbox `winusb.dll` + `setupapi.dll`.
   - You can also target an explicit device with `usbtmc:///dev/usbtmc0`, `usbtmc://049f:605e`, or `usbtmc://USB0::...::INSTR`.
3. **USB-to-RS232 / Virtual COM:** `serial:///dev/ttyUSB1?baud=115200` (Linux) or `serial://COM4?baud=115200` (Windows).
4. **Manual Entry (`manual`):** Operator types the meter reading at each voltage plateau (useful when no data cable is attached).

---

## 3. Launching & First-Time Station Setup

```sh
# Linux (from unpacked desktop tarball or repo root):
./host/bin/psb-calib

# Optional read-only station connectivity probe (no HV energized):
./host/bin/psb-calib --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --probe
./host/bin/psb-calib --port /dev/ttyACM2 --slave 1 --dmm usb --probe

# Optional sample A4 PDF export check:
./host/bin/psb-calib --export-sample-pdf /tmp/sample_hvb.pdf --sample-board hvb
```

On Windows, double-click **`psb-calib.exe`** or launch from PowerShell (`.\psb-calib.exe --port COM3`).

Station settings (`port`, `baud`, `slave_id`, `dmm_uri`, `operator_id`, `reviewer_id`, `fixture_id`, silkscreen designators `J_HI0`/`J_GND0`/`SW_LOAD0`/`J_HI1`/`J_GND1`/`SW_LOAD1`, `report_dir`, and SN prefix/counter) are automatically persisted in `cal_station.toml` (`~/.config/psb/cal_station.toml` on Linux, `%APPDATA%\Jianwei\PSB\cal_station.toml` on Windows; override with `--station-config <path>`).

---

## 4. Step-by-Step Guided Workflow

```mermaid
flowchart TD
    S1["Screen 1: Scan Board SN + Auto-Probe DUT & DMM + Select Mode"]
    BR{"Board & Mode?"}
    H0_W["Screen 2 (CH0 Step 1): SW_LOAD0/1 OPEN; Plug HDM3065 -> J_HI0 & J_GND0"]
    H0_1["Automated CH0 meas-v Sweep + Safe Ramp-Down + Commit v_cal"]
    H0_U["Unplug HDM3065 (< 5 V Software Barrier)"]
    H0_2["Automated CH0 Step 2 Unloaded out + i_cal_b Sweep + Commit"]
    H1["Repeat Step 1 -> Unplug -> Step 2 on CH1 (J_HI1 & J_GND1)"]
    SL["Prompt: Close SW_LOAD0 (1 GOhm) & SW_LOAD1 (2 GOhm) ON"]
    HSC["Self-Cal Flow: Confirm DMM Unplugged & SW_LOAD OPEN -> Automated Sweep"]
    LSC["jw_lvb Flow: Confirm All 10 Outputs Unloaded -> Relay-ON i_cal_b Sweep"]
    CHK["Closed-Loop Self-Test: Soft Reboot -> NVS Readback -> Normal-Mode Verify -> <20 V Discharge"]
    S3{"Screen 3 Verdict"}
    PASS["合格 PASS Banner -> Print/Stamp Single-Page A4 PDF -> SW_LOAD Back OPEN -> Next Board"]
    FAIL["不合格 FAIL Banner -> Inspect Check Breakdown -> Retry Single Channel / Board or Export FAIL Report"]

    S1 --> BR
    BR -->|"jw_hvb 仪器校准 (Official)"| H0_W --> H0_1 --> H0_U --> H0_2 --> H1 --> SL --> CHK
    BR -->|"jw_hvb 自校准 (Fallback)"| HSC --> CHK
    BR -->|"jw_lvb 自校准 (Official 10-CH)"| LSC --> CHK
    CHK --> S3
    S3 -->|"All Gates OK"| PASS
    S3 -->|"Any Gate Failed / Aborted"| FAIL
```

### Screen 1 — Station & Board Entry (`工位配置与板卡接入`)

1. Verify **RS-485 Port**, **DMM Interface** (`LAN` / `USB` / `Serial` / `Manual`), **Operator**, **Fixture ID**, and **Report Dir** (loaded automatically from `cal_station.toml` after your first run).
2. Click **`[探测板卡与万用表]`** (or press Enter):
   - **DUT card** turns green showing board model (`jw_hvb rev B` or `jw_lvb`), firmware/protocol version, and onboard `SHT31` / `BME280` ambient readings.
   - **DMM card** turns green showing `*IDN?` (`Hantek, HDM3065_2000V_50A, ...`).
3. Scan or type **Board SN (`板卡序列号`)**.
4. Confirm calibration mode:
   - **`jw_hvb`**: Select **`仪器校准 (Instrumental)`** (factory standard). Select `自校准` only when no `2000 V` DMM is available.
   - **`jw_lvb`**: Automatically locked to **`自校准 (Self-Calibration)`** (10-channel relay-ON unloaded zero-offset calibration — official factory procedure, no DMM required).
5. Select **`[开始校准向导 ->]`**.

### Screen 2 — Fixture Prompts & Automated Sweep (`工装接线向导与校准`)

The top-half fixture diagram highlights **only the active jacks/switches** for the current step:

- When prompted **`CH0 Step 1`**: confirm `SW_LOAD0` and `SW_LOAD1` are **OPEN (`断开`)**, plug the red `2000 V HI` probe into **`J_HI0`** and black `LO` probe into **`J_GND0`**, then press Enter (**`[✓ 已按图完成接线，继续下一步]`**).
- During any red **`⚡ 高压输出运行中`** sweep, keep hands off the board/fixture. Press **`Esc`** at any time for an immediate **safe stepped reverse ramp-down to `0 V OFF`**.
- When prompted **`请拔出万用表探针`**: unplug both DMM leads from `J_HI0`/`J_GND0`, keep `SW_LOAD0`/`SW_LOAD1` **OPEN**, and press Enter. If the meter still detects `>= 5 V` (or remains attached to a residual charge), `psb-calib` blocks progression with a warning.
- Repeat for **`CH1`** (`J_HI1` / `J_GND1`).
- After calibration commits to NVS, **`jw_hvb` 仪器校准** prompts you to switch **`SW_LOAD0 (1 GΩ)`** and **`SW_LOAD1 (2 GΩ)`** to **`ON (接入)`** (DMM still unplugged!) and then executes the 4-stage closed-loop self-test automatically:
  1. Software reboot (`SYS_PARAM_ACTION = SoftwareReset`) and uptime reset check.
  2. Flash Bank 2 NVS bit-for-bit coefficient readback and `MEASUREMENT_STALE == 0`.
  3. Normal-mode voltage & load-current linearity verification (`600 / 1200 / 1800 V`, `±7%` on `1 GΩ` / `2 GΩ`).
  4. Output disabled and safe discharge check (`< 20 V`).

### Screen 3 — Verdict, PDF Stamping & Batch Loop (`自检判定与盖章留档`)

- **Green `✓ 合格 (PASS — 准予出厂盖章留档)`:**
  - `psb-calib` automatically writes:
    - Single-page A4 PDF: `<report_dir>/<SN>_<timestamp>.pdf`
    - Raw structured record: `<report_dir>/<SN>_<timestamp>.json`
    - Appended CSV row: `<report_dir>/batch_ledger.csv`
  - **Important before removing `jw_hvb`:** Return **`SW_LOAD0` and `SW_LOAD1` back to `OPEN (断开)`** as reminded by the yellow banner so the fixture is ready for the next board.
  - Print the single-page A4 PDF, sign **`校准员签字`**, hand to QC for **`复核员签字`** and **`质检专用章`**, and click **`[下一块板 (Next Board) ->]`** (auto-increments SN).
- **Red `✗ 不合格 (FAIL — 请按提示复测或转维修)`:**
  - Inspect the 4-gate breakdown and red failure reason box.
  - Use **`[重测 CH0]`**, **`[重测 CH1]`**, or **`[整板重测]`** for quick rework without losing the other channel's calibration, or keep the exported `FAIL` PDF certificate to attach to the board's rework tag.

---

## 5. Scripted / Headless CLI Mode (`psb-calib --headless`)

For automated test stations, CI pipelines, and single-channel rework without FTXUI, invoke `psb-calib --headless` directly (replaces the former standalone Python scripts; `jw_hvb_cal.py`, `jw_hvb_selfcal.py`, and `jw_lvb_calibrate.py` now delegate to this command):

```sh
# 1. Dry-run connectivity & 2000 V range check (zero writes, zero HV):
./host/bin/psb-calib --headless --port /dev/ttyACM2 --slave 1 \
  --dmm scpi://192.168.101.9:5025 --mode instrumental --dry-run

# 2. Full 2-step jw_hvb instrumental calibration (interactive barriers or --barrier-cmd):
./host/bin/psb-calib --headless --port /dev/ttyACM2 --slave 1 \
  --dmm usb --mode instrumental --expect-board hvb \
  --verify-loads 0:1e9,1:2e9 --sn JW-HVB-0001 --operator yong

# 3. Single-channel rework (e.g. CH0 only, skipping a faulted CH1):
./host/bin/psb-calib --headless --port /dev/ttyACM3 --slave 3 \
  --dmm scpi://192.168.101.9:5025 --channels 0 --verify-loads 0:1e9 --sn JW-HVB-A-01

# 4. Standalone Normal-mode current verification (no DMM, no Cal Mode):
./host/bin/psb-calib --verify-only --port /dev/ttyACM2 --verify-loads 0:1e9,1:2e9

# 5. Official 10-channel jw_lvb self-calibration:
./host/bin/psb-calib --headless --port /dev/ttyACM0 --mode self --expect-board lvb --yes
```

Non-TTY stdin refuses to energize HV unless `--yes` or `--barrier-cmd <cmd>` is provided (exits `2`). Exit codes: `0` PASS / dry-run OK, `1` FAIL, `2` CLI/safety pre-flight error, `130` aborted (`SIGINT`/`SIGTERM` or barrier cancel after safe ramp-down & exiting Cal Mode). Single-page A4 PDF, companion JSON, and `batch_ledger.csv` are emitted unless `--no-report` / `--no-ledger` are passed.

---

## 6. Operator Troubleshooting

| Symptom | Cause & Action |
| --- | --- |
| **`serial port already owned: /dev/ttyACM*`** | Close `psb-svc`, `psb-tui`, `psb-factory`, or serial monitors holding the adapter first. |
| **`No /dev/usbtmc* device found` (Linux)** | Check USB-B cable to rear of HDM3065, verify `lsmod \| grep usbtmc`, and install the `99-hantek-usbtmc.rules` udev permission rule (§2.2). |
| **USB DMM not found on Windows** | Install Hantek/Keysight/NI-VISA (`visa64.dll`), or bind `WinUSB` to HDM3065 with Zadig (§2.2). |
| **Blocked at unplug step (`>= 5 V`)** | DMM lead is still plugged into the fixture, or output hasn't finished discharging; unplug leads completely and retry Enter. |
| **Step 2 fails with suspected real load** | `SW_LOAD0` or `SW_LOAD1` was left closed (`ON`). Pull `SW_LOAD0/1` to **`OPEN (断开)`** and retry that channel. |
| **Load verification fails (`±7%`)** | Check that **`SW_LOAD0` (`1 GΩ`)** and **`SW_LOAD1` (`2 GΩ`)** are fully seated `ON` during self-test, then run `[重测 CH0/CH1]` or inspect the fixture resistors. |
| **PDF fallback `.md` written instead of `.pdf`** | Bundled `fonts/NotoSansSC-*.otf` missing and OS lacks CJK fonts. Re-extract `fonts/` next to `psb-calib` or pass `--font-path <ttf/otf/ttc>`. |
