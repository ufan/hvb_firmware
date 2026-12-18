# PSB Current-Drift Statistical Analysis Toolkit (`tools/analysis/`)

Reusable statistical analysis workflow for characterizing temperature, humidity (water vapor partial pressure), thermal gradient, barometric pressure, startup relaxation, and dynamic lag effects in `psb_monitor` SQLite telemetry (`jw_hvb` / `jw_lvb`).

## Dependencies

Requires only standard scientific Python packages (no `pandas` or `statsmodels` required):
- Python 3.10+
- `numpy`, `scipy`, `matplotlib`

## Quick Start

```bash
python3 tools/analysis/run_drift_analysis.py \
  --db /home/yong/psb_monitor/psb_monitor.sqlite \
  --board-id home_jw_hvb \
  --min-target-v 790 \
  --startup-hours 2.0 \
  --out-dir /tmp/drift_report
```

The database is always opened strictly **read-only** via SQLite URI `mode=ro` so a live `psb-monitor` / `psb-svc` writer is never blocked.

## Analysis Pipeline

1. **Read-Only Ingestion & Data Audit (`drift_analysis/ingest.py`)**
   - Joins `board_samples` and `channel_samples` on aligned timestamps, filtering offline/fault/stale/ramping rows.
   - **Sentinel Audit**: Detects and masks invalid environment sentinels (`-32768` for temperature, `65535` for RH/pressure, and `ext_status` invalid/fault bits) and reports inter-dropout interval statistics (e.g., periodic SHT31 glitches).
   - **Quantization Dither Gate**: Evaluates high-frequency noise relative to register LSB (`sigma_hf / LSB`). Flags under-dithered channels (`< 0.5`) so ratios such as `G = I / V` are not spuriously formed from quantized `0.1 V` registers.
2. **Thermodynamic Features & Multicollinearity (`drift_analysis/features.py`)**
   - Resamples onto a uniform `dt_s` grid (default `60 s`), masking low-coverage bins and interpolating only short interior gaps (`<= 2` bins).
   - Computes water vapor partial pressure `e_ext` and dew point via WMO Magnus-Tetens equations to decouple moisture from temperature-driven RH changes.
   - Orthogonalizes collinear predictors `(T_ext, T_brd, RH_ext, P_ext, t_hr)` into `(T_ext, dT_brd_ext, e_ext, P_ext, t_hr)` and reports VIF and condition number before and after.
3. **Autocorrelation-Safe Regressions & Regime Validation (`drift_analysis/stats.py`)**
   - Splits startup (`t < startup_hours`) vs steady-state (`t >= startup_hours`) and fits an exponential startup relaxation curve.
   - Runs **Prais-Winsten AR(1) GLS** (retaining the first observation), **Newey-West HAC-OLS** (Bartlett kernel), and standard OLS (for DW/rho1 contrast).
   - Runs **multi-scale differencing** (`h = 1, 5, 15, 30, 60` min with HAC lag `>= h`), **sub-period split-half out-of-sample validation**, and **cooling vs warming thermal hysteresis** tests.
4. **Dynamic Lag Identification (`drift_analysis/dynamics.py`)**
   - **Pre-Whitened CCF**: Fits AR(p) by BIC on first-differenced driver `dx`, applies the identical filter to `dx` and `dy`, and tests causal vs anti-causal lags against Bartlett 95% bands.
   - **Distributed Lag Model (DLM)**: Estimates finite first-differenced DLM with Newey-West HAC covariance and computes the cumulative step response `S(h)` with exact 95% CI from `0` to `max_lag` steps.
   - **Bidirectional Granger Causality**: F-test on stationary first differences (`x -> y` and reverse `y -> x`).
5. **Outputs (`drift_analysis/report.py`, `drift_analysis/plotting.py`)**
   - `analysis_report.md`: Human-readable Markdown report with audit tables, regression comparisons, dynamic lag milestones, and cross-channel ratio results.
   - `analysis_report.json`: Complete machine-readable results.
   - Diagnostic PNG figures (`01_overview_timeseries.png` through `05_multiscale_hysteresis_residuals.png`; disable with `--no-plots`).

## Running Unit Tests

```bash
python3 -m unittest discover -s tools/analysis/tests -v
```
