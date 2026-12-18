# PSB Current Drift Statistical Analysis Report — `home_jw_hvb`

## 1. Run Overview & Data Audit

- **Board**: `home_jw_hvb` (`board_pk=1`, `variant_id=1`, `hw_revision=1`, `I_LSB=1.0e-10 A`)
- **Time Window (UTC)**: `2026-12-17T09:40:08.413000+00:00` → `2026-12-18T03:46:55.705000+00:00` (**18.11 h**)
- **Aligned 1 Hz Samples**: 65,200 kept / 82,706 total (17,506 filtered by status/ramp/target)
- **Uniform Resampling**: `dt = 60 s`, 1087 valid bins (startup `< 2.0 h`, steady-state `>= 2.0 h`)

### 1.1 Environmental Span (Valid Resampled Bins)

| Variable | Min | Max | Span | Mean ± SD |
|---|---:|---:|---:|---:|
| T_ext (BME280) (°C) | 9.20 | 20.82 | 11.62 | 13.18 ± 2.58 |
| T_brd (SHT31) (°C) | 13.44 | 21.90 | 8.46 | 16.39 ± 1.82 |
| dT = T_brd - T_ext (°C) | -0.21 | 4.84 | 5.05 | 3.21 ± 0.92 |
| RH_ext (%RH) | 24.29 | 46.50 | 22.21 | 37.31 ± 4.27 |
| e_ext (vapor press.) (hPa) | 5.15 | 6.61 | 1.46 | 5.60 ± 0.34 |
| Dew Margin (T - Td) (°C) | 10.89 | 21.16 | 10.28 | 14.40 ± 1.97 |
| P_ext (hPa) | 1025.10 | 1031.03 | 5.93 | 1027.53 ± 1.56 |

### 1.2 Sentinel Dropout Audit

| Signal | Dropouts | Fraction | Median Interval (s) | IQR (s) |
|---|---:|---:|---:|---:|
| `board_temp_c` | 78 | 0.120% | 735.1 | 102.0 |
| `board_rh_pct` | 78 | 0.120% | 735.1 | 102.0 |
| `ext_temp_c` | 0 | 0.000% | N/A | N/A |
| `ext_rh_pct` | 0 | 0.000% | N/A | N/A |
| `ext_press_hpa` | 0 | 0.000% | N/A | N/A |

### 1.3 Quantization Dither Gate (`sigma_hf / LSB >= 0.5`)

| Signal | LSB | Unique Levels | Mode Fraction | `sigma_hf / LSB` | Status |
|---|---:|---:|---:|---:|---|
| `board_temp_c` | 0.1 degC | 89 | 7.1% | 0.275 | **UNDER-DITHERED** |
| `board_rh_pct` | 0.1 %RH | 120 | 2.5% | 0.389 | **UNDER-DITHERED** |
| `ext_temp_c` | 0.1 degC | 123 | 4.5% | 0.154 | **UNDER-DITHERED** |
| `ext_rh_pct` | 0.1 %RH | 229 | 2.2% | 0.445 | **UNDER-DITHERED** |
| `ext_press_hpa` | 0.1 hPa | 61 | 6.8% | 0.073 | **UNDER-DITHERED** |
| `ch0_v_v` | 0.1 V | 3 | 66.4% | 0.145 | **UNDER-DITHERED** |
| `ch0_i_a` | 1e-10 A | 13 | 51.4% | 0.381 | **UNDER-DITHERED** |
| `ch1_v_v` | 0.1 V | 4 | 91.2% | 0.146 | **UNDER-DITHERED** |
| `ch1_i_a` | 1e-10 A | 7 | 69.2% | 0.357 | **UNDER-DITHERED** |

> **Gate Action**: Measured voltage `V` is under-dithered (`sigma_hf/LSB < 0.5`). Do **not** form apparent conductance `G = I / V` from 0.1 V quantized registers; all regressions below use relative current drift `dI / I_ref` (ppm).

## 2. Feature Orthogonalization & Multicollinearity (VIF)

- **Raw Collinear Set** `['T_ext', 'T_brd', 'RH_ext', 'P_ext', 't_hr']`: max VIF = **40.79**, condition number = 16.8
- **Orthogonalized Set** `['T_ext', 'dT_brd_ext', 'e_ext', 'P_ext', 't_hr']`: max VIF = **8.19**, condition number = 7.7

| Orthogonal Feature | VIF |
|---|---:|
| `T_ext` | 7.11 |
| `dT_brd_ext` | 6.64 |
| `e_ext` | 3.48 |
| `P_ext` | 8.19 |
| `t_hr` | 5.02 |

## 3. Channel-by-Channel Statistical & Dynamic Results

### 3.1 Channel 0 (`I_ref = 814.21 nA`)

- **Startup Relaxation (`t < 2.0 h`)**: total change = **555.6 ppm**, tau = 0.40 h, $R^2$ = 0.925 (n=120)
- **Steady-State Spread (`t >= 2.0 h`)**: SD = 66.0 ppm, peak-to-peak = 425.8 ppm
- **Autocorrelation Diagnostic**: OLS DW = 0.232 (rho1 = 0.883) → Prais-Winsten AR(1) rho = **0.931**, transformed DW = **2.228** (rho1 = -0.117)

#### Steady-State Regression Comparison (Orthogonal Features)

| Feature | Full PW-GLS | Steady PW-GLS (95% CI) | PW p-val | Steady HAC-OLS (95% CI) | HAC p-val |
|---|---:|---:|---:|---:|---:|
| `T_ext` | +10.23 | **+18.43** [+12.60, +24.27] | 8.51e-10 | -5.10 [-11.17, +0.97] | 0.0996 |
| `dT_brd_ext` | -5.43 | **+7.24** [-2.74, +17.22] | 0.1549 | -28.71 [-46.49, -10.94] | 0.0016 |
| `e_ext` | -70.40 | **-42.42** [-77.22, -7.61] | 0.0170 | -64.49 [-99.48, -29.50] | 0.0003 |
| `P_ext` | -25.34 | **-15.70** [-29.37, -2.04] | 0.0244 | -4.94 [-14.93, +5.05] | 0.3323 |
| `t_hr` | +26.40 | **+11.89** [+6.85, +16.93] | 4.20e-06 | +14.30 [+11.59, +17.00] | 5.09e-24 |

#### Multi-Scale Differencing (`dI/dT_ext` & `dI/de_ext`, Newey-West HAC)

| Horizon (min) | `T_ext` (ppm/°C) | p-val | `dT_brd_ext` (ppm/°C) | `e_ext` (ppm/hPa) | p-val |
|---:|---:|---:|---:|---:|---:|
| 1 | +24.79 ± 3.38 | 5.04e-13 | +14.37 ± 5.23 | -7.42 ± 19.70 | 0.7066 |
| 5 | +15.82 ± 3.80 | 3.42e-05 | -1.15 ± 7.17 | -8.86 ± 30.19 | 0.7693 |
| 15 | +3.39 ± 4.52 | 0.4536 | -18.38 ± 8.67 | -33.36 ± 39.67 | 0.4006 |
| 30 | -6.69 ± 4.42 | 0.1304 | -37.96 ± 11.40 | -58.38 ± 35.23 | 0.0978 |
| 60 | -8.62 ± 5.82 | 0.1385 | -36.53 ± 16.97 | -44.15 ± 34.37 | 0.1993 |

#### Sub-Period Stability & Thermal Hysteresis

- **block_1** (`2.0–10.0 h`, n=483): `T_ext` = +18.31 ± 6.24 ppm/°C (p=0.0035), `e_ext` = -13.36 ± 49.01 ppm/hPa (p=0.7853)
- **block_2** (`10.1–18.1 h`, n=484): `T_ext` = +23.11 ± 3.65 ppm/°C (p=5.82e-10), `e_ext` = -5.89 ± 22.56 ppm/hPa (p=0.7940)
- **Out-of-Sample Validation (block_1 → block_2)**: OOS RMSE = **103.0 ppm** vs raw block_2 SD = 45.1 ppm (OOS $R^2$ = **-4.228**)
- **Thermal Hysteresis**: cooling n=502, warming n=445, slope diff (warm - cool) = 7.16 ± 4.73 ppm/°C (p=0.1300), residual level offset = 14.7 ppm

#### Dynamic Lag Identification (Pre-Whitened CCF, DLM Step Response, Granger)

- **Pre-Whitened CCF (`T_ext -> I`, AR(2))**: peak causal lag = **0 steps** (r = +0.208, 95% band = ±0.063); significant causal lags = `[0, 5, 9, 19, 20]`; anti-causal lags = `[-12, -11, -9]`
- **Granger Causality (order=5)**: `T_ext -> I`: F=15.11, p=2.66e-14 (reverse `I -> T_ext`: F=0.87, p=0.5002); `e_ext -> I`: F=0.95, p=0.4485

| DLM Horizon (min) | Cumulative Step Response (ppm/°C) | 95% HAC CI |
|---:|---:|---:|
| 0 | **+25.03** | [+18.28, +31.77] |
| 2 | **+24.98** | [+18.10, +31.86] |
| 5 | **+12.57** | [+4.05, +21.10] |
| 10 | **+7.84** | [-4.22, +19.90] |
| 20 | **-7.39** | [-26.91, +12.13] |
| 30 | **-10.86** | [-32.83, +11.10] |

### 3.2 Channel 1 (`I_ref = 416.23 nA`)

- **Startup Relaxation (`t < 2.0 h`)**: total change = **-71.1 ppm**, tau = 0.38 h, $R^2$ = 0.303 (n=120)
- **Steady-State Spread (`t >= 2.0 h`)**: SD = 74.3 ppm, peak-to-peak = 332.3 ppm
- **Autocorrelation Diagnostic**: OLS DW = 0.326 (rho1 = 0.837) → Prais-Winsten AR(1) rho = **0.875**, transformed DW = **2.274** (rho1 = -0.139)

#### Steady-State Regression Comparison (Orthogonal Features)

| Feature | Full PW-GLS | Steady PW-GLS (95% CI) | PW p-val | Steady HAC-OLS (95% CI) | HAC p-val |
|---|---:|---:|---:|---:|---:|
| `T_ext` | +22.77 | **+27.54** [+22.26, +32.82] | 2.02e-23 | +35.93 [+31.35, +40.50] | 4.75e-48 |
| `dT_brd_ext` | +4.58 | **+6.13** [-3.48, +15.74] | 0.2108 | +16.44 [+2.18, +30.71] | 0.0239 |
| `e_ext` | -98.46 | **-109.66** [-139.25, -80.08] | 7.24e-13 | -185.85 [-208.70, -163.00] | 4.88e-51 |
| `P_ext` | -5.78 | **-3.46** [-13.88, +6.96] | 0.5148 | +5.67 [-1.72, +13.05] | 0.1323 |
| `t_hr` | +10.93 | **+7.03** [+3.72, +10.34] | 3.39e-05 | +5.23 [+3.38, +7.07] | 3.75e-08 |

#### Multi-Scale Differencing (`dI/dT_ext` & `dI/de_ext`, Newey-West HAC)

| Horizon (min) | `T_ext` (ppm/°C) | p-val | `dT_brd_ext` (ppm/°C) | `e_ext` (ppm/hPa) | p-val |
|---:|---:|---:|---:|---:|---:|
| 1 | +26.41 ± 4.10 | 1.84e-10 | +4.06 ± 6.34 | -20.24 ± 27.29 | 0.4584 |
| 5 | +40.01 ± 3.53 | 5.25e-28 | +29.33 ± 5.98 | -50.80 ± 31.75 | 0.1099 |
| 15 | +38.59 ± 4.17 | 1.50e-19 | +28.17 ± 7.54 | -53.22 ± 41.04 | 0.1951 |
| 30 | +37.89 ± 4.05 | 5.76e-20 | +23.60 ± 9.99 | -111.72 ± 38.57 | 0.0039 |
| 60 | +37.38 ± 4.32 | 2.40e-17 | +17.88 ± 10.09 | -157.90 ± 32.55 | 1.44e-06 |

#### Sub-Period Stability & Thermal Hysteresis

- **block_1** (`2.0–10.0 h`, n=483): `T_ext` = +20.84 ± 5.75 ppm/°C (p=0.0003), `e_ext` = +53.22 ± 45.42 ppm/hPa (p=0.2418)
- **block_2** (`10.1–18.1 h`, n=484): `T_ext` = +31.55 ± 3.40 ppm/°C (p=6.34e-19), `e_ext` = -97.88 ± 20.28 ppm/hPa (p=1.87e-06)
- **Out-of-Sample Validation (block_1 → block_2)**: OOS RMSE = **211.0 ppm** vs raw block_2 SD = 75.8 ppm (OOS $R^2$ = **-6.760**)
- **Thermal Hysteresis**: cooling n=502, warming n=445, slope diff (warm - cool) = 8.04 ± 4.22 ppm/°C (p=0.0568), residual level offset = 5.1 ppm

#### Dynamic Lag Identification (Pre-Whitened CCF, DLM Step Response, Granger)

- **Pre-Whitened CCF (`T_ext -> I`, AR(2))**: peak causal lag = **0 steps** (r = +0.262, 95% band = ±0.063); significant causal lags = `[0, 1, 5, 10, 23]`; anti-causal lags = `[-26, -16, -11, -9, -7]`
- **Granger Causality (order=5)**: `T_ext -> I`: F=35.33, p=3.22e-33 (reverse `I -> T_ext`: F=2.12, p=0.0607); `e_ext -> I`: F=0.67, p=0.6434

| DLM Horizon (min) | Cumulative Step Response (ppm/°C) | 95% HAC CI |
|---:|---:|---:|
| 0 | **+18.89** | [+10.08, +27.71] |
| 2 | **+31.21** | [+22.80, +39.61] |
| 5 | **+33.64** | [+24.45, +42.83] |
| 10 | **+36.10** | [+23.23, +48.97] |
| 20 | **+35.47** | [+16.81, +54.13] |
| 30 | **+35.00** | [+12.91, +57.08] |

## 4. Cross-Channel Differential Analysis (`ch0/ch1`)

Steady-state Prais-Winsten AR(1) GLS on `ch0/ch1` (cancels common-mode supply/ambient effects): `T_ext` = **-10.29 ± 3.86 ppm/°C** (p=0.0078), `dT_brd_ext` = -0.43 ± 6.76 ppm/°C, `e_ext` = +37.10 ± 22.39 ppm/hPa (p=0.0979), `t_hr` = +5.87 ± 2.84 ppm/h.

## 5. Scientific Diagnostic Figures

### Figure 1 — Full-window aligned telemetry overview (current drift, HV voltage quantization, ambient/board temperatures & gradient, RH vs. water vapor pressure, and barometric pressure).

![Figure 1 — Full-window aligned telemetry overview (current drift, HV voltage quantization, ambient/board temperatures & gradient, RH vs. water vapor pressure, and barometric pressure).](01_overview_timeseries.png)

### Figure 2 — High-resolution physical mechanism zoom: startup relaxation (0–3 h) vs. rapid thermal ramp showing fast load response and slow HV pullback.

![Figure 2 — High-resolution physical mechanism zoom: startup relaxation (0–3 h) vs. rapid thermal ramp showing fast load response and slow HV pullback.](02_startup_and_ramp_mechanisms.png)

### Figure 3 — Theoretical component drift budget at 800 V (ΔT = 10 °C vs. 1 LSB) and steady-state environmental collinearity matrix with VIF orthogonalization.

![Figure 3 — Theoretical component drift budget at 800 V (ΔT = 10 °C vs. 1 LSB) and steady-state environmental collinearity matrix with VIF orthogonalization.](03_error_budget_and_collinearity.png)

### Figure 4 — Quantization dither gate (1 Hz voltage & current LSB distributions) and on-board SHT31 periodic sentinel dropout audit.

![Figure 4 — Quantization dither gate (1 Hz voltage & current LSB distributions) and on-board SHT31 periodic sentinel dropout audit.](04_audit_quantization_sentinels.png)

### Figure 5 — Steady-state partial residual (added-variable) decomposition isolating T_ext, dT, water vapor pressure e_ext, and elapsed time t_hr.

![Figure 5 — Steady-state partial residual (added-variable) decomposition isolating T_ext, dT, water vapor pressure e_ext, and elapsed time t_hr.](05_partial_residual_decomposition.png)

### Figure 6 — Sensitivity forest plot comparing Full PW-GLS, Steady PW-GLS, Steady HAC-OLS, sub-period blocks, and cooling/warming regimes (95% CI).

![Figure 6 — Sensitivity forest plot comparing Full PW-GLS, Steady PW-GLS, Steady HAC-OLS, sub-period blocks, and cooling/warming regimes (95% CI).](06_regression_forest_comparison.png)

### Figure 7 — Dynamic lag identification: pre-whitened CCF (T_ext vs. e_ext), DLM impulse response weights h_k, and cumulative step response (+1 °C).

![Figure 7 — Dynamic lag identification: pre-whitened CCF (T_ext vs. e_ext), DLM impulse response weights h_k, and cumulative step response (+1 °C).](07_dynamics_ccf_dlm.png)

### Figure 8 — Multi-scale differencing (1–60 min), cooling-vs-warming thermal hysteresis scatter, and OLS vs. PW-GLS residual ACF whitening.

![Figure 8 — Multi-scale differencing (1–60 min), cooling-vs-warming thermal hysteresis scatter, and OLS vs. PW-GLS residual ACF whitening.](08_multiscale_hysteresis_residuals.png)

### Figure 9 — Time-domain factor decomposition and out-of-sample validation (block_1 → block_2) demonstrating why naive offline regression fails out-of-sample.

![Figure 9 — Time-domain factor decomposition and out-of-sample validation (block_1 → block_2) demonstrating why naive offline regression fails out-of-sample.](09_signal_decomposition_and_oos.png)

### Figure 10 — Cross-channel differential analysis (CH0/CH1 ratio) separating common-mode slow drift from differential load-resistor TCR mismatch.

![Figure 10 — Cross-channel differential analysis (CH0/CH1 ratio) separating common-mode slow drift from differential load-resistor TCR mismatch.](10_cross_channel_differential.png)

### Figure 11 — Environmental sensor cross-validation (BME280 vs. SHT31): water vapor pressure tracking, additive RH offset signature, and independence from PCB thermal gradient dT.

![Figure 11 — Environmental sensor cross-validation (BME280 vs. SHT31): water vapor pressure tracking, additive RH offset signature, and independence from PCB thermal gradient dT.](11_sensor_cross_validation.png)

