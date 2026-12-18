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
   - HDM3065 `≥ 100 V` ranges have fixed **`10 MΩ`** input impedance (`I_DMM ≈ 20–192 µA` across `200–2000 V`, safe for `DW-P202` `500 µA` rating and `< 4 mW` per `R12–R15`).
   - Returning `20–192 µA` through `TP6 (Vout-)` drives `R26 (200 kΩ)` to `4–38 V`, immediately turning on **`D1` (`UDD32C03L01`, `3.3 V` TVS)** and clamping `TP6` at `~3.3–5.5 V` above `GND1` while the board's voltage divider (`R16+R17+R20`) is referenced to `GND1`. That corrupts every point from `200 V` upward by a nonlinear `3.3–5.5 V` error and saturates the current-sense ADC.
   - Therefore, connect **`HI → TP4 (Vout+)`** and **`LO → GND1`** (`M1` pin 2 `HGND` / `R23`/`R29` `GND1` pad on the active channel's isolated side). Because `CH0` (`HV1`) and `CH1` (`HV2`) are galvanically isolated from each other and from digital `GND`, always move `LO` to the active channel's own `GND1`.
3. **Mandatory 2-Step Voltage Procedure (Avoid `-3.85%` / `-77 V` Output Droop)**:
   - `R12–R15 = 4 × 100 kΩ = 400 kΩ` sits in series between `DW-P202` and `TP4`, causing `-3.85%` (`-76.9 V` @ `2000 V`) droop while the `10 MΩ` DMM is attached.
   - **Step A (`meas-v`)**: With `HDM3065` connected (`HI → TP4`, `LO → GND1`), both `HDM3065` and the board's divider tap `TP4` directly — droop cancels 100%. Fit & commit `v_cal_{k, k_exp, b}`.
   - **Step B (`out`)**: **Disconnect the `10 MΩ` DMM** so `TP4` is unloaded (`400 MΩ` divider only, matching detector load). Sweep DAC codes and fit & commit `out_cal_{k, k_exp, b}` against the now-DMM-calibrated `meas-v`.
4. **Current Axis (`RI80 2W 1GJ / 2GJ` Load Board & `i_cal_k` Options)**:
   - The resistors mounted on `H_DEBUG_1V1` are **RI80-series `2 W` glass-glaze HV axial resistors** (`CH0`: `2W 1GJ` = `1 GΩ ±5%`; `CH1`: `2W 2GJ` = `2 GΩ ±5%`; rated `5–10 kV` DC, dissipating only `2–4 mW` @ `2000 V` — completely HV-safe).
   - **Do NOT leave the `1 GΩ`/`2 GΩ` load connected during Step B (`out` + `i_cal_b`)**: while its `400 kΩ` droop is small (`0.4–0.8 V` @ `2000 V`), the `0.1–2.0 µA` load current through `TP6` prevents calibrating the unloaded current zero-offset `i_cal_b`.
   - **Do NOT fit `i_cal_k` against the `±5%` RI80 resistors**: `±5%` is 50× looser than `jw_hvb`'s onboard `0.1%` `R26 (200 kΩ)` shunt + `AD8220` + `ADR4550BRZ` (`i_cal_k = 14901 × 10⁻⁶`, ~`0.15–0.2%` accurate by design). Furthermore, live probing confirmed `HDM3065_2000V_50A` (`192.168.101.9:5025`) caps resistance at `100 MΩ` and DCI at `50 A` (`SENS:CURR:DC:RANG? MIN/MAX = +50`).
   - **Use the `1 GΩ` / `2 GΩ` load for post-cal current verification only** (confirming `Measured I ≈ V_cal / R` across `0.1–1.8 µA` within `±5%`), while calibrating `i_cal_b` unloaded.
   - **If traceable `< 0.1%` `i_cal_k` calibration is ever needed later**, prefer **low-voltage precision injection into `TP6`–`GND1` (HV OFF)** using a `1 MΩ` low-TCR resistor (measured directly on `HDM3065` `1 MΩ` range to `~0.015%`) + `0.5–3.6 V` bench PSU (`I = (V_PSU - V_TP6) / R_ref` across `0.4–3.0 µA`, measuring `V_TP6` in `> 10 GΩ` Hi-Z `1 V` range so `V_TP6 < 0.7 V` stays well below `D1`), rather than buying expensive factory-order `0.1%` `1 GΩ` HV resistors (Caddock MG/TG, Ohmite Super-MOX) that cannot be verified by a `100 MΩ` DMM.

---

## 3. Execution Checklist

### Phase 1 — Quick Bench Reality Check (~10 min, Zero Code)
- [x] Verify physical HV voltage rating (`≥ 2.5–5 kV`) of the `1 GΩ` / `2 GΩ` RI80 `2 W` (`1GJ`/`2GJ`, `±5%`) resistors and `2000 V` lead rating of the `HDM3065-2000V-50A` (measured `2000 V` DC jack input impedance = `25.12 MΩ`, confirmed via both handheld `Ω` meter and `500 V` `400 kΩ` droop).
- [x] Spot-check `jw_hvb@B` `CH0` at `500 V` with `HDM3065` (`HI → TP4`, `LO → GND1`): `V_open = 499.94 V`, `V_loaded = 492.30 V`, `V_DMM = 497.221 V` (`-4.92 V` / `-0.99%` hidden self-cal error; `I_meas = 0.1 nA` confirming `LO → GND1`).
- [x] Confirm `HDM3065-2000V-50A` SCPI connectivity over LAN TCP (`192.168.101.9:5025`): `*IDN? = Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6`, `CONF:VOLT:DC 2000` + `VOLT:DC:NPLC 10` verified via `SENS:VOLT:DC:RANG? = +2.000000E+03` (`CONF?` string quirk reports `1000 V`; DCI locked to `50 A` on this variant).

### Phase 2 — Implement `tools/factory/07_instrumental_cal/jw_hvb_cal.py`
- [x] Create `tools/factory/07_instrumental_cal/jw_hvb_cal.py` + `README.md` + `requirements.txt`:
  - [x] DMM backend abstraction: `--dmm scpi://<transport>` (USB/LAN/serial auto-read for `HDM3065-2000V-50A`, configuring `NPLC 10` and verifying `2000 V` via `SENS:VOLT:DC:RANG?`) and `--dmm manual` (operator-entered fallback).
  - [x] **Step 1 (`meas-v`)**: Connect `HDM3065` (`HI → TP4`, `LO → GND1`), sweep `200..1800 V` with stability polling, least-squares fit `v_cal_{k, k_exp, b}`, enforce residual & `int16` gates, stepped reverse ramp-down to `0 V`, commit `meas-v`.
  - [x] Interactive disconnect barrier: prompt operator to disconnect `10 MΩ` DMM and verify unloaded condition before Step 2.
  - [x] **Step 2 (`out` + unloaded `i_cal_b`)**: Unloaded sweep across `200..1800 V`, fit `out_cal_{k, k_exp, b}` against DMM-calibrated `meas-v`, derive unloaded `i_cal_b` with real-load guard (leaving factory `0.1%` shunt `i_cal_k = 14901 × 10⁻⁶` untouched), stepped reverse ramp-down to `0 V`, commit `out` & `i_cal_b`.
  - [x] **Optional Step 3 (`--verify-current`, verify-only)**: Normal-mode current linearity check against known HV load resistors (e.g. `0:1e9,1:2e9` for `1 GΩ`/`2 GΩ` RI80 `±5%`) verifying `Measured I` tracks `Measured V / R` within tolerance.
  - [x] Post-calibration Normal-mode readback + zero-point check (`Status`, `Meas Stale == No`) + traceable JSON & Markdown calibration certificate saved under gitignored `reports/` (recording DMM `*IDN?`, operator, serial, pre/post coefficients, per-point residuals, and current verification table).
- [x] Add unit tests (mock Modbus + mock SCPI DMM) verifying 2-step fit math, `out_cal` droop avoidance, stepped reverse ramp-down on error, and report generation (`6/6 PASS`).

### Phase 3 — Execute on Bench Hardware & Update Living Docs
- [x] Run `jw_hvb_cal.py` on `jw_hvb@B` (`CH0` & `CH1`, 2026-12-17): `CH0` `meas-v (2399,-6,-2)` `0.166 V` resid / `out (32437,-4,-4)` `0.092 V` resid / `i_b=-23`; `CH1` `meas-v (2385,-6,-2)` `0.161 V` resid / `out (32421,-4,8)` `0.061 V` resid / `i_b=-18`; verified all 18 NVS registers persist across soft reboot (`uptime 3 s`, `V=+0.3 V`, `I=-0.1 nA`, `Meas Stale == No`), and verified Normal-mode current linearity `10/10 PASS` (`CH0` `1 GΩ` `+1.15%..+1.92%`, `CH1` `2 GΩ` `+3.85%..+4.13%` across `200–1800 V`).
  - *2026-12-18 bench follow-up (`R26` vs. `R64` physical audit):* Swapped-load 24-bit drift test + powered-off ohmmeter check revealed `R26 = 199.9 kΩ` (`-0.05%`, in-spec `0.1%` thin-film) vs. `R64 = 202.9 kΩ` (`+1.45%`, **14.5× outside `0.1%` spec**, wrong-reel thick-film resistor adding `+2.02%` sense gain + `+28.5 ± 4.5 ppm/°C` excess TCR — which stacked with the `-2.03%` `2 GΩ` `RI80` load `1.959 GΩ` to produce the `+4.1%` Step 3 reading above). Prototype `jw_hvb@B` keeps its `R64` without rework (compensated at room temp via Protocol v4.0 per-channel `i_cal_k` and frozen as a characterized bench baseline in [`docs/reports/2026-12-18-jw-hvb-current-drift-analysis.md`](../reports/2026-12-18-jw-hvb-current-drift-analysis.md)); future PCBA batches enforce `200.0 kΩ ± 0.1%` thin-film parts + 10 s powered-off `≤ 200.2 kΩ` IQC screening.
- [ ] Sector-erase reflash `jw_hvb@A` (`Slave ID 3`, preserving NVS) to pick up the `e5947bc` `ads1232_wq` fix, then calibrate `CH0` with `jw_hvb_cal.py` when back on the bench.
- [x] Update [`docs/guide/calibration-theory.md`](../guide/calibration-theory.md) / [`docs/guide/psb-factory-reference.md`](../guide/psb-factory-reference.md) and [`tools/factory/README.md`](../../tools/factory/README.md) with the official Stage 7 instrumental calibration workflow, `LO → GND1` caveat, and `i_cal_k` method comparison.
- [ ] Move this plan to `docs/archive/plans/` and check off the item in [`docs/ENGINEERING_ROADMAP.md`](../ENGINEERING_ROADMAP.md) once `jw_hvb@A` is also calibrated.
