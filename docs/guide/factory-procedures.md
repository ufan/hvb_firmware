# Factory Procedures Guide — New Board Bring-Up

*(中文版本: [zh/factory-procedures.zh.md](zh/factory-procedures.zh.md))*

The complete sequence a Jianwei voltage-control board goes through after
being soldered, from first flash to final calibration. Each step lives in
`tools/factory/`, numbered in the order you run them; this guide walks
through the sequence once, branching per step where jw_hvb and jw_lvb
diverge.

*Prerequisite: firmware built for the target board (`../.venv/bin/west build
-b jw_hvb -d build/jw_hvb applications/psb_controller` or `-b jw_lvb -d
build/jw_lvb`) and, for the host-tool steps, host tools built (`cmake --preset
linux-desktop -S host && cmake --build host/build/linux-desktop -j`) — see
[`build-tools.md`](build-tools.md).*

---

## Overall Factory Flow (Stages 1–7)

```mermaid
flowchart TD
    S1["Stage 1: Flash Firmware (01_flash/flash.sh)"]
    S2["Stage 2: Deterministic Bring-Up (02_bringup/factory_bringup.sh --assert-fresh)"]
    S3["Stage 3: Feature Test (03_feature_test/board_test.sh)"]
    S4["Stage 4: Stress Test (04_stress_test/stress_test.py --mode qa)"]
    B{"Board Variant?"}

    LVB6["Stage 6: jw_lvb Self-Cal (psb-calib Self-Cal or jw_lvb_calibrate.py - Official 10-CH)"]
    LVB_DONE["jw_lvb PASS A4 PDF Stamped / Ready"]

    HVB5["Stage 5: DAC Linearity Sweep (05_sweep_test/dac_sweep_test.sh)"]
    DMM{"2000 V DMM Available? (e.g. HDM3065)"}
    HVB7["Stage 7: Official 2-Step Instrumental Cal (psb-calib + JW_HVB_CAL_FIXTURE, or jw_hvb_cal.py) - SKIP Stage 6"]
    HVB6["Stage 6: Fallback Self-Cal ONLY (psb-calib Self-Cal or jw_hvb_selfcal.py) - Never run after Stage 7"]
    HVB_DONE["jw_hvb PASS A4 PDF Stamped / Ready"]

    S1 --> S2 --> S3 --> S4 --> B
    B -->|"jw_lvb (no DAC)"| LVB6 --> LVB_DONE
    B -->|"jw_hvb (HV DAC)"| HVB5 --> DMM
    DMM -->|"Yes (Official)"| HVB7 --> HVB_DONE
    DMM -->|"No (Field fallback)"| HVB6 --> HVB_DONE
```

---

## 1. Flash

```bash
tools/factory/01_flash/flash.sh --board jw_hvb --build-dir <build-dir>
```

Both boards, either probe. J-Link is the default runner; pass `--runner
openocd` for a CMSIS-DAP probe (e.g. Raspberry Pi Debug Probe). Probe setup,
host udev configuration, and troubleshooting:
[`flashing-and-debug-guide.md`](flashing-and-debug-guide.md).

## 2. Deterministic bring-up

```bash
tools/factory/02_bringup/factory_bringup.sh --build-dir <build-dir> --port <port> [--runner jlink|openocd]
```

Both boards. Mass-erases the whole chip (including the NVS
config/calibration partition) before reflashing, then verifies every
channel actually landed at its documented Kconfig factory default — not
just that it round-trips self-consistently. This is what tells you whether
the board is genuinely at a clean out-of-box state, which matters before
any of the steps below (a stale NVS blob from a previous bring-up attempt
would silently pass a plain feature test). Full flag reference:
[`../../tools/factory/03_feature_test/README.md`](../../tools/factory/03_feature_test/README.md)
(bring-up's `--assert-fresh` verification is the same tool as step 3).

## 3. Feature test

```bash
tools/factory/03_feature_test/board_test.sh --port <port> [--exercise-outputs]
```

Both boards, variant-agnostic (channel count and capability flags are
discovered at runtime). Exercises the full command surface: connectivity,
system commands, per-channel config round-trips, capability-gated
rejections, the always-on safety invariant. Pass `--exercise-outputs` to
also toggle real outputs live, not just round-trip their configured values.

## 4. Stress test

```bash
python3 tools/factory/04_stress_test/stress_test.py --mode ci --port <port>   # fast CI gate
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>   # broader technician pass
```

Both boards. Modbus deadtime, blocking time, and throughput — not just
correctness. `--mode ci` is what should gate a firmware change before it
reaches a bench; `--mode qa` is the broader pass worth running once per
physical unit during bring-up. Full detail:
[`stress-test.md`](stress-test.md).

## 5. Sweep test — jw_hvb only

```bash
tools/factory/05_sweep_test/dac_sweep_test.sh --port <port>
```

**Not applicable to jw_lvb** — jw_lvb has no DAC (`CH_CAP_RAW_OUTPUT_DRIVE`
absent; its channels are fixed-voltage, switchable on/off only), so there's
no output axis to sweep. For jw_hvb, this characterizes every DAC-capable
channel's linearity (raw-ADC-vs-DAC-code fit, slope/intercept/R²) — an
engineering characterization step, not a calibration-writing one; it never
touches calibration coefficients. Worth running once per new jw_hvb unit to
catch a genuinely nonlinear channel before spending time calibrating it.

## 6. Self-calibration

Branches by board — these are two different tools with two different
roles, not the same procedure applied twice.

**Production operator & automation CLI:** For batch calibration on both `jw_lvb` and `jw_hvb`, launch **`host/bin/psb-calib`** (`psb-calib.exe` on Windows) — see [`psb-calib-guide.md`](psb-calib-guide.md) for guided fixture steps, closed-loop self-test, PASS/FAIL verdict, and single-page A4 PDF stamping. For headless R&D/CI automation, use **`host/bin/psb-calib --headless`** (the Python scripts below are thin compatibility wrappers delegating to `psb-calib --headless`).

**jw_lvb — this is the normal, complete procedure, not a fallback:**

```bash
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port> --dry-run   # preview first
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port>
```

jw_lvb's only per-unit-variable axis is the ACS712 current sensor's
zero-current offset (real chip-to-chip tolerance); gain and voltage are
fixed-resistor-divider stable enough to leave at their factory nominal. No
reference instrument needed by design — this fully automates
measure→compute→write. Theory & relay-ON rationale:
[`calibration-theory.md`](calibration-theory.md) §6.

**jw_hvb — explicitly a fallback, not the official procedure:**

```bash
python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port> --dry-run
python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port>
```

**Use only when a real DMM/reference load genuinely isn't available.** This
tool self-references against the DAC's *own* existing (assumed-accurate)
voltage mapping rather than true ground truth — it cannot detect an error
common to both the output and measurement paths. **It commands real high
voltage (up to ~90% of the board's rated max, ~1800V at default settings)
on the channel's HV output terminals** — ensure the output is safely
terminated/isolated before running it.

> **Important (`jw_hvb`):** When you have a `2000 V` DMM (e.g. `HDM3065`),
> **skip Stage 6 completely** and go straight to Stage 7 (`jw_hvb_cal.py`),
> which is a strict superset (`meas-v`, unloaded `out`, and unloaded `i_cal_b`).
> **Never run `jw_hvb_selfcal.py` *after* `jw_hvb_cal.py`** — doing so
> overwrites DMM-referenced `v_cal_*` with a DAC-referenced fit.

## 7. Real-instrumental calibration — jw_hvb only

jw_lvb has no instrumental-calibration step — step 6 above is its complete
official procedure.

```mermaid
flowchart TD
    PRE["Dry-Run Check (--dry-run): Verify jw_hvb + DMM 2000 V range (SENS:VOLT:DC:RANG?)"]
    S1_WIRE["Step 1 Wiring: 2000 V HI -> TP4, LO -> active ch GND1 (NEVER TP6 / digital GND)"]
    S1_RUN["Step 1 (meas-v): Sweep 200..1800 V -> Paired raw_v + V_DMM -> Reverse ramp to 0 V OFF"]
    S1_FIT["Fit & Commit v_cal (gate: resid < 5 V, int16); 10-25 MOhm droop cancels 100%"]
    BARRIER["Disconnect Barrier (0 V OFF): Unplug DMM + any 1G/2G load; verify DMM < 5 V"]
    S2_RUN["Step 2 (Unloaded): Sweep 200..1800 V unloaded -> Reverse ramp to 0 V OFF"]
    S2_FIT["Fit out_cal against Step 1 meas-v + Real-Load Guard -> Unloaded i_cal_b (keep R26 i_cal_k=14901e-6)"]
    S2_COM["Commit out_cal & i_cal_b to NVS -> Exit Cal Mode -> Normal-mode readback"]
    S3["Optional Step 3 (--verify-current-only): Normal-mode 200..1800 V on 1G/2G RI80 (+/-7% PASS)"]
    CERT["Save JSON + Markdown + SVG Certificates & Soft-Reboot NVS Check"]

    PRE --> S1_WIRE --> S1_RUN --> S1_FIT --> BARRIER --> S2_RUN --> S2_FIT --> S2_COM --> S3 --> CERT
```

**Primary factory operator wizard (`psb-calib`):** Use **`host/bin/psb-calib`** (`psb-calib.exe`) together with the dedicated `JW_HVB_CAL_FIXTURE` (`J_HI0`/`J_GND0`, `J_HI1`/`J_GND1`, `SW_LOAD0/1`) for guided per-channel calibration, `< 5 V` DMM unplug verification, soft-reboot NVS readback, `1 GΩ` / `2 GΩ` closed-loop self-test, PASS/FAIL banner, `batch_ledger.csv`, and single-page A4 PDF certificates ([`psb-calib-guide.md`](psb-calib-guide.md)).

> **Pre-Calibration PCBA Shunt Gate (`10 s`, Powered Off):** Because Stage 7 keeps nominal `i_cal_k = 14901 × 10⁻⁶` and `±5%` `RI80` loads cannot catch `1%–2%` wrong-reel shunts inside a `±7%` verify window, measure `TP6–GND1` (`R26`) and `TP20–GND2` (`R64`) powered off before calibration — both must read **`≤ 200.2 kΩ` and match within `0.3%`** (`200 kΩ 0.1%` thin-film `PTFR1206B200KN9` / `TNPW1206200KBEEN`; see [`calibration-theory.md`](calibration-theory.md) §4).

**Headless CLI (`psb-calib --headless`) & compatibility wrapper (`jw_hvb_cal.py`):** `psb-calib --headless` is the single canonical automated engine for the exact 2-step `jw_hvb` voltage calibration (`HI → TP4, LO → GND1` `meas-v` fit → `< 5 V` DMM disconnect barrier → unloaded `out` + unloaded `i_cal_b` fit, preserving factory `0.1%` shunt `i_cal_k = 14901 × 10⁻⁶`), supporting SCPI (`HDM3065-2000V-50A` over LAN/USBTMC/VISA/WinUSB/Serial) or manual DMM entry, optional Normal-mode current linearity verification (`--verify-loads` / `--verify-only`), and single-page A4 PDF + JSON + `batch_ledger.csv` certificates. `tools/factory/07_instrumental_cal/jw_hvb_cal.py` now acts as a thin stdlib-only wrapper forwarding directly to `psb-calib --headless` (see [`../../tools/factory/07_instrumental_cal/README.md`](../../tools/factory/07_instrumental_cal/README.md)).

```bash
# Preview plan + verify DMM SCPI connectivity (no HV commanded):
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port <port> --dmm scpi://<dmm-ip>:5025 --dry-run

# Live 2-step instrumental calibration:
host/bin/psb-calib --headless --mode instrumental --expect-board hvb \
  --port <port> --dmm scpi://<dmm-ip>:5025 --verify-loads 0:1e9,1:2e9 \
  --operator <name> --sn <sn>

# Optional standalone Normal-mode current linearity verification (e.g. 1 GΩ / 2 GΩ RI80):
host/bin/psb-calib --verify-only --port <port> --verify-loads 0:1e9,1:2e9
```

**Expert manual REPL alternative (`psb-factory`):** for ad-hoc single-register
inspection or manual two-point entry, use `host/bin/psb-factory -p <port>`
(built from `host/factory/`). Full REPL command reference:
[`psb-factory-reference.md`](psb-factory-reference.md); hand-fit math examples: [`calibration-theory.md`](calibration-theory.md) §1–2.

---

## Quick reference — full sequence

```bash
# jw_hvb (official — skip Stage 6 when a 2000 V DMM is available!)
tools/factory/01_flash/flash.sh --board jw_hvb --build-dir <dir>
tools/factory/02_bringup/factory_bringup.sh --build-dir <dir> --port <port>
tools/factory/03_feature_test/board_test.sh --port <port>
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>
tools/factory/05_sweep_test/dac_sweep_test.sh --port <port>
python3 tools/factory/07_instrumental_cal/jw_hvb_cal.py --port <port> --dmm <uri>     # official automated cal (replaces Stage 6)
# Fallback ONLY if no 2000 V DMM is available (never run after jw_hvb_cal.py):
# python3 tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py --port <port>
# Manual REPL alternative:
# host/bin/psb-factory -p <port>

# jw_lvb
tools/factory/01_flash/flash.sh --board jw_lvb --build-dir <dir>
tools/factory/02_bringup/factory_bringup.sh --build-dir <dir> --port <port>
tools/factory/03_feature_test/board_test.sh --port <port>
python3 tools/factory/04_stress_test/stress_test.py --mode qa --port <port>
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port <port>  # official, no instruments needed
```

## Related docs

- [`psb-calib-guide.md`](psb-calib-guide.md) — factory operator SOP for `psb-calib` (steps 6–7 production workflow + A4 PDF stamping)
- [`calibration-theory.md`](calibration-theory.md) — calibration math, `LO → GND1` circuit physics, and `HDM3065` metrology specs
- [`psb-factory-reference.md`](psb-factory-reference.md) — expert `psb-factory repl/cli` & `tools/factory/*.py` automation reference
- [`test-tools.md`](test-tools.md) — deeper detail on steps 2-5
- [`flashing-and-debug-guide.md`](flashing-and-debug-guide.md) — step 1, probe setup
- [`build-tools.md`](build-tools.md) — building the host tools these steps invoke
