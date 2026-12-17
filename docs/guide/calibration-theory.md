# Calibration Principles, Circuit Physics & Metrology Reference

*(中文版本: [zh/calibration-theory.zh.md](zh/calibration-theory.zh.md))*

Technical reference for hardware, firmware, and metrology engineers explaining the Jianwei (`jw_hvb` / `jw_lvb`) three-axis linear calibration model, `jw_hvb` high-voltage circuit physics (`LO → GND1` caveat and 2-step DMM droop cancellation), current-shunt gain options, `HDM3065-2000V-50A` characterization, `jw_lvb` relay-ON Hall offset physics, and Flash Bank 2 NVS safety guarantees.

> **Related Docs:**
> - **Operator SOP (`psb-cal`)**: [`psb-cal-guide.md`](psb-cal-guide.md)
> - **Expert CLI/REPL & Automation (`psb-factory` / `tools/factory/*.py`)**: [`psb-factory-reference.md`](psb-factory-reference.md)

---

## 1. Three-Axis Decimal Floating-Point Linear Model

Each channel converts between hardware codes and calibrated physical units via a linear triple `y = x × k × 10^exp + b` on three independent axes:

| Axis | Register Fields | Equation | Units (`jw_hvb` / `jw_lvb`) |
| --- | --- | --- | --- |
| **Output** | `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `raw_dac = target × k × 10^exp + b` | `target`: `0.1 V/LSB`; `raw_dac`: `0–65535` (unused on `jw_lvb`) |
| **Voltage measurement** | `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `measured_v = raw_adc_v × k × 10^exp + b` | `measured_v`: `0.1 V/LSB` (`raw_adc_v`: signed `int32_t`) |
| **Current measurement** | `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `measured_i = raw_adc_i × k × 10^exp + b` | `jw_hvb`: `0.1 nA/LSB` (`Current Unit Exp = -10`); `jw_lvb`: `1 mA/LSB` (`-3`) |

- `k` is a `uint16_t` mantissa (`1–65535`), `exp` is an `int16_t` decimal exponent (`-9` to `4`), and `b` is a signed `int16_t` offset.
- Encoding gain as `k × 10^exp` (Protocol v3.1+) handles both sub-unity attenuating dividers (`jw_hvb` `k × 10⁻⁶ ≈ 0.0024`) and super-unity stages without overflowing `uint16_t`. See [`parameter-reference.md`](parameter-reference.md) for the full derivation.
- Each axis's default `exp` reproduces the pre-v3.1 fixed divisors: `-4` (`1/10000`) for output and `-6` (`1/1000000`) for measurement (`-3` on `jw_lvb` current).

### Factory (Pre-Calibration) Kconfig / DTS Defaults

| Field | Generic Kconfig default | `jw_hvb` default | `jw_lvb` default | Notes |
| --- | --- | --- | --- | --- |
| `out_cal_k / exp / b` | `32768 / -4 / 0` | `32768 / -4 / 0` | *(unused — no DAC)* | Nominal ~1:1 DAC gain |
| `v_cal_k / exp / b` | `1 / -6 / 0` | `2387 / -6 / 0` | `45177 / -6 / 0` | Schematic divider nominal |
| `i_cal_k / exp / b` | `1 / -6 / 0` | `14901 / -6 / 0` | `16113 / -3 / per-ch DTS` | `jw_hvb` uses `0.1%` `R26` shunt; `jw_lvb` uses per-ch `calib-current-b` in `jw_lvb.dts` |

---

## 2. Worked Numerical Examples (`k`, `exp`, and `b`)

Let `D = 10^(-exp)` be the active divisor for the axis:

```text
k = D × (y2 − y1) / (x2 − x1)
b = y1 − x1 × k / D
```

If fitted `k` falls outside `1..65535`, update `exp` to keep `k` roughly inside `10000..65535`:
`exp_new ≈ exp_old + floor(log10(k_old / 60000))`, recompute with `D_new = 10^(-exp_new)`, and write all three fields (`k`, `b`, `exp`). Automated tools (`psb-cal`, `jw_hvb_cal.py`) perform multi-point ordinary least squares (`OLS`) across 5 points `{10%, 30%, 50%, 70%, 90%}` with residual gates (`≤ ±5.0 V`).

### Output Axis (`out_cal`)
| Point | DAC code (`x`) | True unloaded DMM (`V`) | `target` raw (`0.1 V/LSB`, `x_t`) |
| --- | --- | --- | --- |
| 1 | `32768` | `995.0 V` | `9950` |
| 2 | `49152` | `1490.0 V` | `14900` |

`k = 10000 × (49152 − 32768) / (14900 − 9950) ≈ 33108`, `b = 32768 − 9950 × 33108 / 10000 ≈ −174` → `out (33108, -4, -174)`.

### Voltage Measurement Axis (`v_cal`)
| Point | `adc_v` (`x`) | DMM reading (`V`) | `y` raw (`0.1 V/LSB`) |
| --- | --- | --- | --- |
| 1 | `4,140,000` | `995.0 V` | `9950` |
| 2 | `6,205,000` | `1490.0 V` | `14900` |

`k = 1000000 × (14900 − 9950) / (6205000 − 4140000) ≈ 2397`, `b = 9950 − 4140000 × 2397 / 1000000 ≈ 26` → `meas-v (2397, -6, 26)`.

*(Note: if a custom front-end without an attenuator yielded `k ≈ 2,397,000`, raise `exp` to `-3` so `D = 1000`, giving `k ≈ 2397` within `uint16_t`.)*

### Current Measurement Axis (`i_cal`, `jw_hvb` `0.1 nA/LSB`)
| Point | `adc_i` (`x`) | True Current | `y` raw (`0.1 nA/LSB`) |
| --- | --- | --- | --- |
| 1 | `335,000` | `500.0 nA` | `5000` |
| 2 | `1,342,000` | `2000.0 nA` | `20000` |

`k = 1000000 × (20000 − 5000) / (1342000 − 335000) ≈ 14896`, `b = 5000 − 335000 × 14896 / 1000000 ≈ 10` → `meas-i (14896, -6, 10)`.
*(Always inspect `SYS_CURRENT_UNIT_EXP` before computing `y`: `jw_lvb` uses `-3` = `1 mA/LSB`, not `0.1 nA/LSB`.)*

---

## 3. `jw_hvb` High-Voltage Circuit Physics & Two-Step Cancellation

### 3.1 Why Instrumental Voltage Calibration Is High-Value vs Self-Cal

`jw_hvb`'s self-calibration (`jw_hvb_selfcal.py`) assumes the uncalibrated DAC mapping (`out_cal_k = 32768`) and `DW-P202-0.5CS1` internal module gain (`~±1–3%` unit-to-unit error plus `1%` `R16/R17` divider tolerance) are ground truth. On live bench hardware (`jw_hvb@B` at `500 V`), self-cal left a hidden **`-4.92 V` (`-0.99%`, up to `~18–30 V` @ `1800 V`)** absolute offset, whereas traceable 2-step `HDM3065` calibration reduces both output and measurement error to **`< ±0.2 V` (`~0.01–0.05%`)**.

### 3.2 Critical `DMM LO → GND1` Caveat (NEVER `TP6`)

On `jw_hvb` (`HV1_HV_MOD` / `HV2_HV_MOD`, [`ref/jw_hvb/schematic_1v1_rev_b.pdf`](../../ref/jw_hvb/schematic_1v1_rev_b.pdf)), the HV output return terminal `TP6 (Vout-)` is **NOT** at isolated `GND1` — it returns through the `200 kΩ` (`0.1%`) current-sense shunt `R26` in parallel with `3.3 V` TVS clamp diode `D1` (`UDD32C03L01`):

```text
  DW-P202 (M1)        R12–R15 (400 kΩ)         TP4 (Vout+)  ◄── DMM HI
  [ HV Out ] ─────────/\/\/\/\/\─────────┬───────●
                                         │
                                  R16+R17+R20
                                  (400 MΩ HV divider → Board Voltage ADC)
                                         │
  [ Pin 2: HGND ] ───────────────────────┴───────● GND1     ◄── DMM LO (CORRECT)
                                         │
                                    ┌────┴────┐
                              R26 (200 kΩ)   D1 (3.3 V TVS)
                                    └────┬────┘
                                         ● TP6 (Vout-)      ◄── NEVER CONNECT LO HERE
```

- **What happens if `LO` touches `TP6`:** A DMM draws `I_DMM = 8–180 µA` at `200–1800 V` (`25.12 MΩ` on `HDM3065` `2000 V` jack, or `10 MΩ` on standard HV meters). Returning that current through `R26 (200 kΩ)` drives `V_R26 = 1.6–36 V`, turning on `D1` and clamping `TP6` at **`~3.3–5.5 V` above `GND1`**. Because the board's `400 MΩ` voltage divider references `GND1`, `LO → TP6` introduces a nonlinear `-3.3` to `-5.5 V` voltage error on every point AND saturates the current ADC (`int16` max `3.27 µA`).
- **Isolation:** `CH0` (`HV1`), `CH1` (`HV2`), and MCU digital `GND` are three galvanically isolated domains. Always tie `DMM LO` strictly to the **`GND1` of the channel being calibrated** (automated via pogo-pins on `JW_HVB_CAL_FIXTURE` jacks `J_GND0` / `J_GND1`).

### 3.3 Why Mandatory 2-Step Calibration Cancels `-1.57%` to `-3.85%` DMM Droop

Output series resistors `R12–R15 = 4 × 100 kΩ = 400 kΩ` sit between the `DW-P202` module and `TP4`:
- Under `25.12 MΩ` (`HDM3065` `2000 V` terminal), `V_TP4` drops by `400 kΩ / (25.12 MΩ + 400 kΩ) = -1.567%` (`-28.2 V` at `1800 V`, `-31.3 V` at `2000 V`).
- Under a `10 MΩ` DMM, droop reaches `-3.846%` (`-76.9 V` at `2000 V`).

Therefore:
1. **Step 1 (`meas-v`, DMM connected `HI → TP4`, `LO → GND1`):** Both the DMM and `jw_hvb`'s `400 MΩ` divider measure `TP4` simultaneously — **output droop cancels 100%**, yielding exact `v_cal_*`.
2. **Step 2 (`out` + `i_cal_b`, DMM & load DISCONNECTED):** `TP4` sees only the `400 MΩ` onboard divider (same unloaded condition as normal detector operation). Sweeping DAC codes and reading the newly calibrated `meas-v` yields true unloaded `out_cal_*` plus unloaded `i_cal_b`.

---

## 4. `jw_hvb` Current Calibration (`i_cal_k` vs `i_cal_b` & Load Resistors)

`jw_hvb`'s current-sense chain (`R26 = 200 kΩ 0.1%` → unity `AD8220` → `ADS1232` with `ADR4550BRZ 0.02%` reference, `0.1 nA/LSB`, `int16` full scale `±3.276 µA`) achieves **`~0.15–0.2%`** accuracy by design with factory `i_cal_k = 14901 × 10⁻⁶`.

| Method | Achieved Accuracy | Hardware Required | Verdict |
| --- | --- | --- | --- |
| **1. Keep factory `i_cal_k = 14901 × 10⁻⁶` + calibrate unloaded `i_cal_b`** *(Production Default)* | `~0.15–0.2%` gain; `< 1 nA` zero offset | Unloaded channel + `RI80 2 W 1 GΩ / 2 GΩ ±5%` (`1GJ`/`2GJ`) for verify-only | **Recommended.** Red `RI80` glass-glaze resistors handle `5–10 kV` safely (`2–4 mW` @ `2000 V`) and catch wiring/gain defects cleanly in `±7%` self-test, but **`±5%` must never overwrite `i_cal_k`**. |
| **2. Low-voltage `1 MΩ` injection into `TP6`–`GND1` (HV OFF)** *(Best `< 0.1%` `i_cal_k` method with 6½-digit DMM)* | `~0.02–0.05%` | Low-TCR `1 MΩ` foil/thin-film resistor + `0.5–3.6 V` PSU + `HDM3065` (`1 MΩ` `Ω`-range & `> 10 GΩ` `1 V` DCV) | `PSU(+) → R_ref (1 MΩ) → TP6 → R26 (200 kΩ) → GND1 ← PSU(-)`. Measure `R_ref` directly (`~0.015%`), keep `V_TP6 < 0.6 V` (far below `D1` turn-on), compute `I_true = (V_PSU − V_TP6) / R_ref`. |
| **3. Precision `0.1%` HV `1 GΩ` resistor (HV ON)** | Nominal `0.1–1%` | Caddock `MG`/`TG`, Ohmite `Super-MOX`, Vishay `HPS` (`$15–$60+`) | Cannot be verified on a `100 MΩ`-max DMM; humidity/flux/VCR easily adds `0.1–0.5%`. |
| **4. Picoammeter / SMU** | `0.05–0.2%` | Keithley `6485`/`6514` (series at `TP6`) or `6220`/`2450` SMU | Gold standard if already in lab; eliminates resistor tolerance. |

---

## 5. Fixed Lab Instrument Characterization: Hantek `HDM3065-2000V-50A`

Specs below were directly verified against lab unit `Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6`:

- **`2000 V DC` Terminal Input Impedance:** Measured at **`25.12 MΩ`** via both external ohmmeter and `500 V` `400 kΩ` source droop (`499.94 V` open → `492.30 V` loaded). Low DCV ranges (`≤ 10 V`) support Auto Hi-Z **`> 10 GΩ`**.
- **Resistance (`Ω`):** Upper limit **`100 MΩ`** (cannot measure `1 GΩ`/`2 GΩ` `RI80` resistors directly; measures `1 MΩ` to `~0.015%`).
- **DC Current (`DCI`):** On the `2000V-50A` variant, `SENS:CURR:DC:RANG? MIN/MAX = +50` (fixed `50 A` range — unsuitable for `nA`/`µA`).
- **Verified SCPI Sequence & Quirk:**
  1. Send `*CLS`, `CONF:VOLT:DC 2000`, `VOLT:DC:NPLC 10` (`~425 ms`/sample, strong 50/60 Hz NMRR), checking `SYST:ERR?` (`+0,"No error"`).
  2. **Firmware Quirk (`CONF?` vs `SENS:VOLT:DC:RANG?`):** `CONF?` returns `"VOLT,+1.000000E+03,+1.000000E-03"` even while `2000 V` is active. Always verify range authoritatively via **`SENS:VOLT:DC:RANG?`** → `+2.000000E+03`. Unrecognized SCPI queries time out silently instead of returning an error.
  3. **Safety:** Always plug HV leads into the dedicated `2000 V` HI / `LO` terminals using `2000 V`-rated leads; keep `LO` within `±500 Vpk` of earth.

---

## 6. `jw_lvb` Relay-ON Zero-Offset Physics

`jw_lvb` has no DAC (`CH_CAP_RAW_OUTPUT_DRIVE` absent): all 10 channels are fixed-voltage relay/switch channels, and its resistor-divider voltage gain (`45177 × 10⁻⁶`) is accurate at factory nominal. However, each channel uses an `ACS712` Hall-effect current sensor (`16113 × 10⁻³`, `1 mA/LSB`) whose quiescent `Vout(Q)` shifts both part-to-part and **between relay-open vs relay-closed states** (12 V rail energization, relay coil magnetic bias, and self-heating).

Therefore, **`jw_lvb` zero-offset calibration (`i_cal_b`) MUST sample live `Measured Current` while each channel is genuinely enabled (ON) and unloaded** in Normal mode (`Imeas_avg`), compute `b_new = b_old − round(Imeas_avg)`, and only enter Calibration Mode briefly to write and commit `b_new` to NVS. Both `psb-cal` and `jw_lvb_calibrate.py` enforce a **real-load guard** (`|mean| >= 150 mA` and `stdev / |mean| < 0.2`) to reject loaded channels.

---

## 7. Firmware Safety & Flash Bank 2 NVS Persistence

- **Two-Step Unlock (`0xCA1B` → `0x5AFE`):** Calibration writes are rejected in Normal/Automatic mode and enter Calibration Mode atomically only via two-step unlock.
- **Fault & Interlock Gate:** Entry is blocked if any channel has an active hardware or interlock fault (`VC_FAULT_HARDWARE` / `VC_FAULT_INTERLOCK`); soft overcurrent latches clear as all outputs are forced to `0 V` on entry, while `fault_history_cause` is preserved.
- **Single-Channel Excitation & Watchdog:** Only one channel may enable calibration output at once (`cal commit` requires output disabled and `dac = 0`). An inactivity watchdog (`CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`, default `300 s`) resets **only on mutating calibration writes** — read-only polling does not extend it. Calibration Mode is volatile and never persists across reboot.
- **`cal commit` vs `Param Action = Save`:** **`cal commit`** (`CH_CAL_COMMIT_CMD`) is the **sole NVS write path for `vc/chN/cal`**. System `Save` (`vc/sys`) and channel `Save` (`vc/chN/cfg`) never persist calibration coefficients. On `jw_hvb`, NVS lives in **Flash Bank 2 (`0x08100000`)**, surviving normal `west flash`; only `sys factory-reset` (`erase_all()`) or `west flash --erase` / `factory_bringup.sh` wipes calibration coefficients.
