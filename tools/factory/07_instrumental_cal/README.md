# 07 — Instrumental Calibration

Stage 7 provides two complementary tools for official, instrument-referenced calibration:

1. **Automated `jw_hvb` 2-Step Instrumental Calibration (`jw_hvb_cal.py`)** — automated SCPI (`HDM3065-2000V-50A` over LAN TCP or USB-TMC) or manual DMM calibration of `meas-v`, unloaded `out`, and unloaded `i_cal_b` (keeping factory `0.1%` shunt `i_cal_k = 14901 × 10⁻⁶`), with optional Normal-mode current linearity verification (`--verify-current` / `--verify-current-only`) against `1 GΩ` / `2 GΩ` HV load resistors and traceable JSON + Markdown + SVG calibration certificates.
2. **Interactive Factory REPL & CLI (`psb-factory` / `psb_factory_tui` / `psb_demo_cli`)** — C++17 tool in [`host/factory/`](../../../host/factory/) for manual step-by-step calibration on any Jianwei board.

---

## Automated `jw_hvb` Calibration (`jw_hvb_cal.py`)

### Critical Wiring Rules (see `docs/guide/calibration-guide.md` §5)
- Use **`2000 V`-rated leads** on the HDM3065.
- **Step 1 (`meas-v`)**: Connect **`DMM HI → TP4 (Vout+)`** and **`DMM LO → GND1`** (active channel's isolated `GND1`, e.g., `M1` pin 2 `HGND` or `R23`/`R29` `GND1` pad). **Never** connect `LO` to `TP6 (Vout-)` (drives `R26`/`D1` TVS clamp, corrupting every point by `3.3–5.5 V`) and **never** connect `LO` to digital `GND`.
- **Step 2 (`out` + `i_cal_b`)**: **Disconnect the DMM leads** (`25.12 MΩ` measured on HDM3065 `2000 V` jack → `-1.57%` / `-31 V` droop @ `2000 V`, or `-3.85%` / `-77 V` for `10 MΩ` DMMs) and any `1 GΩ`/`2 GΩ` load resistor so `TP4` is completely unloaded.

### Install & Run

```bash
python3 -m venv tools/factory/07_instrumental_cal/.venv
tools/factory/07_instrumental_cal/.venv/bin/pip install -r tools/factory/07_instrumental_cal/requirements.txt

# 1. Dry run (verifies board + HDM3065 SCPI 2000 V range without energizing HV):
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --dry-run

# 2. Live 2-step calibration (interactive prompts; optional --step1-countdown-s 8 adds countdown + beep):
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 \
  --channels 0 --step1-countdown-s 8 --operator yong --serial jw_hvb_revB_01

# 3. Standalone Normal-mode current linearity verification (no DMM needed, e.g. CH0=1GΩ, CH1=2GΩ):
tools/factory/07_instrumental_cal/.venv/bin/python \
  tools/factory/07_instrumental_cal/jw_hvb_cal.py \
  --port /dev/ttyACM2 --slave 1 --channels 0,1 \
  --verify-current-only --verify-current 0:1e9,1:2e9
```

Reports (`.json` + `.md` + per-channel `.svg` graphs) are written to gitignored `tools/factory/07_instrumental_cal/reports/`.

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

Invoking `./host/bin/psb_factory_tui -p /dev/ttyUSB0` (or `psb-factory repl -p /dev/ttyUSB0`) enters the interactive calibration REPL directly; `./host/bin/psb_demo_cli ...` (or `psb-factory cli ...`) runs one-shot CLI verbs.
