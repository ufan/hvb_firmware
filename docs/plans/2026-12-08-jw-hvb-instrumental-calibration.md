# jw_hvb Official Instrumental Calibration Plan (`HDM3065-2000V-50A` + `1 GΩ`)

**Status:** Deferred / Planned (ready to execute when bench slot is available)  
**Created:** 2026-12-08  
**Target Board:** `jw_hvb@B` (Rev B) & `jw_hvb@A` (Rev A)  
**Instruments on Hand:** Hantek `HDM3065-2000V-50A` (6½-digit DMM, native `2000 V DC` range, SCPI over USB/LAN/RS-232) + HV-rated `1 GΩ` resistor

---

## 1. Objective & Scope

Upgrade `jw_hvb` factory calibration from the self-referenced fallback (`tools/factory/06_self_cal/jw_hvb/jw_hvb_selfcal.py`, which leaves unknown `±1–3%` / `±20–50 V` absolute error from `DW-P202-0.5CS1` + `1%` `R16/R17` divider) to **traceable official voltage calibration (`meas-v` + `out` to `~±0.05–0.1%` / `±0.5–1.5 V` @ `1800 V`)**, plus **live current-axis linearity verification (`0.2–1.8 µA`)** while keeping the circuit-derived `0.1%` factory shunt gain (`i_cal_k = 14901 × 10⁻⁶`).

---

## 2. Circuit & Instrument Constraints (Do Not Violate)

Grounded in [`ref/jw_hvb/schematic_1v1_rev_b.pdf`](../../ref/jw_hvb/schematic_1v1_rev_b.pdf) (page 4 `HV1_HV_MOD`, page 11 `HV2_HV_MOD`) and official Hantek HDM3000/HDM3065 specifications:

1. **Mandatory HV Lead Rating**: `2000 V DC` measurements MUST use Hantek's rated `2000 V` leads/terminals (never standard `1000 V CAT II` leads); never float `LO > 500 Vpk` relative to earth.
2. **Voltage Reference Node (`LO → GND1`, NOT `TP6`)**:
   - HDM3065 `≥ 100 V` ranges have fixed **`10 MΩ`** input impedance (`I_DMM ≈ 192 µA` at `2000 V`, safe for `DW-P202` `500 µA` rating and `< 4 mW` per `R12–R15`).
   - Returning `192 µA` through `TP6 (Vout-)` drives `R26 (200 kΩ)` into **`D1` (`UDD32C03L01`, `3.3 V` TVS)**, clamping `TP6` at `~3.3–5.5 V` above `GND1` while the board's voltage divider (`R16+R17+R20`) is referenced to `GND1`.
   - Therefore, connect **`HI → TP4 (Vout+)`** and **`LO → GND1`** (`M1` pin 2 `HGND` / `R23`/`R29` `GND1` pad on the active channel's isolated side).
3. **Mandatory 2-Step Voltage Procedure (Avoid `-3.85%` / `-77 V` Output Droop)**:
   - `R12–R15 = 4 × 100 kΩ = 400 kΩ` sits in series between `DW-P202` and `TP4`, causing `-3.85%` (`-76.9 V` @ `2000 V`) droop while the `10 MΩ` DMM is attached.
   - **Step A (`meas-v`)**: With `HDM3065` connected (`HI → TP4`, `LO → GND1`), both `HDM3065` and the board's divider tap `TP4` directly — droop cancels 100%. Fit & commit `v_cal_{k, k_exp, b}`.
   - **Step B (`out`)**: **Disconnect the `10 MΩ` DMM** so `TP4` is unloaded (`400 MΩ` divider only, matching detector load). Sweep DAC codes and fit & commit `out_cal_{k, k_exp, b}` against the now-DMM-calibrated `meas-v`.
4. **Current Axis (`1 GΩ` + `HDM3065` `100 µA` DCI = Verification Only)**:
   - Verify the `1 GΩ` resistor is **HV-rated (`≥ 2.5–5 kV`)** before energizing (`4 mW` @ `2000 V`, `0.2–2.0 µA` across `200–2000 V`, `0.40 V` across `R26`).
   - Always place `1 GΩ` on the **HIGH side (`TP4`)** and `HDM3065` (`100 µA` DCI, `10/100 NPLC`, `REL/NULL` at `0 V`) on the **LOW side (`TP6`, `< 0.5 V` above `GND1`)**.
   - Because HDM3065's `100 µA` 1-year floor is `±25 nA` (`±1.4%` @ `1.8 µA`) and its max `Ω` range is `100 MΩ` (cannot measure `1 GΩ`), **keep factory `i_cal_k = 14901 × 10⁻⁶`** unless a calibrated picoammeter (`6485`/`6514`) or certified `≤ 0.05%` `1 GΩ` standard is used; calibrate unloaded `i_cal_b` and use `1 GΩ` + DMM for pass/fail linearity verification.

---

## 3. Execution Checklist

### Phase 1 — Quick Bench Reality Check (~10 min, Zero Code)
- [ ] Verify physical HV voltage rating (`≥ 2.5–5 kV`) of the `1 GΩ` resistor and `2000 V` lead rating of the `HDM3065-2000V-50A`.
- [ ] Spot-check `jw_hvb@B` `CH0` & `CH1` at `500 V` and `1500 V` with `HDM3065` (`HI → TP4`, `LO → GND1`) and record `V_DMM` vs. `Measured V` to quantify actual self-cal absolute voltage error.
- [ ] Confirm `HDM3065-2000V-50A` SCPI connectivity from Linux host (USB-TMC / LAN TCP socket / RS-232) and verify `*IDN?`, `CONF:VOLT:DC 2000`, `READ?`, and `CONF:CURR:DC 100E-6` responses.

### Phase 2 — Implement `tools/factory/07_instrumental_cal/jw_hvb_cal.py`
- [ ] Create `tools/factory/07_instrumental_cal/jw_hvb_cal.py` + `README.md` + `requirements.txt`:
  - [ ] DMM backend abstraction: `--dmm scpi://<transport>` (USB/LAN/serial auto-read for `HDM3065-2000V-50A`, configuring `NPLC 10`) and `--dmm manual` (operator-entered fallback).
  - [ ] **Step 1 (`meas-v`)**: Connect `HDM3065` (`HI → TP4`, `LO → GND1`), sweep `200..1800 V` with stability polling, least-squares fit `v_cal_{k, k_exp, b}`, enforce residual & `int16` gates, stepped reverse ramp-down to `0 V`, commit `meas-v`.
  - [ ] Interactive disconnect barrier: prompt operator to disconnect `10 MΩ` DMM and verify unloaded condition before Step 2.
  - [ ] **Step 2 (`out` + unloaded `i_cal_b`)**: Unloaded sweep across `200..1800 V`, fit `out_cal_{k, k_exp, b}` against DMM-calibrated `meas-v`, derive unloaded `i_cal_b` with real-load guard, stepped reverse ramp-down to `0 V`, commit `out` & `i_cal_b`.
  - [ ] **Optional Step 3 (`--verify-current`, default verify-only; `--fit-current` opt-in for certified resistor/picoammeter)**: Low-side `TP4 → 1 GΩ → DMM(100 µA DCI) → TP6` sweep across `200..1800 V` (`0.2–1.8 µA`) verifying `jw_hvb` `Measured I` tracks DMM within tolerance.
  - [ ] Post-calibration Normal-mode readback + zero-point check (`Status`, `Meas Stale == No`) + traceable JSON & Markdown calibration certificate saved under gitignored `reports/` (recording DMM `*IDN?`, operator, serial, pre/post coefficients, per-point residuals, and current verification table).
- [ ] Add unit tests (mock Modbus + mock SCPI DMM) verifying 2-step fit math, `out_cal` droop avoidance, stepped reverse ramp-down on error, and report generation.

### Phase 3 — Execute on Bench Hardware & Update Living Docs
- [ ] Run `jw_hvb_cal.py` on `jw_hvb@B` (`CH0` & `CH1`), verify NVS persistence across soft reboot (`Param Action = 255`), and verify unloaded Normal-mode accuracy (`100 V` / `500 V` / `1500 V`).
- [ ] Sector-erase reflash `jw_hvb@A` (`Slave ID 3`, preserving NVS) to pick up the `e5947bc` `ads1232_wq` fix, then calibrate `CH0` with `jw_hvb_cal.py` when back on the bench.
- [ ] Update [`docs/guide/calibration-guide.md`](../guide/calibration-guide.md) and [`tools/factory/README.md`](../../tools/factory/README.md) with the official Stage 7 instrumental calibration workflow.
- [ ] Move this plan to `docs/archive/plans/` and check off the item in [`docs/ENGINEERING_ROADMAP.md`](../ENGINEERING_ROADMAP.md).
