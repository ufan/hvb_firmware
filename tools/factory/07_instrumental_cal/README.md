# 07 — Instrumental Calibration

Stage 7 provides two complementary tools for official, instrument-referenced calibration:

1. **Production Calibration Wizard & Headless CLI (`psb-calib` / `psb-calib --headless`)** — single-source C++17 implementation (`host/factory/psb_calib/` + `Psb::Calibration`) for `HDM3065-2000V-50A` (LAN TCP, USBTMC, VISA, WinUSB, Serial, or manual) 2-step calibration of `meas-v`, unloaded `out`, and unloaded `i_cal_b` (keeping factory `0.1%` shunt `i_cal_k = 14901 × 10⁻⁶`), optional Normal-mode current linearity verification (`--verify-loads` / `--verify-only`), and single-page A4 PDF + JSON + `batch_ledger.csv` certificates. **`jw_hvb_cal.py` is now a deprecated thin stdlib-only wrapper forwarding directly to `psb-calib --headless`.**
2. **Interactive Factory REPL & CLI (`psb-factory`)** — C++17 tool in [`host/factory/`](../../../host/factory/) for manual step-by-step calibration on any Jianwei board (`psb-factory repl` / `psb-factory cli`).

---

## Reference Instrument: Hantek `HDM3065-2000V-50A`

The lab's standard HV calibration DMM is the **Hantek `HDM3065-2000V-50A`** (6½-digit bench DMM, native `2000 V DC` terminal). Local bench IP is tracked in gitignored `tests/bench.local.md`.

### Key Specifications (Bench-Verified)

| Parameter | Specification / Verified Behavior | Notes for `jw_hvb` Calibration |
| --- | --- | --- |
| **Resolution** | 6½ digits (`2,000,000` counts) | `VOLT:DC:NPLC 10` ≈ `425 ms`/reading with line-noise rejection |
| **DCV `2000 V` Terminal** | Dedicated `2000 V` HI jack; **measured input impedance = `25.12 MΩ`** | Causes `-1.57%` droop across `jw_hvb` `R12–R15 (400 kΩ)` (`-28.2 V` @ `1800 V`) → mandates 2-step calibration |
| **DCV Low Ranges (`≤ 10 V`)** | Auto Hi-Z **`> 10 GΩ`** (or fixed `10 MΩ`) | Suitable for backup low-voltage `1 MΩ` `i_cal_k` injection (`V_TP6` probe) |
| **Resistance (`Ω`)** | Max `100 MΩ` (`1 MΩ` range `~0.015%`) | Cannot directly measure `1 GΩ` / `2 GΩ` RI80 resistors |
| **DC Current (`DCI`)** | Locked to **`50 A`** (`SENS:CURR:DC:RANG? MIN/MAX = +50`) on `2000V-50A` variant | Not usable for `nA`/`µA` HV current calibration; keep `jw_hvb` onboard `0.1%` `R26` (`i_cal_k = 14901 × 10⁻⁶`) |
| **Remote Interface** | LAN raw TCP SCPI (port **`5025`**), USB-TMC (`--dmm usb` / `usbtmc://auto` / `/dev/usbtmc*` or Windows VISA), RS-232 (`serial://...`) | Preferred: `--dmm scpi://<dmm-ip>:5025` or `--dmm usb` |

### Verified SCPI Commands & Firmware Quirks

```text
*IDN?                    -> Hantek, HDM3065_2000V_50A, <serial>, 2.0.0.6
*CLS                     -> Clear error queue
CONF:VOLT:DC 2000        -> Select 2000 V DCV range
VOLT:DC:NPLC 10          -> Set 10 PLC integration (~425 ms/sample)
SENS:VOLT:DC:RANG?       -> +2.000000E+03  (authoritative range check!)
READ?                    -> Single DCV reading in volts
SYST:ERR?                -> +0,"No error"
```

- **Firmware quirk (`CONF?`):** `CONF?` returns `"VOLT,+1.000000E+03,+1.000000E-03"` even when in `2000 V` range. Always verify range via **`SENS:VOLT:DC:RANG?`** (`jw_hvb_cal.py` does this automatically).
- **Firmware quirk (unknown queries):** Unrecognized SCPI queries time out without replying instead of returning an error.
- **Safety:** Always use **`2000 V`-rated leads** in the dedicated `2000 V` HI / `LO` jacks; never float `LO > 500 Vpk` above earth.

---

## Automated `jw_hvb` Calibration (`jw_hvb_cal.py`)

### Critical Wiring Rules (see `docs/guide/calibration-theory.md` §3–4)
- Use **`2000 V`-rated leads** on the HDM3065.
- **Step 1 (`meas-v`)**: Connect **`DMM HI → TP4 (Vout+)`** and **`DMM LO → GND1`** (active channel's isolated `GND1`, e.g., `M1` pin 2 `HGND` or `R23`/`R29` `GND1` pad). **Never** connect `LO` to `TP6 (Vout-)` (drives `R26`/`D1` TVS clamp, corrupting every point by `3.3–5.5 V`) and **never** connect `LO` to digital `GND`.
- **Step 2 (`out` + `i_cal_b`)**: **Disconnect the DMM leads** (`25.12 MΩ` measured on HDM3065 `2000 V` jack → `-1.57%` / `-31 V` droop @ `2000 V`, or `-3.85%` / `-77 V` for `10 MΩ` DMMs) and any `1 GΩ`/`2 GΩ` load resistor so `TP4` is completely unloaded.

### Run (Canonical `psb-calib --headless` or Thin Wrapper `jw_hvb_cal.py`)

No Python virtualenv or `minimalmodbus`/`pyserial` dependencies are required — `jw_hvb_cal.py` uses Python stdlib only and delegates to `host/bin/psb-calib` (override with `PSB_CALIB_BIN`):

```bash
# 1. Dry run (verifies board + HDM3065 SCPI 2000 V range without energizing HV):
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --dry-run

# 2. Live 2-step calibration (interactive barriers or --barrier-cmd; optional --step1-countdown-s 8):
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 \
  --channels 0 --verify-loads 0:1e9 --step1-countdown-s 8 --operator yong --sn jw_hvb_revB_01

# 3. Standalone Normal-mode current linearity verification (no DMM needed, e.g. CH0=1GΩ, CH1=2GΩ):
host/bin/psb-calib --verify-only \
  --port /dev/ttyACM2 --slave 1 --channels 0,1 --verify-loads 0:1e9,1:2e9

# Legacy wrapper invocation (identical behavior; prints deprecation notice to stderr):
python3 tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --dry-run
```

Single-page A4 `.pdf`, companion `.json`, and `batch_ledger.csv` are written to the station `report_dir` (or `--report-dir`).

### Unit Tests

```bash
python3 -m unittest discover -s tools/factory/07_instrumental_cal/tests -v
```

---

## Interactive Factory REPL (`psb-factory`)

From the repository root:

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-factory -j
./host/bin/psb-factory -p /dev/ttyUSB0
```

Invoking `./host/bin/psb-factory -p /dev/ttyUSB0` (or `psb-factory repl -p /dev/ttyUSB0`) enters the interactive calibration REPL directly; `./host/bin/psb-factory cli ...` runs one-shot CLI verbs.
