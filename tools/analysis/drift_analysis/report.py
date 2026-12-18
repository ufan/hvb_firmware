# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""End-to-end drift analysis orchestration and JSON/Markdown report generation."""

from __future__ import annotations

import base64
from dataclasses import asdict
from datetime import datetime, timezone
import html as html_lib
import json
from pathlib import Path
import re
from typing import Any, Dict, List, Optional, Sequence

import numpy as np

from .dynamics import (
    CcfResult,
    DlmResult,
    GrangerResult,
    fit_dlm,
    granger_causality_test,
    prewhitened_ccf,
)
from .features import (
    ORTHOGONAL_FEATURES,
    RAW_COLLINEAR_FEATURES,
    ResampledFrame,
    VifDiagnostics,
    compute_vif,
    resample_dataset,
)
from .ingest import TelemetryDataset, load_telemetry
from .plotting import generate_all_plots
from .stats import (
    HysteresisResult,
    MultiscaleDiffResult,
    RegressionResult,
    RelaxationFit,
    SubperiodValidationResult,
    fit_multiscale_diff,
    fit_newey_west,
    fit_ols,
    fit_prais_winsten,
    fit_startup_relaxation,
    hysteresis_analysis,
    subperiod_validation,
)


def _json_safe(obj: Any) -> Any:
    """Recursively convert numpy types and NaNs into valid JSON values."""
    if isinstance(obj, dict):
        return {str(k): _json_safe(v) for k, v in obj.items()}
    if isinstance(obj, (list, tuple)):
        return [_json_safe(v) for v in obj]
    if isinstance(obj, np.ndarray):
        return [_json_safe(v) for v in obj.tolist()]
    if isinstance(obj, (np.floating, float)):
        val = float(obj)
        return None if not np.isfinite(val) else val
    if isinstance(obj, (np.integer, int)):
        return int(obj)
    if isinstance(obj, (np.bool_, bool)):
        return bool(obj)
    return obj


def _reg_to_dict(reg: Optional[RegressionResult]) -> Optional[Dict[str, Any]]:
    if reg is None:
        return None
    return {
        "method": reg.method,
        "n_obs": reg.n_obs,
        "df_resid": reg.df_resid,
        "r2": reg.r2,
        "adj_r2": reg.adj_r2,
        "resid_std": reg.resid_std,
        "durbin_watson": reg.durbin_watson,
        "resid_rho1": reg.resid_rho1,
        "ar1_rho": reg.ar1_rho,
        "hac_max_lag": reg.hac_max_lag,
        "n_iter": reg.n_iter,
        "coefs": {k: asdict(v) for k, v in reg.coefs.items()},
    }


def _ccf_to_dict(ccf: CcfResult) -> Dict[str, Any]:
    return {
        "driver_name": ccf.driver_name,
        "ar_order": ccf.ar_order,
        "n_eff": ccf.n_eff,
        "conf_95": ccf.conf_95,
        "peak_causal_lag": ccf.peak_causal_lag,
        "peak_causal_ccf": ccf.peak_causal_ccf,
        "significant_causal_lags": ccf.significant_causal_lags,
        "significant_anticausal_lags": ccf.significant_anticausal_lags,
        "lags": ccf.lags.tolist(),
        "ccf": ccf.ccf.tolist(),
    }


def _dlm_to_dict(dlm: DlmResult) -> Dict[str, Any]:
    return {
        "driver_name": dlm.driver_name,
        "control_names": dlm.control_names,
        "max_lag": dlm.max_lag,
        "dt_s": dlm.dt_s,
        "n_obs": dlm.n_obs,
        "df_resid": dlm.df_resid,
        "hac_max_lag": dlm.hac_max_lag,
        "r2": dlm.r2,
        "milestones": dlm.milestone_summary(),
        "lag_min": dlm.lag_min.tolist(),
        "weights": dlm.weights.tolist(),
        "weight_se": dlm.weight_se.tolist(),
        "cum_response": dlm.cum_response.tolist(),
        "cum_se": dlm.cum_se.tolist(),
        "cum_ci_low": dlm.cum_ci_low.tolist(),
        "cum_ci_high": dlm.cum_ci_high.tolist(),
    }


def _analyze_series(
    frame: ResampledFrame,
    y_ppm: np.ndarray,
    startup_hours: float,
    dlm_max_lag: int,
    granger_order: int,
    multiscale_horizons: Sequence[int],
) -> Dict[str, Any]:
    """Run the full statistical & dynamic battery on a single drift series (ppm)."""
    valid = frame.valid_mask & np.isfinite(y_ppm)
    ss_mask = valid & (frame.t_hr >= startup_hours)
    st_mask = valid & (frame.t_hr < startup_hours)

    # Fallback if total run is shorter than startup_hours + 30 bins
    effective_startup = startup_hours
    if int(np.sum(ss_mask)) < 30:
        ss_mask = valid
        effective_startup = 0.0

    full_idx = np.flatnonzero(valid)
    ss_idx = np.flatnonzero(ss_mask)

    X_full = frame.feature_matrix(ORTHOGONAL_FEATURES, mask=valid)
    y_full = y_ppm[valid]

    X_ss = frame.feature_matrix(ORTHOGONAL_FEATURES, mask=ss_mask)
    y_ss = y_ppm[ss_mask]
    t_ss = frame.t_hr[ss_mask]

    full_pw = fit_prais_winsten(y_full, X_full, ORTHOGONAL_FEATURES, time_idx=full_idx)
    steady_ols = fit_ols(y_ss, X_ss, ORTHOGONAL_FEATURES)
    steady_nw = fit_newey_west(y_ss, X_ss, ORTHOGONAL_FEATURES, time_idx=ss_idx)
    steady_pw = fit_prais_winsten(y_ss, X_ss, ORTHOGONAL_FEATURES, time_idx=ss_idx)

    relaxation = fit_startup_relaxation(frame.t_hr[st_mask], y_ppm[st_mask]) if np.any(st_mask) else RelaxationFit(
        converged=False,
        n_obs=0,
        amplitude_ppm=float("nan"),
        tau_hr=float("nan"),
        asymptote_ppm=float("nan"),
        total_change_ppm=float("nan"),
        r2=float("nan"),
        rmse_ppm=float("nan"),
    )

    ms_results = fit_multiscale_diff(
        y_ss,
        X_ss,
        ORTHOGONAL_FEATURES,
        horizons=multiscale_horizons,
        dt_s=frame.dt_s,
        time_idx=ss_idx,
    )
    subperiod = subperiod_validation(t_ss, y_ss, X_ss, ORTHOGONAL_FEATURES, n_blocks=2, time_idx=ss_idx)
    hyst = hysteresis_analysis(
        y_ss,
        X_ss,
        ORTHOGONAL_FEATURES,
        temp_col="T_ext",
        dt_s=frame.dt_s,
        time_idx=ss_idx,
    )

    # Dynamic lag identification on uniform steady-state grid (preserving NaNs at gaps
    # so first differences and lag alignments never bridge across missing intervals)
    g0, g1 = int(ss_idx[0]), int(ss_idx[-1]) + 1
    ss_grid_valid = ss_mask[g0:g1]
    y_ss_grid = np.where(ss_grid_valid, y_ppm[g0:g1], np.nan)
    T_ss_grid = np.where(ss_grid_valid, frame.T_ext[g0:g1], np.nan)
    dT_ss_grid = np.where(ss_grid_valid, frame.dT_brd_ext[g0:g1], np.nan)
    e_ss_grid = np.where(ss_grid_valid, frame.e_ext[g0:g1], np.nan)
    P_ss_grid = np.where(ss_grid_valid, frame.P_ext[g0:g1], np.nan)

    eff_max_lag = min(dlm_max_lag, max(5, len(y_ss) // 6))
    eff_granger_order = min(granger_order, max(1, (len(y_ss) - 10) // 3))
    ccf_T = prewhitened_ccf(T_ss_grid, y_ss_grid, driver_name="T_ext", max_lag=eff_max_lag)
    ccf_dT = prewhitened_ccf(dT_ss_grid, y_ss_grid, driver_name="dT_brd_ext", max_lag=eff_max_lag)
    ccf_e = prewhitened_ccf(e_ss_grid, y_ss_grid, driver_name="e_ext", max_lag=eff_max_lag)

    controls_ss = np.column_stack([dT_ss_grid, e_ss_grid, P_ss_grid])
    dlm_T = fit_dlm(
        y_ss_grid,
        T_ss_grid,
        driver_name="T_ext",
        controls=controls_ss,
        control_names=["dT_brd_ext", "e_ext", "P_ext"],
        max_lag=eff_max_lag,
        dt_s=frame.dt_s,
    )
    granger_T = granger_causality_test(T_ss_grid, y_ss_grid, driver_name="T_ext", order=eff_granger_order)
    granger_e = granger_causality_test(e_ss_grid, y_ss_grid, driver_name="e_ext", order=eff_granger_order)

    return {
        "effective_startup_hours": effective_startup,
        "n_full": int(len(y_full)),
        "n_steady": int(len(y_ss)),
        "y_full_range_ppm": float(np.max(y_full) - np.min(y_full)),
        "y_steady_std_ppm": float(np.std(y_ss, ddof=1)),
        "y_steady_range_ppm": float(np.max(y_ss) - np.min(y_ss)),
        "relaxation": relaxation,
        "full_pw": full_pw,
        "steady_ols": steady_ols,
        "steady_nw": steady_nw,
        "steady_pw": steady_pw,
        "multiscale": ms_results,
        "subperiod": subperiod,
        "hysteresis": hyst,
        "ccf_T_ext": ccf_T,
        "ccf_dT_brd_ext": ccf_dT,
        "ccf_e_ext": ccf_e,
        "dlm_T_ext": dlm_T,
        "granger_T_ext": granger_T,
        "granger_e_ext": granger_e,
    }


def _fmt(val: Optional[float], digits: int = 2) -> str:
    if val is None or not np.isfinite(val):
        return "N/A"
    return f"{val:.{digits}f}"


def _fmt_p(p: Optional[float]) -> str:
    if p is None or not np.isfinite(p):
        return "N/A"
    if p < 1e-4:
        return f"{p:.2e}"
    return f"{p:.4f}"


def render_markdown_report(
    ds: TelemetryDataset,
    frame: ResampledFrame,
    vif_raw: VifDiagnostics,
    vif_orth: VifDiagnostics,
    ch_results: Dict[int, Dict[str, Any]],
    ratio_result: Optional[Dict[str, Any]],
    plot_files: List[str],
    startup_hours: float,
) -> str:
    """Render structured Markdown report from analysis results."""
    t0_iso = datetime.fromtimestamp(ds.ts_ms[0] / 1000.0, tz=timezone.utc).isoformat()
    t1_iso = datetime.fromtimestamp(ds.ts_ms[-1] / 1000.0, tz=timezone.utc).isoformat()
    dur_hr = float(ds.t_rel_s[-1] / 3600.0)

    lines: List[str] = []
    lines.append(f"# PSB Current Drift Statistical Analysis Report — `{ds.board.board_id}`")
    lines.append("")
    lines.append("## 1. Run Overview & Data Audit")
    lines.append("")
    lines.append(f"- **Board**: `{ds.board.board_id}` (`board_pk={ds.board.board_pk}`, `variant_id={ds.board.variant_id}`, `hw_revision={ds.board.hw_revision}`, `I_LSB={ds.board.current_lsb_a:.1e} A`)")
    lines.append(f"- **Time Window (UTC)**: `{t0_iso}` → `{t1_iso}` (**{dur_hr:.2f} h**)")
    lines.append(
        f"- **Aligned 1 Hz Samples**: {ds.filter_summary['kept_samples']:,} kept / "
        f"{ds.filter_summary['total_aligned_samples']:,} total "
        f"({ds.filter_summary['filtered_out_samples']:,} filtered by status/ramp/target)"
    )
    lines.append(
        f"- **Uniform Resampling**: `dt = {frame.dt_s} s`, {int(np.sum(frame.valid_mask))} valid bins "
        f"(startup `< {startup_hours:.1f} h`, steady-state `>= {startup_hours:.1f} h`)"
    )
    lines.append("")

    # Environment summary
    vm = frame.valid_mask
    lines.append("### 1.1 Environmental Span (Valid Resampled Bins)")
    lines.append("")
    lines.append("| Variable | Min | Max | Span | Mean ± SD |")
    lines.append("|---|---:|---:|---:|---:|")
    for label, arr, unit in [
        ("T_ext (BME280)", frame.T_ext[vm], "°C"),
        ("T_brd (SHT31)", frame.T_brd[vm], "°C"),
        ("dT = T_brd - T_ext", frame.dT_brd_ext[vm], "°C"),
        ("RH_ext", frame.RH_ext[vm], "%RH"),
        ("e_ext (vapor press.)", frame.e_ext[vm], "hPa"),
        ("Dew Margin (T - Td)", frame.dew_margin_ext[vm], "°C"),
        ("P_ext", frame.P_ext[vm], "hPa"),
    ]:
        mn, mx, mu, sd = float(np.min(arr)), float(np.max(arr)), float(np.mean(arr)), float(np.std(arr, ddof=1))
        lines.append(f"| {label} ({unit}) | {mn:.2f} | {mx:.2f} | {mx - mn:.2f} | {mu:.2f} ± {sd:.2f} |")
    lines.append("")

    # Sentinel audit
    lines.append("### 1.2 Sentinel Dropout Audit")
    lines.append("")
    lines.append("| Signal | Dropouts | Fraction | Median Interval (s) | IQR (s) |")
    lines.append("|---|---:|---:|---:|---:|")
    for name, sa in ds.sentinel_audits.items():
        lines.append(
            f"| `{name}` | {sa.sentinel_count} | {sa.dropout_fraction*100:.3f}% | "
            f"{_fmt(sa.median_interval_s, 1)} | {_fmt(sa.iqr_interval_s, 1)} |"
        )
    lines.append("")

    # Quantization dither gate
    lines.append("### 1.3 Quantization Dither Gate (`sigma_hf / LSB >= 0.5`)")
    lines.append("")
    lines.append("| Signal | LSB | Unique Levels | Mode Fraction | `sigma_hf / LSB` | Status |")
    lines.append("|---|---:|---:|---:|---:|---|")
    under_dithered_v = False
    for name, qa in ds.quantization_audits.items():
        status = "**UNDER-DITHERED**" if qa.under_dithered else "OK"
        if name.endswith("_v_v") and qa.under_dithered:
            under_dithered_v = True
        lines.append(
            f"| `{name}` | {qa.lsb:g} {qa.unit} | {qa.unique_levels} | "
            f"{qa.mode_fraction*100:.1f}% | {_fmt(qa.dither_ratio, 3)} | {status} |"
        )
    if under_dithered_v:
        lines.append("")
        lines.append(
            "> **Gate Action**: Measured voltage `V` is under-dithered (`sigma_hf/LSB < 0.5`). "
            "Do **not** form apparent conductance `G = I / V` from 0.1 V quantized registers; "
            "all regressions below use relative current drift `dI / I_ref` (ppm)."
        )
    elif frame.ch_g_ppm:
        lines.append("")
        lines.append(
            "> **Gate Action (24-bit `RAW_ADC_*` Active)**: Measured voltage `V` and current `I` both pass "
            "the Widrow-Kollar dither gate (`sigma_hf/LSB >= 0.5`). True apparent conductance `G = I / V` "
            "and HV output drift `dV / V_ref` decomposition are enabled below!"
        )
    lines.append("")

    # VIF diagnostics
    lines.append("## 2. Feature Orthogonalization & Multicollinearity (VIF)")
    lines.append("")
    lines.append(
        f"- **Raw Collinear Set** `{list(RAW_COLLINEAR_FEATURES)}`: "
        f"max VIF = **{vif_raw.max_vif:.2f}**, condition number = {vif_raw.condition_number:.1f}"
    )
    lines.append(
        f"- **Orthogonalized Set** `{list(ORTHOGONAL_FEATURES)}`: "
        f"max VIF = **{vif_orth.max_vif:.2f}**, condition number = {vif_orth.condition_number:.1f}"
    )
    lines.append("")
    lines.append("| Orthogonal Feature | VIF |")
    lines.append("|---|---:|")
    for k, v in vif_orth.vifs.items():
        lines.append(f"| `{k}` | {v:.2f} |")
    lines.append("")

    # Per-channel sections
    lines.append("## 3. Channel-by-Channel Statistical & Dynamic Results")
    lines.append("")
    for ch in sorted(ch_results.keys()):
        res = ch_results[ch]
        pw: RegressionResult = res["steady_pw"]
        nw: RegressionResult = res["steady_nw"]
        ols: RegressionResult = res["steady_ols"]
        fpw: RegressionResult = res["full_pw"]
        rel: RelaxationFit = res["relaxation"]
        sub: SubperiodValidationResult = res["subperiod"]
        hyst: HysteresisResult = res["hysteresis"]
        ccf_T: CcfResult = res["ccf_T_ext"]
        dlm_T: DlmResult = res["dlm_T_ext"]
        gr_T: GrangerResult = res["granger_T_ext"]
        gr_e: GrangerResult = res["granger_e_ext"]

        lines.append(f"### 3.{ch + 1} Channel {ch} (`I_ref = {frame.ch_i_ref_a[ch]*1e9:.2f} nA`)")
        lines.append("")
        lines.append(
            f"- **Startup Relaxation (`t < {startup_hours:.1f} h`)**: "
            f"total change = **{_fmt(rel.total_change_ppm, 1)} ppm**, "
            f"tau = {_fmt(rel.tau_hr, 2)} h, $R^2$ = {_fmt(rel.r2, 3)} (n={rel.n_obs})"
        )
        lines.append(
            f"- **Steady-State Spread (`t >= {res['effective_startup_hours']:.1f} h`)**: "
            f"SD = {res['y_steady_std_ppm']:.1f} ppm, peak-to-peak = {res['y_steady_range_ppm']:.1f} ppm"
        )
        lines.append(
            f"- **Autocorrelation Diagnostic**: OLS DW = {ols.durbin_watson:.3f} (rho1 = {ols.resid_rho1:.3f}) → "
            f"Prais-Winsten AR(1) rho = **{pw.ar1_rho:.3f}**, transformed DW = **{pw.durbin_watson:.3f}** (rho1 = {pw.resid_rho1:.3f})"
        )
        lines.append("")
        lines.append("#### Steady-State Regression Comparison (Orthogonal Features)")
        lines.append("")
        lines.append("| Feature | Full PW-GLS | Steady PW-GLS (95% CI) | PW p-val | Steady HAC-OLS (95% CI) | HAC p-val |")
        lines.append("|---|---:|---:|---:|---:|---:|")
        for feat in ORTHOGONAL_FEATURES:
            cf = fpw.coefs[feat]
            cp = pw.coefs[feat]
            cn = nw.coefs[feat]
            lines.append(
                f"| `{feat}` | {cf.estimate:+.2f} | "
                f"**{cp.estimate:+.2f}** [{cp.ci_low:+.2f}, {cp.ci_high:+.2f}] | {_fmt_p(cp.p_value)} | "
                f"{cn.estimate:+.2f} [{cn.ci_low:+.2f}, {cn.ci_high:+.2f}] | {_fmt_p(cn.p_value)} |"
            )
        lines.append("")

        # Multi-scale differencing
        if res["multiscale"]:
            lines.append("#### Multi-Scale Differencing (`dI/dT_ext` & `dI/de_ext`, Newey-West HAC)")
            lines.append("")
            lines.append("| Horizon (min) | `T_ext` (ppm/°C) | p-val | `dT_brd_ext` (ppm/°C) | `e_ext` (ppm/hPa) | p-val |")
            lines.append("|---:|---:|---:|---:|---:|---:|")
            for m in res["multiscale"]:
                ct = m.reg.coefs["T_ext"]
                cd = m.reg.coefs["dT_brd_ext"]
                ce = m.reg.coefs["e_ext"]
                lines.append(
                    f"| {m.horizon_min:.0f} | {ct.estimate:+.2f} ± {ct.se:.2f} | {_fmt_p(ct.p_value)} | "
                    f"{cd.estimate:+.2f} ± {cd.se:.2f} | {ce.estimate:+.2f} ± {ce.se:.2f} | {_fmt_p(ce.p_value)} |"
                )
            lines.append("")

        # Sub-period & hysteresis
        lines.append("#### Sub-Period Stability & Thermal Hysteresis")
        lines.append("")
        for b_name, t_s, t_e, b_reg in sub.blocks:
            ct = b_reg.coefs["T_ext"]
            ce = b_reg.coefs["e_ext"]
            lines.append(
                f"- **{b_name}** (`{t_s:.1f}–{t_e:.1f} h`, n={b_reg.n_obs}): "
                f"`T_ext` = {ct.estimate:+.2f} ± {ct.se:.2f} ppm/°C (p={_fmt_p(ct.p_value)}), "
                f"`e_ext` = {ce.estimate:+.2f} ± {ce.se:.2f} ppm/hPa (p={_fmt_p(ce.p_value)})"
            )
        if sub.oos_rmse_ppm is not None:
            lines.append(
                f"- **Out-of-Sample Validation (block_1 → block_2)**: "
                f"OOS RMSE = **{sub.oos_rmse_ppm:.1f} ppm** vs raw block_2 SD = {_fmt(sub.baseline_std_ppm, 1)} ppm "
                f"(OOS $R^2$ = **{_fmt(sub.oos_r2, 3)}**)"
            )
        lines.append(
            f"- **Thermal Hysteresis**: cooling n={hyst.cooling_n}, warming n={hyst.warming_n}, "
            f"slope diff (warm - cool) = {_fmt(hyst.slope_diff_ppm_per_c, 2)} ± {_fmt(hyst.slope_diff_se, 2)} ppm/°C "
            f"(p={_fmt_p(hyst.slope_diff_p_value)}), residual level offset = {_fmt(hyst.residual_offset_ppm, 1)} ppm"
        )
        lines.append("")

        # Dynamics: CCF, DLM, Granger
        lines.append("#### Dynamic Lag Identification (Pre-Whitened CCF, DLM Step Response, Granger)")
        lines.append("")
        lines.append(
            f"- **Pre-Whitened CCF (`T_ext -> I`, AR({ccf_T.ar_order}))**: "
            f"peak causal lag = **{ccf_T.peak_causal_lag} steps** (r = {ccf_T.peak_causal_ccf:+.3f}, "
            f"95% band = ±{ccf_T.conf_95:.3f}); significant causal lags = `{ccf_T.significant_causal_lags}`; "
            f"anti-causal lags = `{ccf_T.significant_anticausal_lags}`"
        )
        lines.append(
            f"- **Granger Causality (order={gr_T.order})**: "
            f"`T_ext -> I`: F={gr_T.forward_f:.2f}, p={_fmt_p(gr_T.forward_p)} "
            f"(reverse `I -> T_ext`: F={gr_T.reverse_f:.2f}, p={_fmt_p(gr_T.reverse_p)}); "
            f"`e_ext -> I`: F={gr_e.forward_f:.2f}, p={_fmt_p(gr_e.forward_p)}"
        )
        lines.append("")
        lines.append("| DLM Horizon (min) | Cumulative Step Response (ppm/°C) | 95% HAC CI |")
        lines.append("|---:|---:|---:|")
        for h, m in dlm_T.milestone_summary().items():
            lines.append(
                f"| {m['lag_min']:.0f} | **{m['cum_response']:+.2f}** | "
                f"[{m['ci_low']:+.2f}, {m['ci_high']:+.2f}] |"
            )
        lines.append("")

        if res.get("voltage_steady_pw") is not None and res.get("conductance_steady_pw") is not None:
            vpw: RegressionResult = res["voltage_steady_pw"]
            gpw: RegressionResult = res["conductance_steady_pw"]
            lines.append("#### 24-bit HV Source (`V`) vs. Apparent Conductance (`G = I / V`) Decomposition")
            lines.append("")
            lines.append("| Series | `T_ext` (ppm/°C) | `dT_brd_ext` (ppm/°C) | `e_ext` (ppm/hPa) | `t_hr` (ppm/h) |")
            lines.append("|---|---:|---:|---:|---:|")
            for lbl, rg in [("HV Output `dV/V`", vpw), ("Conductance `dG/G`", gpw)]:
                lines.append(
                    f"| {lbl} | **{rg.coefs['T_ext'].estimate:+.2f} ± {rg.coefs['T_ext'].se:.2f}** (p={_fmt_p(rg.coefs['T_ext'].p_value)}) | "
                    f"{rg.coefs['dT_brd_ext'].estimate:+.2f} ± {rg.coefs['dT_brd_ext'].se:.2f} | "
                    f"{rg.coefs['e_ext'].estimate:+.2f} ± {rg.coefs['e_ext'].se:.2f} (p={_fmt_p(rg.coefs['e_ext'].p_value)}) | "
                    f"{rg.coefs['t_hr'].estimate:+.2f} ± {rg.coefs['t_hr'].se:.2f} |"
                )
            lines.append("")

    # Cross-channel ratio if available
    if ratio_result is not None and frame.ratio_label is not None:
        rpw: RegressionResult = ratio_result["steady_pw"]
        lines.append(f"## 4. Cross-Channel Differential Analysis (`{frame.ratio_label}`)")
        lines.append("")
        lines.append(
            f"Steady-state Prais-Winsten AR(1) GLS on `{frame.ratio_label}` (cancels common-mode supply/ambient effects): "
            f"`T_ext` = **{rpw.coefs['T_ext'].estimate:+.2f} ± {rpw.coefs['T_ext'].se:.2f} ppm/°C** (p={_fmt_p(rpw.coefs['T_ext'].p_value)}), "
            f"`dT_brd_ext` = {rpw.coefs['dT_brd_ext'].estimate:+.2f} ± {rpw.coefs['dT_brd_ext'].se:.2f} ppm/°C, "
            f"`e_ext` = {rpw.coefs['e_ext'].estimate:+.2f} ± {rpw.coefs['e_ext'].se:.2f} ppm/hPa (p={_fmt_p(rpw.coefs['e_ext'].p_value)}), "
            f"`t_hr` = {rpw.coefs['t_hr'].estimate:+.2f} ± {rpw.coefs['t_hr'].se:.2f} ppm/h."
        )
        lines.append("")

    # Plots (embedded inline with figure captions)
    if plot_files:
        captions = {
            "01_overview_timeseries.png": "Figure 1 — Full-window aligned telemetry overview (current drift, HV voltage quantization, ambient/board temperatures & gradient, RH vs. water vapor pressure, and barometric pressure).",
            "02_startup_and_ramp_mechanisms.png": "Figure 2 — High-resolution physical mechanism zoom: startup relaxation (0–3 h) vs. rapid thermal ramp showing fast load response and slow HV pullback.",
            "03_error_budget_and_collinearity.png": "Figure 3 — Theoretical component drift budget at 800 V (ΔT = 10 °C vs. 1 LSB) and steady-state environmental collinearity matrix with VIF orthogonalization.",
            "04_audit_quantization_sentinels.png": "Figure 4 — Quantization dither gate (1 Hz voltage & current LSB distributions) and on-board SHT31 periodic sentinel dropout audit.",
            "05_partial_residual_decomposition.png": "Figure 5 — Steady-state partial residual (added-variable) decomposition isolating T_ext, dT, water vapor pressure e_ext, and elapsed time t_hr.",
            "06_regression_forest_comparison.png": "Figure 6 — Sensitivity forest plot comparing Full PW-GLS, Steady PW-GLS, Steady HAC-OLS, sub-period blocks, and cooling/warming regimes (95% CI).",
            "07_dynamics_ccf_dlm.png": "Figure 7 — Dynamic lag identification: pre-whitened CCF (T_ext vs. e_ext), DLM impulse response weights h_k, and cumulative step response (+1 °C).",
            "08_multiscale_hysteresis_residuals.png": "Figure 8 — Multi-scale differencing (1–60 min), cooling-vs-warming thermal hysteresis scatter, and OLS vs. PW-GLS residual ACF whitening.",
            "09_signal_decomposition_and_oos.png": "Figure 9 — Time-domain factor decomposition and out-of-sample validation (block_1 → block_2) demonstrating why naive offline regression fails out-of-sample.",
            "10_cross_channel_differential.png": "Figure 10 — Cross-channel differential analysis (CH0/CH1 ratio) separating common-mode slow drift from differential load-resistor TCR mismatch.",
            "11_sensor_cross_validation.png": "Figure 11 — Environmental sensor cross-validation (BME280 vs. SHT31): water vapor pressure tracking, additive RH offset signature, and independence from PCB thermal gradient dT.",
        }
        lines.append("## 5. Scientific Diagnostic Figures")
        lines.append("")
        for pf in plot_files:
            cap = captions.get(pf, pf)
            lines.append(f"### {cap}")
            lines.append("")
            lines.append(f"![{cap}]({pf})")
            lines.append("")

    return "\n".join(lines) + "\n"


def render_standalone_html(
    md_text: str,
    asset_dir: Path,
    title: str = "PSB Current Drift Scientific Analysis Report",
) -> str:
    """Convert Markdown with local PNG references into a single self-contained HTML file."""

    def _inline(text: str) -> str:
        s = html_lib.escape(text)
        s = re.sub(r"`([^`]+)`", r"<code>\1</code>", s)
        s = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", s)
        s = re.sub(r"\*([^*]+)\*", r"<em>\1</em>", s)
        return s

    body: List[str] = []
    lines = md_text.splitlines()
    i = 0
    while i < len(lines):
        line = lines[i]
        stripped = line.strip()
        if not stripped:
            i += 1
            continue

        # Fenced code block
        if stripped.startswith("```"):
            code_lines: List[str] = []
            i += 1
            while i < len(lines) and not lines[i].strip().startswith("```"):
                code_lines.append(html_lib.escape(lines[i]))
                i += 1
            i += 1
            body.append("<pre><code>" + "\n".join(code_lines) + "</code></pre>")
            continue

        # Image line: ![alt](path)
        m_img = re.match(r"^!\[([^\]]*)\]\(([^)]+)\)$", stripped)
        if m_img:
            alt, rel_path = m_img.group(1), m_img.group(2)
            img_path = (asset_dir / rel_path).resolve()
            if img_path.exists():
                b64 = base64.b64encode(img_path.read_bytes()).decode("ascii")
                mime = "image/png" if img_path.suffix.lower() == ".png" else "image/jpeg"
                body.append(
                    f'<figure><img src="data:{mime};base64,{b64}" alt="{html_lib.escape(alt)}"/>'
                    f"<figcaption>{_inline(alt)}</figcaption></figure>"
                )
            else:
                body.append(f'<p class="missing-img">[Missing image: {html_lib.escape(rel_path)}]</p>')
            i += 1
            continue

        # Headings
        m_h = re.match(r"^(#{1,4})\s+(.*)$", stripped)
        if m_h:
            lvl = len(m_h.group(1))
            body.append(f"<h{lvl}>{_inline(m_h.group(2))}</h{lvl}>")
            i += 1
            continue

        # Horizontal rule
        if stripped in ("---", "***"):
            body.append("<hr/>")
            i += 1
            continue

        # Blockquote
        if stripped.startswith(">"):
            q_lines: List[str] = []
            while i < len(lines) and lines[i].strip().startswith(">"):
                q_lines.append(_inline(lines[i].strip().lstrip(">").strip()))
                i += 1
            body.append("<blockquote>" + "<br/>".join(q_lines) + "</blockquote>")
            continue

        # Markdown table
        if "|" in stripped and i + 1 < len(lines) and re.match(r"^\|?[\s:\-|]+\|?$", lines[i + 1].strip()):
            hdr_cells = [c.strip() for c in stripped.strip("|").split("|")]
            i += 2
            rows: List[List[str]] = []
            while i < len(lines) and "|" in lines[i].strip() and lines[i].strip():
                rows.append([c.strip() for c in lines[i].strip().strip("|").split("|")])
                i += 1
            tbl = ['<div class="table-wrap"><table><thead><tr>']
            tbl.extend(f"<th>{_inline(c)}</th>" for c in hdr_cells)
            tbl.append("</tr></thead><tbody>")
            for row in rows:
                tbl.append("<tr>" + "".join(f"<td>{_inline(c)}</td>" for c in row) + "</tr>")
            tbl.append("</tbody></table></div>")
            body.append("".join(tbl))
            continue

        # Unordered or ordered list
        if re.match(r"^[-*]\s+", stripped) or re.match(r"^\d+\.\s+", stripped):
            is_ol = bool(re.match(r"^\d+\.\s+", stripped))
            tag = "ol" if is_ol else "ul"
            pat = r"^\d+\.\s+" if is_ol else r"^[-*]\s+"
            items: List[str] = []
            while i < len(lines) and re.match(pat, lines[i].strip()):
                items.append("<li>" + _inline(re.sub(pat, "", lines[i].strip())) + "</li>")
                i += 1
            body.append(f"<{tag}>" + "".join(items) + f"</{tag}>")
            continue

        # Paragraph
        para: List[str] = []
        while i < len(lines) and lines[i].strip() and not lines[i].strip().startswith(("#", ">", "```", "![", "- ", "* ")):
            if "|" in lines[i] and i + 1 < len(lines) and re.match(r"^\|?[\s:\-|]+\|?$", lines[i + 1].strip()):
                break
            para.append(_inline(lines[i].strip()))
            i += 1
        body.append("<p>" + " ".join(para) + "</p>")

    css = """
    :root { --bg: #f8fafc; --card: #ffffff; --ink: #1e293b; --muted: #475569; --accent: #0072B2; --border: #cbd5e1; }
    * { box-sizing: border-box; }
    body { margin: 0; padding: 28px 18px; background: var(--bg); color: var(--ink);
           font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", "Noto Sans CJK SC", "Microsoft YaHei", sans-serif;
           font-size: 14.5px; line-height: 1.65; }
    main { max-width: 1120px; margin: 0 auto; background: var(--card); padding: 36px 44px;
           border-radius: 10px; box-shadow: 0 2px 16px rgba(15, 23, 42, 0.08); }
    h1 { font-size: 1.75rem; color: #0f172a; border-bottom: 2.5px solid var(--accent); padding-bottom: 10px; margin-top: 0; }
    h2 { font-size: 1.32rem; color: #0f172a; margin-top: 2rem; border-bottom: 1px solid var(--border); padding-bottom: 5px; }
    h3 { font-size: 1.05rem; color: #1e3a5f; margin-top: 1.4rem; }
    h4 { font-size: 0.96rem; color: var(--muted); margin-top: 1.1rem; }
    p, li { color: var(--ink); }
    code { background: #f1f5f9; padding: 1px 5px; border-radius: 4px; font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 0.88em; }
    pre { background: #0f172a; color: #e2e8f0; padding: 14px 16px; border-radius: 6px; overflow-x: auto; font-size: 0.86em; }
    pre code { background: none; color: inherit; padding: 0; }
    blockquote { margin: 14px 0; padding: 10px 16px; background: #f0f7ff; border-left: 4px solid var(--accent); color: #1e3a5f; border-radius: 0 6px 6px 0; }
    .table-wrap { overflow-x: auto; margin: 14px 0; }
    table { border-collapse: collapse; width: 100%; font-size: 0.9em; font-variant-numeric: tabular-nums; }
    th, td { border: 1px solid var(--border); padding: 7px 10px; text-align: left; }
    th { background: #f1f5f9; font-weight: 600; color: #0f172a; }
    tr:nth-child(even) td { background: #fafcff; }
    figure { margin: 18px 0 24px 0; padding: 12px; background: #ffffff; border: 1px solid #e2e8f0; border-radius: 8px; text-align: center; page-break-inside: avoid; }
    figure img { max-width: 100%; height: auto; display: block; margin: 0 auto; }
    figcaption { margin-top: 8px; font-size: 0.86em; color: var(--muted); text-align: left; line-height: 1.45; }
    hr { border: none; border-top: 1px solid var(--border); margin: 24px 0; }
    @media print {
      body { background: white; padding: 0; font-size: 11pt; }
      main { box-shadow: none; padding: 0; max-width: none; }
      figure { border: none; padding: 4px 0; }
    }
    """
    return (
        "<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\"/>\n"
        f"<title>{html_lib.escape(title)}</title>\n<style>{css}</style>\n</head>\n"
        "<body>\n<main>\n" + "\n".join(body) + "\n</main>\n</body>\n</html>\n"
    )


def run_analysis(
    db_path: Path | str,
    out_dir: Path | str,
    board_pk: Optional[int] = None,
    board_id: Optional[str] = None,
    channels: Optional[Sequence[int]] = None,
    start_ms: Optional[int] = None,
    end_ms: Optional[int] = None,
    min_target_v: Optional[float] = None,
    exclude_ramping: bool = True,
    startup_hours: float = 2.0,
    resample_s: int = 60,
    dlm_max_lag: int = 30,
    granger_order: int = 5,
    multiscale_horizons: Sequence[int] = (1, 5, 15, 30, 60),
    generate_plots: bool = True,
) -> Dict[str, Any]:
    """Execute full drift analysis pipeline and write JSON + Markdown (+ plots) to out_dir."""
    out_path = Path(out_dir)
    out_path.mkdir(parents=True, exist_ok=True)

    ds = load_telemetry(
        db_path=db_path,
        board_pk=board_pk,
        board_id=board_id,
        channels=channels,
        start_ms=start_ms,
        end_ms=end_ms,
        min_target_v=min_target_v,
        exclude_ramping=exclude_ramping,
    )
    frame = resample_dataset(ds, dt_s=resample_s, ref_start_hours=startup_hours)
    n_valid = int(np.sum(frame.valid_mask))
    if n_valid < 20:
        raise ValueError(
            f"Insufficient valid resampled bins ({n_valid}) with finite environmental "
            f"(T_ext, T_brd, RH_ext, P_ext) and channel measurements for board '{ds.board.board_id}'."
        )

    ss_mask = frame.valid_mask & (frame.t_hr >= startup_hours)
    if int(np.sum(ss_mask)) < 30:
        ss_mask = frame.valid_mask

    vif_raw = compute_vif(frame.feature_matrix(RAW_COLLINEAR_FEATURES, mask=ss_mask), RAW_COLLINEAR_FEATURES)
    vif_orth = compute_vif(frame.feature_matrix(ORTHOGONAL_FEATURES, mask=ss_mask), ORTHOGONAL_FEATURES)

    ch_results: Dict[int, Dict[str, Any]] = {}
    for ch in sorted(frame.ch_i_ppm.keys()):
        ch_res = _analyze_series(
            frame=frame,
            y_ppm=frame.ch_i_ppm[ch],
            startup_hours=startup_hours,
            dlm_max_lag=dlm_max_lag,
            granger_order=granger_order,
            multiscale_horizons=multiscale_horizons,
        )
        ch_res["using_24bit_v"] = ds.channels[ch].using_24bit_v
        ch_res["using_24bit_i"] = ds.channels[ch].using_24bit_i
        ch_res["voltage_steady_pw"] = None
        ch_res["conductance_steady_pw"] = None
        if frame.ch_g_ppm and ch in frame.ch_g_ppm and frame.ch_v_ppm and ch in frame.ch_v_ppm:
            v_valid = ss_mask & np.isfinite(frame.ch_v_ppm[ch]) & np.isfinite(frame.ch_g_ppm[ch])
            if int(np.sum(v_valid)) >= 20:
                v_idx = np.flatnonzero(v_valid)
                X_vg = frame.feature_matrix(ORTHOGONAL_FEATURES, mask=v_valid)
                ch_res["voltage_steady_pw"] = fit_prais_winsten(
                    frame.ch_v_ppm[ch][v_valid], X_vg, ORTHOGONAL_FEATURES, time_idx=v_idx
                )
                ch_res["conductance_steady_pw"] = fit_prais_winsten(
                    frame.ch_g_ppm[ch][v_valid], X_vg, ORTHOGONAL_FEATURES, time_idx=v_idx
                )
        ch_results[ch] = ch_res

    ratio_result: Optional[Dict[str, Any]] = None
    if frame.ratio_ppm is not None:
        ratio_result = _analyze_series(
            frame=frame,
            y_ppm=frame.ratio_ppm,
            startup_hours=startup_hours,
            dlm_max_lag=dlm_max_lag,
            granger_order=granger_order,
            multiscale_horizons=multiscale_horizons,
        )

    plot_files: List[str] = []
    if generate_plots:
        plot_files = generate_all_plots(
            ds,
            frame,
            ch_results,
            startup_hours,
            out_path,
            vif_raw=vif_raw,
            vif_orth=vif_orth,
            ratio_result=ratio_result,
        )

    md_text = render_markdown_report(
        ds=ds,
        frame=frame,
        vif_raw=vif_raw,
        vif_orth=vif_orth,
        ch_results=ch_results,
        ratio_result=ratio_result,
        plot_files=plot_files,
        startup_hours=startup_hours,
    )
    (out_path / "analysis_report.md").write_text(md_text, encoding="utf-8")
    html_text = render_standalone_html(
        md_text,
        asset_dir=out_path,
        title=f"PSB Current Drift Statistical Analysis — {ds.board.board_id}",
    )
    (out_path / "analysis_report.html").write_text(html_text, encoding="utf-8")

    # Serialize compact machine-readable JSON
    def _pack_channel(r: Dict[str, Any]) -> Dict[str, Any]:
        return {
            "effective_startup_hours": r["effective_startup_hours"],
            "using_24bit_v": r.get("using_24bit_v", False),
            "using_24bit_i": r.get("using_24bit_i", False),
            "n_full": r["n_full"],
            "n_steady": r["n_steady"],
            "y_full_range_ppm": r["y_full_range_ppm"],
            "y_steady_std_ppm": r["y_steady_std_ppm"],
            "y_steady_range_ppm": r["y_steady_range_ppm"],
            "relaxation": asdict(r["relaxation"]),
            "full_pw": _reg_to_dict(r["full_pw"]),
            "steady_ols": _reg_to_dict(r["steady_ols"]),
            "steady_nw": _reg_to_dict(r["steady_nw"]),
            "steady_pw": _reg_to_dict(r["steady_pw"]),
            "voltage_steady_pw": _reg_to_dict(r.get("voltage_steady_pw")),
            "conductance_steady_pw": _reg_to_dict(r.get("conductance_steady_pw")),
            "multiscale": [
                {
                    "horizon_steps": m.horizon_steps,
                    "horizon_min": m.horizon_min,
                    "reg": _reg_to_dict(m.reg),
                }
                for m in r["multiscale"]
            ],
            "subperiod": {
                "blocks": [
                    {"name": name, "t_start_hr": ts, "t_end_hr": te, "reg": _reg_to_dict(reg)}
                    for name, ts, te, reg in r["subperiod"].blocks
                ],
                "oos_rmse_ppm": r["subperiod"].oos_rmse_ppm,
                "oos_r2": r["subperiod"].oos_r2,
                "baseline_std_ppm": r["subperiod"].baseline_std_ppm,
            },
            "hysteresis": {
                "cooling_n": r["hysteresis"].cooling_n,
                "warming_n": r["hysteresis"].warming_n,
                "cooling_reg": _reg_to_dict(r["hysteresis"].cooling_reg),
                "warming_reg": _reg_to_dict(r["hysteresis"].warming_reg),
                "slope_diff_ppm_per_c": r["hysteresis"].slope_diff_ppm_per_c,
                "slope_diff_se": r["hysteresis"].slope_diff_se,
                "slope_diff_p_value": r["hysteresis"].slope_diff_p_value,
                "residual_offset_ppm": r["hysteresis"].residual_offset_ppm,
            },
            "ccf_T_ext": _ccf_to_dict(r["ccf_T_ext"]),
            "ccf_dT_brd_ext": _ccf_to_dict(r["ccf_dT_brd_ext"]),
            "ccf_e_ext": _ccf_to_dict(r["ccf_e_ext"]),
            "dlm_T_ext": _dlm_to_dict(r["dlm_T_ext"]),
            "granger_T_ext": asdict(r["granger_T_ext"]),
            "granger_e_ext": asdict(r["granger_e_ext"]),
        }

    payload = _json_safe(
        {
            "board": asdict(ds.board),
            "time_window": {
                "start_ms": int(ds.ts_ms[0]),
                "end_ms": int(ds.ts_ms[-1]),
                "duration_hours": float(ds.t_rel_s[-1] / 3600.0),
            },
            "filter_summary": ds.filter_summary,
            "resample": {
                "dt_s": frame.dt_s,
                "total_bins": int(len(frame.t_hr)),
                "valid_bins": int(np.sum(frame.valid_mask)),
                "interpolated_bins": frame.interpolated_bins,
                "ch_i_ref_a": frame.ch_i_ref_a,
            },
            "sentinel_audits": {
                k: {
                    "total_samples": v.total_samples,
                    "sentinel_count": v.sentinel_count,
                    "dropout_fraction": v.dropout_fraction,
                    "median_interval_s": v.median_interval_s,
                    "iqr_interval_s": v.iqr_interval_s,
                    "min_interval_s": v.min_interval_s,
                    "max_interval_s": v.max_interval_s,
                }
                for k, v in ds.sentinel_audits.items()
            },
            "quantization_audits": {k: asdict(v) for k, v in ds.quantization_audits.items()},
            "vif": {
                "raw_collinear": {
                    "features": vif_raw.feature_names,
                    "vifs": vif_raw.vifs,
                    "max_vif": vif_raw.max_vif,
                    "condition_number": vif_raw.condition_number,
                },
                "orthogonal": {
                    "features": vif_orth.feature_names,
                    "vifs": vif_orth.vifs,
                    "max_vif": vif_orth.max_vif,
                    "condition_number": vif_orth.condition_number,
                },
            },
            "channels": {str(ch): _pack_channel(r) for ch, r in ch_results.items()},
            "ratio": (
                {"label": frame.ratio_label, **_pack_channel(ratio_result)}
                if ratio_result is not None
                else None
            ),
            "plots": plot_files,
        }
    )

    (out_path / "analysis_report.json").write_text(
        json.dumps(payload, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    return payload
