# `jw_hvb@rev_b` OK3568-C (`/dev/ttyS4`) 22.86 h HV-OFF Characterization & 3-Run Longitudinal Comparison

- **DUT:** `jw_hvb@B` (`1v1_rev_b` prototype, `board_pk=2`, `variant_id=1`, `hw_revision=1`, Protocol `v4.0`: `V_LSB = 1 mV`, `I_LSB = 1 pA`, 24-bit `raw_adc_*`, continuous MCU boot since `2026-12-18`)
- **Host / Bus:** **`OK3568-C` (`aarch64` Buildroot appliance, `ok3568-device-1`)** via `psb-svc` → `/dev/ttyS4` (`115200 8N1`, Waveshare isolated TTL-to-RS485 (C)), storing WAL SQLite on NVMe SSD (`/data/psb/telemetry.sqlite`)
- **Connected Loads (verified at `800 V` on `2026-12-23 12:32`):** CH0 = **`0.9839 GΩ`** (`799.892 V / 813.016 nA`), CH1 = **`1.9521 GΩ`** (`800.055 V / 409.848 nA`) (`RI80` HV resistors)
- **Dataset Window:** `2026-12-21 18:43:29 CST` (Mon) → `2026-12-22 17:34:47 CST` (Tue) — **22.86 h** (`82,268` aligned 1 Hz samples; **21.64 h undisturbed** before `16:22:00` + **1.21 h bench-handling tail**)
- **Archived Raw SQLite (`zstd -19`, mode `0444`):**
  - Filename: `2026-12-23-jw-hvb-ok3568-hvoff-baseline.sqlite.zst` (`3.07 MiB`; raw `14.29 MiB`, stored in `$HOME/psb_monitor/archive/` and `../.cache/baselines/`)
  - `.zst` SHA-256: `31dd1da3e1bd0e31431e61894cfdaac429fa585e588ca0015e31dea142d875a4`
  - `.sqlite` SHA-256: `94bf9695b1dfc93ca9b23a5236182008f3c61561c69bc1d9a2ebfb553f7d1d24`
- **Machine-Readable Metrics:** [`assets/2026-12-23-jw-hvb-ok3568-hvoff/metrics_summary.json`](assets/2026-12-23-jw-hvb-ok3568-hvoff/metrics_summary.json)

---

## Executive Summary & Key Takeaways

> [!IMPORTANT]
> **Five decisive conclusions emerge when this 22.86 h OK3568-C HV-OFF (loaded) run is compared side-by-side against the earlier `home-pc` baselines ([2026-12-18 800 V loaded](2026-12-18-jw-hvb-current-drift-analysis.md) and [2026-12-20 0 V no-load](2026-12-20-jw-hvb-noload-spectral-analysis.md)):**
>
> 1. **`OK3568-C` (`/dev/ttyS4`) + Waveshare Isolated RS-485 Matches Desktop `home-pc` Exactly — Production-Ready:** Over `22.86 h` (`82,268` polls), the appliance achieved **zero Modbus errors, zero dropped polls (`> 1.2 s`), zero MCU reboots, zero env-sensor dropouts**, `99.999%` poll intervals within `0.997–1.004 s`, **zero narrowband EMI spurs (`>= 5 mHz`)**, and an intrinsic 1-Hz white-noise floor (`I0/I1 = 4.18 / 4.05 pA`, `V0/V1 = 0.77 / 0.79 mV`) **statistically identical** to `home-pc` (`4.17 / 4.09 pA`, `0.83 / 0.86 mV`).
> 2. **Direct Ohm's-Law Proof of `HV2225` X7R Pyroelectric Current (`ΔI = ΔV / R_load`):** Reconnecting `0.984 GΩ` (CH0) and `1.952 GΩ` (CH1) at `0 V` left the pyroelectric voltage swing invariant (`+24.8 mV/(°C/min)` vs `+25.7 mV/(°C/min)` no-load) while injecting real Ohm's-law current directly into the current shunts (`I0: +26.2 pA/(°C/min)`, `I1: +7.4 pA/(°C/min)`; `MSC(I0,V0) = 0.952`, `MSC(I1,V1) = 0.800`; complex admittance `|H_IV| = 0.905 vs 0.426 pA/mV`, ratio `2.12×` vs `1.98×` resistor ratio; Allan deviation `5.7 pA` vs `3.3 pA` at `τ = 30–60 s`). Subtracting `V / R_load` collapses the `dT/dt` current term. This closes the loop on the Rev C decision to replace `C27–C29`/`C95–C97` with `1 nF 3 kV C0G` (`C692320`).
> 3. **Board Current Zero-Offset Thermal Drift Is Invariant Across a `3×` Wider Temperature Span (`8.6–23.1 °C`), With New High-T Curvature on CH1:** Common-mode `I_cm` vs `T_brd` reproduced **`-10.45 ± 0.32 pA/°C`** (`R² = 0.956`) vs **`-10.44 ± 0.31 pA/°C`** in Run 2 — identical to 3 significant digits and confirming `AD8220` (`G=1`) input offset TC (`-2.1 µV/°C`). Extending `T_brd` above `19 °C` revealed gentle flattening on CH1 (`-8.7` → `-2 pA/°C`), consistent with `AD8220` JFET `I_b` thermal turn-on partially offsetting `V_os` TC.
> 4. **`SHT31` vs `BME280` `~+7 %RH` Offset Is Proven Temperature-Independent:** Across a `10 °C` rise (`8.7 → 18.4 °C`) where vapor-pressure difference `Δe` doubled (`+0.78 → +1.55 hPa`), temperature-compensated `ΔRH_comp` stayed flat at **`+6.91 ± 0.29 %RH` (night)** and **`+7.32 ± 0.78 %RH` (day)** — matching Run 1 (`+6.6 %RH`) and Run 2 (`+6.0 %RH`) and proving a fixed additive RH zero-offset requiring the planned `NaCl 75.5 %RH` slurry tie-breaker before Micromegas chamber sealing.
> 5. **Forensic Isolation of the `16:22–17:34` Tail Disturbance:** All `16` current spike clusters (up to `I0 = +523 pA`, `I1 = +620 pA`, `|ΔI| = 566/683 pA` simultaneously on both channels) occurred exclusively after `12-22 16:22:49`, coinciding to the minute with a `+2.1 °C` jump in `dT (T_sht - T_bme)` (`+1.3 → +3.4 °C`) and a `~2×` reduction in HVAC-driven `V0/V1` swings — the unmistakable signature of physical bench handling and enclosing/covering the board (blocking convective airflow while electrostatic/triboelectric handling coupled into the exposed `1G/2G` HV nodes).

---

## 1. Three-Run Longitudinal Comparison Matrix (`jw_hvb@rev_b`)

All three runs characterize the **same physical `jw_hvb@B` board** (with Run 2 and Run 3 spanning a single uninterrupted MCU uptime since `2026-12-18 23:16 CST`, identical Protocol `v4.0` calibration constants):

| Dimension | **Run 1 (`2026-12-18`)** [Report](2026-12-18-jw-hvb-current-drift-analysis.md) | **Run 2 (`2026-12-20`)** [Report](2026-12-20-jw-hvb-noload-spectral-analysis.md) | **Run 3 (`2026-12-23`, This Report)** | Physical / Engineering Takeaway |
|---|---|---|---|---|
| **HV State & Loads** | **HV ON `800 V`**; `CH0=1 GΩ` (`814 nA`), `CH1=2 GΩ` (`416 nA`) (+ 2.4 h swapped) | **HV OFF (`0 V`)**; **Open circuit (No-Load)** | **HV OFF (`0 V`)**; **`CH0=0.984 GΩ`, `CH1=1.952 GΩ`** | Run 2 vs Run 3 forms an exact controlled experiment for load-coupled pyroelectric current |
| **Host & RS-485 Link** | `home-pc` (`x86_64`), USB-RS485 | `home-pc` (`x86_64`), USB-RS485 | **`OK3568-C` (`aarch64`)**, `/dev/ttyS4` + Waveshare isolated TTL-RS485 | Direct validation of embedded Buildroot appliance link |
| **Duration / Samples (`1 Hz`)** | `17.61 h` (`63,318`) + `2.40 h` (`8,647`) | `46.30 h` (`166,657`, `0` drops) | `22.86 h` (`82,268`, **`0` drops**; `21.64 h` undisturbed) | `99.999%` of OK3568-C polls within `0.997–1.004 s` |
| **Protocol / Resolution** | Legacy `0.1 V / 0.1 nA` (then 24-bit `RAW_ADC_*` in Test 2) | Protocol `v4.0` (`1 mV / 1 pA` + 24-bit) | Protocol `v4.0` (`1 mV / 1 pA` + 24-bit) | Full sub-mV / sub-nA telemetry without quantization floor |
| **Env Temp Span (`T_ext` / `T_brd`)** | `11.6 °C` span (dry `24–47 %RH`) | `6.8–12.5 °C` / `8.2–15.4 °C` (`32–50 %RH`) | **`6.3–24.8 °C` / `8.6–25.0 °C`** (`19–49 %RH`) | **3× wider ambient swing** + strong daytime HVAC cycling |
| **Env Sensor Dropouts** | `78` SHT31 sentinels (`0.123%`, pre-fix) | **`0` (`0.000%`)** | **`0` (`0.000%`)** | Post-fix firmware I2C reliability 100% confirmed |
| **1-Hz Noise Floor `σ_hf = std(Δ)/√2`** | Quantization-limited (Test 1); `0.24 mV / 1.49 pA` LSB (Test 2) | `I0/I1: 4.17 / 4.09 pA`<br>`V0/V1: 0.83 / 0.86 mV` | **Night:** `I0/I1: 4.18 / 4.05 pA`, `V0/V1: 0.77 / 0.79 mV`<br>**Clean all:** `I: 4.24 / 4.12 pA`, `V: 0.98 / 1.02 mV` | **Zero noise penalty on OK3568-C** (`0.3–1.0%` match to `home-pc`) |
| **Narrowband EMI Spurs (`>= 5 mHz`)** | N/A | **None** | **None** (`0.200 Hz` on `T_bme` only = `5 s` poll period) | Clean isolated RS-485 & SBC power immunity |
| **Current vs Static `T_brd` (`PW-GLS`)** | Load-dominated (`+16 / +25 ppm/°C` net; `DW-P202` `-31 ppm/°C` vs `RI80` TCR) | `I0: -10.97 ± 0.49 pA/°C`<br>`I1: -9.73 ± 0.42 pA/°C`<br>**`I_cm: -10.44 ± 0.31 pA/°C`** | `I0: -11.99 ± 0.43 pA/°C`<br>`I1: -6.56 ± 0.53 pA/°C` *(flattens >19 °C)*<br>**`I_cm: -10.45 ± 0.32 pA/°C`** | **`I_cm` TC identical to 3 sig figs** (`-10.44` vs `-10.45 pA/°C`); CH1 high-T curvature newly observed |
| **Voltage vs `dT_brd/dt` (`PW-GLS 60 s`)** | Suppressed by active `DW-P202` output impedance | `V0: +25.72 ± 0.43 mV/(°C/min)`<br>`V1: +25.72 ± 0.44 mV/(°C/min)`<br>`MSC(V0,V1) = 0.969` | `V0: +24.79 ± 0.49 mV/(°C/min)`<br>`V1: +24.79 ± 0.53 mV/(°C/min)`<br>`MSC(V0,V1) = 0.994` | `-3.6%` slight loading confirms `DW-P202` off-state source `Z << 1 GΩ` |
| **Current vs `dT_brd/dt` (`PW-GLS 60 s`)** | Driven by `RI80` fast `T_ext` TCR | `I0: +11.83 ± 0.68` / `I1: -7.58 ± 0.60`<br>**`I_cm: +2.13 ± 0.45 pA/(°C/min)`** *(near zero)* | `I0: +26.16 ± 1.04` / `I1: +7.39 ± 0.70`<br>**`I_cm: +16.72 ± 0.72 pA/(°C/min)`** | **Direct Ohm's-law jump (`+14.6 pA/(°C/min)` CM)** driven by `ΔV / R_load` |
| **Current ADEV Hump (`τ = 30–60 s`)** | N/A | **None** (`I0: 3.42`, `I1: 2.88 pA @ 60 s`, monotonic climb) | **Clear `2:1` hump:** **`I0 = 5.66 pA`** (`1 GΩ`) vs **`I1 = 3.26 pA`** (`2 GΩ`) | Ratio matches `2×` larger pyroelectric load current on `1 GΩ` |
| **`SHT31` vs `BME280` (`dT`, `ΔRH_comp`)** | `dT = +3.21 °C` (HV ON heat)<br>`ΔRH_comp = +6.6 %RH` | `dT = +2.41 ± 0.58 °C`<br>`ΔRH_comp = +6.01 ± 0.42 %RH` | **Clean:** `dT = +1.52 ± 0.73 °C`, `ΔRH_comp = +7.26 ± 0.64 %RH`<br>**Tail:** `dT = +3.39 °C`, `ΔRH_comp = +9.77 %RH` | Constant `+6–7 %RH` additive zero-offset across `6–25 °C` & `dT = 1.3–3.2 °C` |

![Full 22.86 h OK3568-C HV-OFF telemetry overview](assets/2026-12-23-jw-hvb-ok3568-hvoff/fig1_overview_timeseries.png)

![Longitudinal 3-run comparison across Run 1, Run 2, and Run 3](assets/2026-12-23-jw-hvb-ok3568-hvoff/fig3_longitudinal_comparison.png)

---

## 2. OK3568-C `/dev/ttyS4` Appliance Validation & Noise Floor Audit

1. **Link & Daemon Timing (`22.86 h` continuous):**
   - `82,268` samples over `82,278.4 s` wall clock (`82,277 s` MCU uptime delta — exact `1:1` monotonic tracking, `0` reboots).
   - Poll interval percentiles: `p0.1 = 0.997 s`, `p50 = 1.000 s`, `p99.9 = 1.004 s`, `max = 1.177 s`. Only **1 single poll** exceeded `1.05 s` (`0.001%`), and **0 polls** exceeded `1.20 s`.
   - Zero `service_events` errors, zero Modbus retries/timeouts, and zero SQLite WAL stalls on `/data/psb` NVMe SSD.
2. **Apples-to-Apples Noise Equivalence (Resolving the `1/√2` Resampling Nuance):**
   - Using the identical raw first-difference estimator `σ_hf = std(Δx) / √2` from `tools/analysis/drift_analysis/ingest.py:264`:
     - **Run 2 (`home-pc`, no-load):** `I0 = 4.166 pA`, `I1 = 4.088 pA`, `V0 = 0.831 mV`, `V1 = 0.856 mV`.
     - **Run 3 (`OK3568-C`, quiet night `01:00–07:00`):** `I0 = 4.178 pA`, `I1 = 4.047 pA`, `V0 = 0.767 mV`, `V1 = 0.789 mV`.
     - **Run 3 (`OK3568-C`, full clean `21.64 h` incl. daytime HVAC):** `I0 = 4.244 pA`, `I1 = 4.117 pA`, `V0 = 0.976 mV`, `V1 = 1.017 mV` (the `+0.2 mV` daytime `V` rise is purely thermal `dT/dt` energy leaking into `1 s` diffs during `10:00–15:00` HVAC cycles, not electrical noise).
   - *Methodological note:* In Run 2's `deep_spectral_report.json`, `adev_1s` (`2.95 / 2.90 pA`) and `white_noise_asd` (`4.62 / 4.48 pA/√Hz`) were computed after linearly interpolating irregular timestamps onto a `1.000 s` grid, which applies a triangle-kernel low-pass filter attenuating Nyquist white noise by `~1/√2` (`4.166 / √2 = 2.946 pA`). On Run 3's native `1.000 s` grid (no interpolation needed), `σ_hf = 4.18 pA`, `oadev(1 s) = 4.18 pA`, and `ASD(0.15–0.45 Hz) = 5.80 pA/√Hz ≈ 4.18 × √2 = 5.91 pA/√Hz` are strictly self-consistent.

---

## 3. Direct Ohm's-Law Confirmation of `HV2225` X7R Pyroelectric Current

In Run 2 (no-load), `V0/V1` exhibited identical `+25.7 mV/(°C/min)` (`PW-GLS 60 s`) oscillations driven by pyroelectric charge release from poled `C27–C29` / `C95–C97` (`3 × 15 nF` Vishay `HV2225Y153KXHATHV` Class-II X7R MLCCs), while `I_cm` showed almost zero `dT/dt` sensitivity (`+2.13 pA/(°C/min)`).

Run 3 reconnected **`R0 = 0.9839 GΩ`** (CH0) and **`R1 = 1.9521 GΩ`** (CH1) at `0 V`, providing four independent quantitative proofs that the pyroelectric transient is a **real turret voltage driving real external load current**:

1. **Direct High-Pass Time-Domain Regression (`10 min` MA removed, `15 s` bins):**
   - `CH0 (0.984 GΩ)`: `ΔI0 / ΔV0 = +0.866 ± 0.011 pA/mV` (`R² = 0.534`, `p < 10⁻³⁰⁰`; cross-correlation peaks at **`lag = 0 to -1 s`**, `r = +0.682`).
   - `CH1 (1.952 GΩ)`: `ΔI1 / ΔV1 = +0.297 ± 0.009 pA/mV` (`R² = 0.182`, `p = 9.8×10⁻²²⁵`, `lag = 0 to -1 s`, `r = +0.369`).
2. **Frequency-Domain Complex Admittance `H_IV(f) = P_VI(f) / P_VV(f)` (`8–30 mHz`):**
   - `CH0`: **`|H_IV| = 0.905 pA/mV`** (`R_eq = 1.105 GΩ`, `med MSC = 0.85`, peak **`MSC = 0.952 @ 1.3 min`**, phase drops to **`+2.4°`** at `15–30 mHz`).
   - `CH1`: **`|H_IV| = 0.426 pA/mV`** (`R_eq = 2.350 GΩ`, `med MSC = 0.63`, peak **`MSC = 0.800 @ 1.6 min`**, phase drops to **`+7.4°`**).
   - The measured admittance ratio **`0.905 / 0.426 = 2.12×`** matches the true resistor ratio **`1.952 / 0.984 = 1.98×`** (the `11–17%` `H1` magnitude attenuation below `1/R_800V` matches standard input-noise bias `~√MSC`).
3. **Exact Residual Collapse After Ohm's-Law Subtraction (`15 s` bins):**
   - `I0` `dT/dt` slope drops from `+20.20 pA/(°C/min)` → **`-1.56 pA/(°C/min)`** after subtracting `V0 / 0.9839 GΩ` (`Δ = -21.76`, exact match to `+21.44 mV/(°C/min) / 0.9839 GΩ = +21.79 pA/(°C/min)`).
   - `I1` `dT/dt` slope drops from `+7.74 pA/(°C/min)` → **`-3.52 pA/(°C/min)`** after subtracting `V1 / 1.9521 GΩ` (`Δ = -11.26`, exact match to `+21.93 / 1.9521 = +11.23 pA/(°C/min)`). The small residual `-3.5 pA/(°C/min)` matches the internal PCB thermal-gradient term already present in Run 2 (`I1 = -7.58 pA/(°C/min)` no-load).
4. **Overlapping Allan Deviation & Off-State Source Impedance Insight:**
   - `I0` develops a distinct **`5.66 pA @ τ = 30–60 s`** hump (`I1 = 3.26 pA`), mirroring the `5.4 mV @ 30 s` voltage pyroelectric peak.
   - Because `V0` and `V1` stayed equal (`|V1/V0| = 0.98–1.02`, `-3.6%` vs Run 2 `25.72 → 24.79 mV/(°C/min)`) despite `1 GΩ` vs `2 GΩ` external loads, the powered-but-idle `DW-P202` module's internal output bleed/feedback impedance (`~50–100 MΩ`) dominates the off-state RC pole (`f_c ≈ 15–20 mHz`, `τ ≈ 8–10 s`) rather than the `400.5 MΩ` divider alone.

![Thermal drift, Ohm's-law pyroelectric proof, coherence, and Allan deviation](assets/2026-12-23-jw-hvb-ok3568-hvoff/fig2_physics_and_spectral.png)

---

## 4. Wide-Temperature (`8.6–25.0 °C`) Current Zero-Offset Drift

After removing the pyroelectric load current (`I_corr = I - V / R_load`) over the `21.64 h` clean window:

| Regime (`T_sht`) | `I0_corr` Slope (`pA/°C`) | `R²` | `I1_corr` Slope (`pA/°C`) | `R²` | Notes |
|---|---:|---:|---:|---:|---|
| **Cooling (`12.8 h`, `21.8 → 8.6 °C`)** | **`-11.33`** | `0.914` | **`-8.69`** | `0.847` | Overnight natural room cooling |
| **Warming (`8.9 h`, `8.7 → 23.1 °C`)** | **`-10.20`** | `0.924` | **`-7.28`** | `0.778` | Morning heating + daytime HVAC |
| **Clean Full (`21.64 h`, `8.6–23.1 °C`)** | **`-11.60`** | `0.945` | **`-8.04`** | `0.874` | Hysteresis `< 15 pA` across `10–22 °C` |
| **PW-GLS Common-Mode `I_cm` (Run 3 vs Run 2)** | — | — | — | — | **`-10.45 ± 0.32 pA/°C`** (`R²=0.956`) vs **`-10.44 ± 0.31 pA/°C`** (Run 2) |

- **New High-Temperature Finding (`T_brd > 19 °C`):** In `2 °C` bins, `I0_corr` stays strictly linear from `8 °C` (`-177 pA`) to `24 °C` (`-372 pA` in tail), whereas `I1_corr` climbs linearly from `-125 pA` (`9 °C`) to `-215 pA` (`19 °C`) and then **flattens at `-219 to -224 pA` across `20–24 °C`**. This matches `AD8220` JFET input bias current `I_b` (which doubles every `10 °C`, rising from `< 1 pA` at `10 °C` toward `~10–25 pA` at `25 °C`) partially cancelling the negative `V_os` thermal drift on CH1 (`U21`).

---

## 5. `SHT31` vs `BME280` Cross-Validation Across `6.3–25.0 °C`

| Window | `T_sht` (°C) | `T_bme` (°C) | `dT = T_sht - T_bme` (°C) | `Δe = e_sht - e_bme` (hPa) | Temp-Comp `ΔRH_comp` (%RH) |
|---|---:|---:|---:|---:|---:|
| **Run 1 (`800 V`, `17.6 h`)** | — | — | `+3.21` | `+1.24` (`+22%`) | **`+6.6`** |
| **Run 2 (`0 V` no-load, `46.3 h`)** | `12.13 ± 1.74` | `9.72 ± 1.33` | `+2.41 ± 0.58` | `+0.86 ± 0.14` (`+16.7%`) | **`+6.01 ± 0.42`** |
| **Run 3 Night (`01–07h`, `6.0 h`)** | `10.09 ± 0.90` | `8.66 ± 0.71` | `+1.43 ± 0.30` | `+0.78 ± 0.06` (`+16.8%`) | **`+6.91 ± 0.29`** |
| **Run 3 Day (`10–15h`, `5.0 h`)** | `19.72 ± 1.23` | `18.40 ± 1.58` | `+1.32 ± 0.89` | `+1.55 ± 0.22` (`+28.4%`) | **`+7.32 ± 0.78`** |
| **Run 3 Tail (`16:22–17:34`, `1.2 h`)** | `23.80 ± 0.79` | `20.41 ± 0.75` | **`+3.39 ± 0.42`** | `+2.34 ± 0.15` (`+37.5%`) | **`+9.77 ± 0.45`** |

1. **Fixed Additive RH Offset Proven:** Between Run 3 Night (`8.7 °C`) and Day (`18.4 °C`), saturation vapor pressure nearly doubled, causing `Δe` to double (`+0.78 → +1.55 hPa`), while **`ΔRH_comp` stayed flat at `+6.9` to `+7.3 %RH`**. This rules out temperature-gradient artifacts and confirms a static **`~+7 %RH`** discrepancy (above the `±5 %RH` combined factory sum).
2. **Daytime `T_bme > T_sht` Inversions (`591` samples `dT < -0.5 °C`, min `-2.3 °C` at `15:18–15:22`):** Short `30–233 s` warm HVAC/sunlight bursts heated the low-thermal-mass external `BME280` breakout up to `24.8 °C` faster than the `jw_hvb` PCB (`21.5 °C`).

---

## 6. Forensic Audit of the `16:22–17:34` Bench-Activity Tail

- **Exact onset:** Zero glitches occurred for `21.64 h` (`18:43:29 → 16:22:00`, `max |ΔI| <= 37 pA`). Starting at **`2026-12-22 16:22:49`**, `16` distinct spike clusters fired:
  - **Cluster #1 (`16:22:49–16:23:35`):** Simultaneous peak at `16:23:02` with `I0 = +523 pA` (`|ΔI0| = 566 pA`), `I1 = +620 pA` (`|ΔI1| = 683 pA`), while `V0/V1` shifted `< 5 mV`.
  - **Cluster #2 (`16:25:03–16:26:20`):** Bipolar swings `I0 = [-198, +227] pA`, `I1 = [-239, +128] pA`.
  - **Clusters #3–#16 (`16:29–17:34`):** Intermittent common-mode `40–113 pA` pulses until reboot at `17:34:47`.
- **Thermal corroboration:** Over `16:20–16:35`, `dT (T_sht - T_bme)` stepped from `+0.30 °C` to **`+3.71 °C`** (settling at `+3.39 °C`) while `V0/V1` HVAC oscillations dropped `~2×` — proving physical handling/covering of the board (reducing convective cooling of `SHT31` and damping ambient drafts while human proximity/triboelectric motion coupled capacitively into the unshielded `1G/2G` HV leads).

---

## 7. Actionable Engineering Takeaways

1. **OK3568-C Appliance Deployment Cleared for Long-Term Field Operation:** `/dev/ttyS4` + Waveshare isolated TTL-to-RS485 + NVMe `/data/psb` WAL SQLite introduces **zero polling instability and zero analog noise degradation** relative to `home-pc` (validating [`docs/guide/ok3568-buildroot-deployment.md`](../guide/ok3568-buildroot-deployment.md)).
2. **Rev C `C0G` Replacement Strongly Validated:** Replacing `C27–C29`/`C95–C97` (`3×15 nF X7R`) with `1 nF 3 kV C0G` (`C692320` in [`ref/jw_hvb/negative_hv_and_rev_c_modification_guide.zh.md`](../../ref/jw_hvb/negative_hv_and_rev_c_modification_guide.zh.md)) removes both the `±50 mV` off-state voltage swings and the load-coupled `±50 pA` pyroelectric current transients.
3. **Shielding / Enclosure Guidance for Sub-nA Measurements:** Even a passive draft shield cuts `dT/dt` pyroelectric swings by `~2×` (as seen after `16:22`), and keeping personnel/cables grounded or shielded prevents `±500 pA` electrostatic spikes on high-impedance `GΩ` return leads.
4. **Next Lab Verification:** Complete the planned **`NaCl` saturated slurry (`75.5 %RH`)** + dry-gas tie-breaker to determine whether `SHT31` (`+`) or `BME280` (`-`) carries the confirmed `~7 %RH` offset before sealing `BME280` inside the Micromegas chamber.
