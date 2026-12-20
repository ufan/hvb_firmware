# Calibration Principles, Circuit Physics & Metrology Reference

*(中文版本: [zh/calibration-theory.zh.md](zh/calibration-theory.zh.md))*

Technical reference for hardware, firmware, and metrology engineers explaining the Jianwei (`jw_hvb` / `jw_lvb`) three-axis linear calibration model, `jw_hvb` high-voltage circuit physics (`LO → GND1` caveat and 2-step DMM droop cancellation), current-shunt gain options, `HDM3065-2000V-50A` characterization, `jw_lvb` relay-ON Hall offset physics, and Flash Bank 2 NVS safety guarantees.

> **Related Docs:**
> - **Operator SOP (`psb-calib`)**: [`psb-calib-guide.md`](psb-calib-guide.md)
> - **Expert CLI/REPL & Automation (`psb-factory` / `tools/factory/*.py`)**: [`psb-factory-reference.md`](psb-factory-reference.md)

---

## 1. Three-Axis Decimal Floating-Point Linear Model

Each channel converts between hardware codes and calibrated physical units via a linear triple `y = x × k × 10^exp + b` on three independent axes:

| Axis | Register Fields | Equation | Units (`jw_hvb` / `jw_lvb`) |
| --- | --- | --- | --- |
| **Output** | `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `raw_dac = target × k × 10^exp + b` | `target`: `1 mV/LSB` (`Voltage Unit Exp = -3`); `raw_dac`: `0–65535` (unused on `jw_lvb`) |
| **Voltage measurement** | `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `measured_v = raw_adc_v × k × 10^exp + b` | `measured_v`: `1 mV/LSB` (`Voltage Unit Exp = -3`, `raw_adc_v`: signed `int32_t`) |
| **Current measurement** | `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `measured_i = raw_adc_i × k × 10^exp + b` | `jw_hvb`: `1 pA/LSB` (`Current Unit Exp = -12`); `jw_lvb`: `1 µA/LSB` (`-6`) |

- `k` is a `uint32_t` 9-digit mantissa (`1–999,999,999`), `exp` is an `int16_t` decimal exponent (`-12` to `4`), and `b` is a signed `int32_t` offset (Protocol v4.0+ 32-bit triples `[K_HI, K_LO, B_HI, B_LO, K_EXP]`).
- Encoding gain as `k × 10^exp` handles both sub-unity attenuating dividers (`jw_hvb` `k × 10⁻⁹ ≈ 0.2387` at `1 mV/LSB`) and super-unity stages with sub-ppm mantissa resolution (`uint32_t` vs Protocol v3's 16-bit `uint16_t` quantization). See [`parameter-reference.md`](parameter-reference.md) for the full derivation.
- Each axis's default `exp` (`-9` for output and voltage measurement; `-8` on `jw_hvb` current, `-4` on `jw_lvb` current) centers nominal gain near ~`10^7–10^8` within `uint32_t`.

### Factory (Pre-Calibration) Kconfig / DTS Defaults

| Field | Generic Kconfig default | `jw_hvb` default | `jw_lvb` default | Notes |
| --- | --- | --- | --- | --- |
| `out_cal_k / exp / b` | `32768000 / -9 / 0` | `32768000 / -9 / 0` | *(unused — no DAC)* | Nominal ~`0.032768` counts/mV DAC gain |
| `v_cal_k / exp / b` | `1 / -9 / 0` | `238700000 / -9 / 0` | `45177000 / -7 / 0` | Schematic divider nominal |
| `i_cal_k / exp / b` | `1 / -8 / 0` | `149011612 / -8 / 0` | `161134000 / -4 / per-ch DTS` | `jw_hvb` uses `0.1%` `R26` shunt; `jw_lvb` uses per-ch `calib-current-b` (`µA`) in `jw_lvb.dts` |

---

## 2. Worked Numerical Examples (`k`, `exp`, and `b`)

Let `D = 10^(-exp)` be the active divisor for the axis:

```text
k = D × (y2 − y1) / (x2 − x1)
b = y1 − x1 × k / D
```

If fitted `k` falls outside `1..999,999,999`, update `exp` to keep `k` roughly inside `10,000,000..999,999,999`:
`exp_new ≈ exp_old + floor(log10(k_old / 500_000_000))`, recompute with `D_new = 10^(-exp_new)`, and write all three fields (`k`, `b`, `exp`). Automated tools (`psb-calib`, `jw_hvb_cal.py`) perform multi-point ordinary least squares (`OLS`) across 5 points `{10%, 30%, 50%, 70%, 90%}` with residual gates (`≤ ±5.0 V`).

### Output Axis (`out_cal`)
| Point | DAC code (`x`) | True unloaded DMM (`V`) | `target` raw (`1 mV/LSB`, `x_t`) |
| --- | --- | --- | --- |
| 1 | `32768` | `995.000 V` | `995000` |
| 2 | `49152` | `1490.000 V` | `1490000` |

`k = 10^9 × (49152 − 32768) / (1490000 − 995000) ≈ 33098990`, `b = 32768 − 995000 × 33098990 / 10^9 ≈ −165` → `out (33098990, -9, -165)`.

### Voltage Measurement Axis (`v_cal`)
| Point | `adc_v` (`x`) | DMM reading (`V`) | `y` raw (`1 mV/LSB`) |
| --- | --- | --- | --- |
| 1 | `4,140,000` | `995.000 V` | `995000` |
| 2 | `6,205,000` | `1490.000 V` | `1490000` |

`k = 10^9 × (1490000 − 995000) / (6205000 − 4140000) ≈ 239709443`, `b = 995000 − 4140000 × 239709443 / 10^9 ≈ 2603` → `meas-v (239709443, -9, 2603)`.

*(Note: if a custom front-end without an attenuator yielded `k ≈ 2.4 × 10^9`, raise `exp` to `-8` so `k ≈ 2.4 × 10^8` fits comfortably inside the 9-digit `[1..999,999,999]` range.)*

### Current Measurement Axis (`i_cal`, `jw_hvb` `1 pA/LSB`)
| Point | `adc_i` (`x`) | True Current | `y` raw (`1 pA/LSB`) |
| --- | --- | --- | --- |
| 1 | `335,000` | `500.000 nA` | `500000` |
| 2 | `1,342,000` | `2000.000 nA` | `2000000` |

`k = 10^8 × (2000000 − 500000) / (1342000 − 335000) ≈ 148957299`, `b = 500000 − 335000 × 148957299 / 10^8 ≈ 993` → `meas-i (148957299, -8, 993)`.
*(Always inspect both `SYS_VOLTAGE_UNIT_EXP` and `SYS_CURRENT_UNIT_EXP` before computing `y`: `jw_lvb` uses `SYS_CURRENT_UNIT_EXP = -6` = `1 µA/LSB`, not `1 pA/LSB`.)*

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

- **What happens if `LO` touches `TP6`:** A DMM draws `I_DMM = 8–180 µA` at `200–1800 V` (`25.12 MΩ` on `HDM3065` `2000 V` jack, or `10 MΩ` on standard HV meters). Returning that current through `R26 (200 kΩ)` drives `V_R26 = 1.6–36 V`, turning on `D1` and clamping `TP6` at **`~3.3–5.5 V` above `GND1`**. Because the board's `400 MΩ` voltage divider references `GND1`, `LO → TP6` introduces a nonlinear `-3.3` to `-5.5 V` voltage error on every point AND saturates the shunt clamp.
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

`jw_hvb`'s current-sense chain (`R26 = 200 kΩ 0.1%` → unity `AD8220` → `ADS1232` with `ADR4550BRZ 0.02%` reference, Protocol v4.0 `1 pA/LSB` with full 24-bit ADC headroom) achieves **`~0.15–0.2%`** accuracy by design with factory nominal `i_cal_k = 149011612 × 10⁻⁸`.

| Method | Achieved Accuracy | Hardware Required | Verdict |
| --- | --- | --- | --- |
| **1. Keep factory `i_cal_k = 149011612 × 10⁻⁸` + calibrate unloaded `i_cal_b`** *(Production Default)* | `~0.15–0.2%` gain; `< 1 nA` zero offset | Unloaded channel + `RI80 2 W 1 GΩ / 2 GΩ ±5%` (`1GJ`/`2GJ`) for verify-only | **Recommended.** Red `RI80` glass-glaze resistors handle `5–10 kV` safely (`2–4 mW` @ `2000 V`) and catch wiring/gain defects cleanly in `±7%` self-test, but **`±5%` must never overwrite `i_cal_k`**. |
| **2. Low-voltage `1 MΩ` injection into `TP6`–`GND1` (HV OFF)** *(Best `< 0.1%` `i_cal_k` method with 6½-digit DMM)* | `~0.02–0.05%` | Low-TCR `1 MΩ` foil/thin-film resistor + `0.5–3.6 V` PSU + `HDM3065` (`1 MΩ` `Ω`-range & `> 10 GΩ` `1 V` DCV) | `PSU(+) → R_ref (1 MΩ) → TP6 → R26 (200 kΩ) → GND1 ← PSU(-)`. Measure `R_ref` directly (`~0.015%`), keep `V_TP6 < 0.6 V` (far below `D1` turn-on), compute `I_true = (V_PSU − V_TP6) / R_ref`. |
| **3. Precision `0.1%` HV `1 GΩ` resistor (HV ON)** | Nominal `0.1–1%` | Caddock `MG`/`TG`, Ohmite `Super-MOX`, Vishay `HPS` (`$15–$60+`) | Cannot be verified on a `100 MΩ`-max DMM; humidity/flux/VCR easily adds `0.1–0.5%`. |
| **4. Picoammeter / SMU** | `0.05–0.2%` | Keithley `6485`/`6514` (series at `TP6`) or `6220`/`2450` SMU | Gold standard if already in lab; eliminates resistor tolerance. |

> [!WARNING]
> **Mandatory PCBA BOM / Ohmmeter Verification for Method 1 (`R26` / `R64` `200 kΩ 0.1%` Thin-Film):**
> Method 1 relies on `R26` (`CH0`) and `R64` (`CH1`) actually being the schematic-specified **`200 kΩ ± 0.1%` low-TCR thin-film** parts (`Yageo PTFR1206B200KN9` `10 ppm/°C` or `Vishay TNPW1206200KBEEN` `25 ppm/°C`). Because the `RI80` verification loads carry a `±5%` tolerance (`±7%` pass gate), **Step 3 verify-only cannot catch a `1%–2%` wrong-reel thick-film substitution**:
> - *Live bench case (`jw_hvb@B`, 2026-12-18):* `CH1` passed Step 3 (`2 GΩ` `RI80`) at `+3.85%..+4.13%` because a `-2.03%` `2 GΩ` load (`1.959 GΩ`) stacked with a wrong-reel `R64` measuring **`202.9 kΩ` (`+1.45%`, 14.5× outside `0.1%` spec)** vs. `R26 = 199.9 kΩ` (`-0.05%`), causing both a **`+2.02%` sense-gain offset** and **`+28.5 ± 4.5 ppm/°C` excess `dG/G` temperature drift** (`±100–200 ppm/°C` thick-film TCR). *(Prototype `jw_hvb@B` was kept un-reworked as the characterized baseline in [`docs/reports/2026-12-18-jw-hvb-current-drift-analysis.md`](../reports/2026-12-18-jw-hvb-current-drift-analysis.md) with per-channel Protocol v4.0 `i_cal_k`; future boards populate `0.1%` thin-film parts.)*
> - **Pre-calibration 10 s powered-off check:** Before running Method 1, measure `TP6–GND1` (`R26`) and `TP20–GND2` (`R64`) powered off with a 6½-digit DMM. Parallel paths (`D1`/`D2` `UDD32C03L01` TVS + powered-off `AD8220` inputs) can only slightly *lower* an in-circuit reading (`≤ 0.1–0.5%` at `V_test ≈ 0.5–1.0 V`), never *raise* it above `200.2 kΩ`. Any channel reading **`> 200.2 kΩ`** (or differing from its sibling by `> 0.3%`) indicates a wrong-reel resistor and **must be physically reworked** — trimming `i_cal_k` via Method 2 removes room-temperature gain error but **cannot fix thick-film TCR drift**.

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

`jw_lvb` has no DAC (`CH_CAP_RAW_OUTPUT_DRIVE` absent): all 10 channels are fixed-voltage relay/switch channels, and its resistor-divider voltage gain (`45177000 × 10⁻⁷`) is accurate at factory nominal. However, each channel uses an `ACS712` Hall-effect current sensor (`161134000 × 10⁻⁴`, `1 µA/LSB`) whose quiescent `Vout(Q)` shifts both part-to-part and **between relay-open vs relay-closed states** (12 V rail energization, relay coil magnetic bias, and self-heating).

Therefore, **`jw_lvb` zero-offset calibration (`i_cal_b`) MUST sample live `Measured Current` while each channel is genuinely enabled (ON) and unloaded** in Normal mode (`Imeas_avg`), compute `b_new = b_old − round(Imeas_avg)`, and only enter Calibration Mode briefly to write and commit `b_new` to NVS. Both `psb-calib` and `jw_lvb_calibrate.py` enforce a **real-load guard** (`|mean| >= 150 mA` and `stdev / |mean| < 0.2`) to reject loaded channels.

---

## 7. Firmware Safety & Flash Bank 2 NVS Persistence

- **Two-Step Unlock (`0xCA1B` → `0x5AFE`):** Calibration writes are rejected in Normal/Automatic mode and enter Calibration Mode atomically only via two-step unlock.
- **Fault & Interlock Gate:** Entry is blocked if any channel has an active hardware or interlock fault (`VC_FAULT_HARDWARE` / `VC_FAULT_INTERLOCK`); soft overcurrent latches clear as all outputs are forced to `0 V` on entry, while `fault_history_cause` is preserved.
- **Single-Channel Excitation & Watchdog:** Only one channel may enable calibration output at once (`cal commit` requires output disabled and `dac = 0`). An inactivity watchdog (`CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`, default `300 s`) resets **only on mutating calibration writes** — read-only polling does not extend it. Calibration Mode is volatile and never persists across reboot.
- **`cal commit` vs `Param Action = Save`:** **`cal commit`** (`CH_CAL_COMMIT_CMD`) is the **sole NVS write path for `vc/chN/cal`**. System `Save` (`vc/sys`) and channel `Save` (`vc/chN/cfg`) never persist calibration coefficients. On `jw_hvb`, NVS lives in **Flash Bank 2 (`0x08100000`)**, surviving normal `west flash`; only `sys factory-reset` (`erase_all()`) or `west flash --erase` / `factory_bringup.sh` wipes calibration coefficients.
