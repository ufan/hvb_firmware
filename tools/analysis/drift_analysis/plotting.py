# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Publication-grade scientific diagnostic figures for PSB current-drift analysis."""

from __future__ import annotations

from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

from .features import (
    ORTHOGONAL_FEATURES,
    RAW_COLLINEAR_FEATURES,
    ResampledFrame,
    VifDiagnostics,
)
from .ingest import TelemetryDataset

# Colorblind-safe Okabe-Ito / scientific palette
PALETTE = {
    "blue": "#0072B2",
    "vermilion": "#D55E00",
    "green": "#009E73",
    "purple": "#CC79A7",
    "sky": "#56B4E9",
    "amber": "#E69F00",
    "slate": "#4D5B6A",
    "gray": "#8C96A0",
    "red": "#C0392B",
    "dark": "#1F2933",
}

CH_COLORS = [PALETTE["blue"], PALETTE["vermilion"], PALETTE["green"], PALETTE["purple"]]

plt.rcParams.update(
    {
        "font.family": "DejaVu Sans",
        "font.size": 9,
        "axes.titlesize": 10,
        "axes.titleweight": "bold",
        "axes.labelsize": 9,
        "axes.edgecolor": "#4D5B6A",
        "axes.linewidth": 0.8,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "xtick.labelsize": 8.5,
        "ytick.labelsize": 8.5,
        "legend.fontsize": 8,
        "legend.framealpha": 0.92,
        "legend.edgecolor": "#D0D7DE",
        "axes.grid": True,
        "grid.color": "#D0D7DE",
        "grid.alpha": 0.45,
        "grid.linestyle": "--",
        "grid.linewidth": 0.6,
        "figure.dpi": 160,
        "figure.facecolor": "white",
        "axes.facecolor": "white",
    }
)


def _save_fig(fig: plt.Figure, path: Path) -> str:
    fig.tight_layout()
    fig.savefig(path, dpi=180, bbox_inches="tight", facecolor="white")
    plt.close(fig)
    return path.name


def _steady_mask(
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
) -> Tuple[np.ndarray, float]:
    ch_list = sorted(ch_results.keys())
    eff_startup = ch_results[ch_list[0]]["effective_startup_hours"] if ch_list else startup_hours
    ss_mask = frame.valid_mask & (frame.t_hr >= eff_startup)
    if int(np.sum(ss_mask)) < 3:
        ss_mask = frame.valid_mask
        eff_startup = 0.0
    return ss_mask, eff_startup


def _smoothed_dT_dt(T_arr: np.ndarray, dt_s: int) -> np.ndarray:
    n = len(T_arr)
    if n < 3:
        return np.zeros(n, dtype=np.float64)
    w = max(3, min(15, max(3, n // 4)))
    kernel = np.ones(w, dtype=np.float64) / w
    T_smooth = np.convolve(np.pad(T_arr, (w // 2, w - 1 - w // 2), mode="edge"), kernel, mode="valid")
    return np.gradient(T_smooth) * (3600.0 / dt_s)


def _local_clock_label(ts_ms: float) -> str:
    return datetime.fromtimestamp(ts_ms / 1000.0).astimezone().strftime("%H:%M")


def _binned_stats(x: np.ndarray, y: np.ndarray, n_bins: int = 10) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Compute quantile-binned means and standard errors for scatter visual clarity."""
    fin = np.isfinite(x) & np.isfinite(y)
    xf, yf = x[fin], y[fin]
    if len(xf) < 12:
        return np.array([]), np.array([]), np.array([])
    edges = np.unique(np.quantile(xf, np.linspace(0.0, 1.0, n_bins + 1)))
    if len(edges) < 3:
        return np.array([]), np.array([]), np.array([])
    bx, by, bse = [], [], []
    for i in range(len(edges) - 1):
        if i == len(edges) - 2:
            m = (xf >= edges[i]) & (xf <= edges[i + 1])
        else:
            m = (xf >= edges[i]) & (xf < edges[i + 1])
        if np.sum(m) >= 3:
            bx.append(float(np.mean(xf[m])))
            by.append(float(np.mean(yf[m])))
            bse.append(float(np.std(yf[m], ddof=1) / np.sqrt(np.sum(m))))
    return np.asarray(bx), np.asarray(by), np.asarray(bse)


# ---------------------------------------------------------------------------
# Figure 1: Full-Window Aligned Multi-Panel Telemetry Overview
# ---------------------------------------------------------------------------
def plot_overview_timeseries(
    ds: TelemetryDataset,
    frame: ResampledFrame,
    startup_hours: float,
    out_dir: Path,
) -> str:
    """5-panel aligned overview: current drift, voltage steps, T/dT, RH/e, P."""
    t = frame.t_hr
    t0_ms = float(ds.ts_ms[0])
    fig, axes = plt.subplots(5, 1, figsize=(12.2, 11.2), sharex=True, gridspec_kw={"height_ratios": [1.35, 0.85, 1.05, 1.0, 0.75]})

    # Panel (a): Current relative drift
    ax = axes[0]
    for i, ch in enumerate(sorted(frame.ch_i_ppm.keys())):
        col = CH_COLORS[i % len(CH_COLORS)]
        ax.plot(t, frame.ch_i_ppm[ch], lw=1.25, color=col, label=f"CH{ch} (ref={frame.ch_i_ref_a[ch]*1e9:.2f} nA)")
    if frame.ratio_ppm is not None and frame.ratio_label is not None:
        ax.plot(t, frame.ratio_ppm, lw=1.0, ls="--", color=PALETTE["slate"], alpha=0.85, label=f"Ratio {frame.ratio_label} (common-mode cancelled)")
    if startup_hours > 0:
        ax.axvspan(0, startup_hours, color=PALETTE["amber"], alpha=0.14, label=f"Startup (<{startup_hours:.1f} h)")
    ax.axhline(0.0, color=PALETTE["dark"], lw=0.6, alpha=0.4)
    ax.set_ylabel("Current Drift (ppm)")
    ax.set_title("(a) Aligned Telemetry Overview: Current Drift, Voltage Quantization & Environment", loc="left")
    ax.legend(loc="lower right", ncol=2)

    # Panel (b): Measured HV voltage (highlighting 0.1 V quantization)
    ax = axes[1]
    for i, ch in enumerate(sorted(frame.ch_v_v.keys())):
        col = CH_COLORS[i % len(CH_COLORS)]
        ax.plot(t, frame.ch_v_v[ch], lw=1.1, color=col, alpha=0.9, label=f"CH{ch} V_meas (V)")
    if startup_hours > 0:
        ax.axvspan(0, startup_hours, color=PALETTE["amber"], alpha=0.14)
    ax.set_ylabel("Voltage (V)")
    ax.set_title("(b) HV Output Voltage Readback (0.1 V LSB Quantization)", loc="left")
    ax.legend(loc="upper right", ncol=2)

    # Panel (c): Temperatures and board-ambient gradient
    ax = axes[2]
    ax.plot(t, frame.T_ext, lw=1.25, color=PALETTE["blue"], label="T_ext (BME280)")
    ax.plot(t, frame.T_brd, lw=1.25, color=PALETTE["vermilion"], label="T_brd (SHT31)")
    if startup_hours > 0:
        ax.axvspan(0, startup_hours, color=PALETTE["amber"], alpha=0.14)
    ax.set_ylabel("Temperature (°C)")
    ax.set_title("(c) Ambient vs. On-Board Temperature & Thermal Gradient", loc="left")
    ax2 = ax.twinx()
    ax2.spines["top"].set_visible(False)
    ax2.plot(t, frame.dT_brd_ext, lw=1.0, color=PALETTE["green"], alpha=0.85, label="dT = T_brd - T_ext")
    ax2.set_ylabel("dT (°C)", color=PALETTE["green"])
    ax2.tick_params(axis="y", colors=PALETTE["green"])
    ax2.grid(False)
    h1, l1 = ax.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, loc="upper right", ncol=3)

    # Panel (d): Humidity & Water Vapor Partial Pressure
    ax = axes[3]
    ax.plot(t, frame.RH_ext, lw=1.2, color=PALETTE["sky"], label="RH_ext (%RH)")
    ax.plot(t, frame.RH_brd, lw=1.0, color=PALETTE["purple"], alpha=0.8, label="RH_brd (%RH)")
    if startup_hours > 0:
        ax.axvspan(0, startup_hours, color=PALETTE["amber"], alpha=0.14)
    ax.set_ylabel("Rel. Humidity (%)")
    ax.set_title("(d) Relative Humidity vs. Water Vapor Partial Pressure (WMO Magnus)", loc="left")
    ax2 = ax.twinx()
    ax2.spines["top"].set_visible(False)
    ax2.plot(t, frame.e_ext, lw=1.25, color=PALETTE["dark"], label="e_ext (hPa)")
    ax2.set_ylabel("Vapor Press. e (hPa)", color=PALETTE["dark"])
    ax2.grid(False)
    h1, l1 = ax.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, loc="upper right", ncol=3)

    # Panel (e): Barometric pressure
    ax = axes[4]
    ax.plot(t, frame.P_ext, lw=1.2, color=PALETTE["slate"], label="P_ext (BME280)")
    if startup_hours > 0:
        ax.axvspan(0, startup_hours, color=PALETTE["amber"], alpha=0.14)
    ax.set_ylabel("Pressure (hPa)")
    ax.set_title("(e) Barometric Pressure", loc="left")
    ax.legend(loc="upper right")

    # Add dual elapsed-hours + local clock tick labels on bottom axis
    max_h = float(np.nanmax(t)) if len(t) else 1.0
    step_h = 2.0 if max_h >= 6.0 else max(0.5, round(max_h / 5.0, 1))
    ticks = np.arange(0.0, max_h + 1e-6, step_h)
    tick_labels = [f"{h:.1f} h\n({_local_clock_label(t0_ms + h * 3600_000.0)})" for h in ticks]
    ax.set_xticks(ticks)
    ax.set_xticklabels(tick_labels)
    ax.set_xlabel("Elapsed Time (Local Clock)")

    return _save_fig(fig, out_dir / "01_overview_timeseries.png")


# ---------------------------------------------------------------------------
# Figure 2: Startup Relaxation vs Rapid Thermal Ramp Mechanism Zoom
# ---------------------------------------------------------------------------
def plot_startup_and_ramp_mechanisms(
    ds: TelemetryDataset,
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
) -> str:
    """High-resolution 2x2 physical mechanism zoom: startup relaxation & rapid thermal ramp."""
    t = frame.t_hr
    max_t = float(np.nanmax(t)) if len(t) else 1.0
    ch_list = sorted(frame.ch_i_ppm.keys())

    # Left window: startup [0, min(3.0, max_t)]
    st_end = min(max(startup_hours + 1.0, 2.5), max_t)
    m_st = frame.valid_mask & (t <= st_end)

    # Right window: 2.5 h window around peak |dT_ext/dt| in steady-state (typically morning ramp)
    ss_mask, eff_startup = _steady_mask(frame, ch_results, startup_hours)
    if max_t > st_end + 0.5 and int(np.sum(ss_mask)) >= 15:
        T_ss = frame.T_ext[ss_mask]
        t_ss = t[ss_mask]
        slope = np.abs(_smoothed_dT_dt(T_ss, frame.dt_s))
        peak_t = float(t_ss[int(np.argmax(slope))])
        rmp_start = max(eff_startup, min(peak_t - 1.0, max_t - 2.5))
        rmp_end = min(max_t, rmp_start + 2.5)
    else:
        rmp_start = max(0.0, max_t * 0.5)
        rmp_end = max_t
    m_rmp = frame.valid_mask & (t >= rmp_start) & (t <= rmp_end)

    fig, axes = plt.subplots(2, 2, figsize=(12.4, 7.2), sharex="col", gridspec_kw={"height_ratios": [1.3, 1.0]})

    # (a) Startup current relaxation
    ax = axes[0, 0]
    for i, ch in enumerate(ch_list):
        col = CH_COLORS[i % len(CH_COLORS)]
        ax.plot(t[m_st], frame.ch_i_ppm[ch][m_st], lw=1.4, color=col, label=f"CH{ch} observed")
        rel = ch_results[ch]["relaxation"]
        if rel.converged and np.isfinite(rel.tau_hr) and np.isfinite(rel.amplitude_ppm):
            t_fit = np.linspace(0.0, min(startup_hours, st_end), 120)
            y_fit = rel.asymptote_ppm - rel.amplitude_ppm * np.exp(-t_fit / rel.tau_hr)
            ax.plot(
                t_fit,
                y_fit,
                ls="--",
                lw=1.3,
                color=col,
                alpha=0.85,
                label=f"CH{ch} exp fit (Δ={rel.total_change_ppm:+.0f} ppm, τ={rel.tau_hr:.2f} h, R²={rel.r2:.2f})",
            )
    ax.axvline(startup_hours, color=PALETTE["amber"], ls=":", lw=1.2)
    ax.set_ylabel("Current Drift (ppm)")
    ax.set_title(f"(a) Startup Regime Zoom (0 → {st_end:.1f} h): Single-Channel Relaxation", loc="left")
    ax.legend(loc="lower right", fontsize=7.5)

    # (c) Startup dT and V
    ax = axes[1, 0]
    ax.plot(t[m_st], frame.T_ext[m_st], lw=1.2, color=PALETTE["blue"], label="T_ext (°C)")
    ax.plot(t[m_st], frame.T_brd[m_st], lw=1.2, color=PALETTE["vermilion"], label="T_brd (°C)")
    ax.set_ylabel("Temp (°C)")
    ax.set_xlabel("Elapsed Time (hours)")
    ax2 = ax.twinx()
    ax2.spines["top"].set_visible(False)
    ax2.plot(t[m_st], frame.dT_brd_ext[m_st], lw=1.1, ls="--", color=PALETTE["green"], label="dT = T_brd - T_ext")
    ax2.set_ylabel("dT (°C)", color=PALETTE["green"])
    ax2.tick_params(axis="y", colors=PALETTE["green"])
    ax2.grid(False)
    h1, l1 = ax.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, loc="lower left", fontsize=7.5)
    ax.set_title("(c) Startup Thermal Profile (dT Not Monotonic Self-Heat)", loc="left")

    # (b) Rapid thermal ramp current response (biphasic overshoot vs monotonic)
    ax = axes[0, 1]
    for i, ch in enumerate(ch_list):
        col = CH_COLORS[i % len(CH_COLORS)]
        y_seg = frame.ch_i_ppm[ch][m_rmp]
        if len(y_seg) > 0:
            y_zeroed = y_seg - float(y_seg[0])
            ax.plot(t[m_rmp], y_zeroed, lw=1.45, color=col, label=f"CH{ch} ΔI (net {y_zeroed[-1]:+.0f} ppm, peak {np.max(y_zeroed):+.0f})")
    ax.axhline(0.0, color=PALETTE["dark"], lw=0.7, alpha=0.5)
    ax.set_ylabel("Relative Change ΔI (ppm)")
    ax.set_title(f"(b) Rapid Thermal Ramp ({rmp_start:.1f} → {rmp_end:.1f} h): Fast Load vs. Slow HV", loc="left")
    ax.legend(loc="best", fontsize=7.5)

    # (d) Rapid thermal ramp T_ext and V_meas steps
    ax = axes[1, 1]
    ax.plot(t[m_rmp], frame.T_ext[m_rmp], lw=1.3, color=PALETTE["blue"], label="T_ext (°C)")
    ax.plot(t[m_rmp], frame.T_brd[m_rmp], lw=1.3, color=PALETTE["vermilion"], label="T_brd (°C)")
    ax.set_ylabel("Temp (°C)")
    ax.set_xlabel("Elapsed Time (hours)")
    ax2 = ax.twinx()
    ax2.spines["top"].set_visible(False)
    for i, ch in enumerate(ch_list):
        ax2.plot(t[m_rmp], frame.ch_v_v[ch][m_rmp], lw=1.0, ls=":", color=CH_COLORS[i % len(CH_COLORS)], label=f"V{ch} (V)")
    ax2.set_ylabel("Measured HV (V)", color=PALETTE["slate"])
    ax2.grid(False)
    h1, l1 = ax.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, loc="lower right", fontsize=7.5, ncol=2)
    ax.set_title("(d) Accompanying Temperature Rise & Negative HV Step Drop", loc="left")

    return _save_fig(fig, out_dir / "02_startup_and_ramp_mechanisms.png")


# ---------------------------------------------------------------------------
# Figure 3: Theoretical Component Error Budget & Feature Collinearity / VIF
# ---------------------------------------------------------------------------
def plot_error_budget_and_collinearity(
    frame: ResampledFrame,
    vif_raw: Optional[VifDiagnostics],
    vif_orth: Optional[VifDiagnostics],
    startup_hours: float,
    out_dir: Path,
) -> str:
    """2-panel scientific bridge: circuit error budget (per 10 °C) & VIF collinearity reduction."""
    fig, axes = plt.subplots(1, 2, figsize=(12.8, 5.2), gridspec_kw={"width_ratios": [1.15, 1.0]})

    # (a) Theoretical Error Budget at 800 V (CH0 814 nA vs CH1 416 nA, ΔT = 10 °C)
    ax = axes[0]
    items = [
        "0.1 nA Register LSB (CH1 / CH0)",
        "RI80 Load Resistor TCR (10 °C)",
        "DW-P202 HV Output Drift (10 °C)",
        "AD8220 Offset Drift (10 °C max)",
        "R26 200kΩ 0.1% Sense (10 °C)",
        "AD8220 Gain Drift (10 °C)",
        "ADR4550 Ref (ratiometric)",
        "D1 TVS Leak @ 0.16V (800nA)",
        "D1 TVS Leak @ 2.0V (10µA!)",
    ]
    ch0_ppm = [123, 300, 200, 180, 150, 50, 5, 10, 450]
    ch1_ppm = [240, 400, 200, 360, 150, 50, 5, 5, 450]
    y = np.arange(len(items))
    h = 0.36
    bars0 = ax.barh(y - h / 2, ch0_ppm, height=h, color=PALETTE["blue"], alpha=0.88, label="CH0 (1 GΩ, ~814 nA)")
    bars1 = ax.barh(y + h / 2, ch1_ppm, height=h, color=PALETTE["vermilion"], alpha=0.88, label="CH1 (2 GΩ, ~416 nA)")
    # Highlight the 10 µA TVS warning bar
    bars0[-1].set_facecolor(PALETTE["amber"])
    bars0[-1].set_hatch("//")
    bars1[-1].set_facecolor(PALETTE["amber"])
    bars1[-1].set_hatch("//")
    ax.axvline(123, color=PALETTE["blue"], ls=":", lw=0.9, alpha=0.65)
    ax.axvline(240, color=PALETTE["vermilion"], ls=":", lw=0.9, alpha=0.65)
    ax.set_yticks(y)
    ax.set_yticklabels(items, fontsize=8.2)
    ax.invert_yaxis()
    ax.set_xlabel("Magnitude at ΔT = 10 °C or 1 LSB (ppm)")
    ax.set_title("(a) Theoretical Component Drift Budget @ 800 V (Circuit Analysis)", loc="left")
    ax.legend(loc="lower right", fontsize=8)

    # (b) Collinearity Correlation Matrix & VIF Reduction
    ax = axes[1]
    ss_mask = frame.valid_mask & (frame.t_hr >= startup_hours)
    if int(np.sum(ss_mask)) < 20:
        ss_mask = frame.valid_mask
    cols = ["T_ext", "T_brd", "dT", "RH_ext", "e_ext", "P_ext"]
    mat = np.column_stack(
        [
            frame.T_ext[ss_mask],
            frame.T_brd[ss_mask],
            frame.dT_brd_ext[ss_mask],
            frame.RH_ext[ss_mask],
            frame.e_ext[ss_mask],
            frame.P_ext[ss_mask],
        ]
    )
    corr = np.corrcoef(mat, rowvar=False)
    im = ax.imshow(corr, cmap="RdBu_r", vmin=-1.0, vmax=1.0, aspect="auto")
    ax.set_xticks(np.arange(len(cols)))
    ax.set_yticks(np.arange(len(cols)))
    ax.set_xticklabels(cols, rotation=30, ha="right")
    ax.set_yticklabels(cols)
    for r in range(len(cols)):
        for c in range(len(cols)):
            val = corr[r, c]
            txt_col = "white" if abs(val) > 0.62 else PALETTE["dark"]
            ax.text(c, r, f"{val:+.2f}", ha="center", va="center", fontsize=8, color=txt_col, fontweight="bold" if abs(val) > 0.85 else "normal")
    cbar = fig.colorbar(im, ax=ax, fraction=0.046, pad=0.04)
    cbar.set_label("Pearson r")
    vif_note = ""
    if vif_raw is not None and vif_orth is not None:
        vif_note = f"\nMax VIF: Raw {vif_raw.max_vif:.1f} → Orthogonal {vif_orth.max_vif:.1f}"
    ax.set_title(f"(b) Environmental Collinearity Matrix (Steady-State){vif_note}", loc="left")
    ax.grid(False)

    return _save_fig(fig, out_dir / "03_error_budget_and_collinearity.png")


# ---------------------------------------------------------------------------
# Figure 4: Quantization Dither Gate & SHT31 Periodic Sentinel Audit
# ---------------------------------------------------------------------------
def plot_audit_quantization_sentinels(
    ds: TelemetryDataset,
    out_dir: Path,
) -> str:
    """Plot Voltage & Current quantization LSB distributions and SHT31 dropout periodicity."""
    ch_list = sorted(ds.channels.keys())
    n_ch = len(ch_list)
    ncols = max(2, n_ch)
    fig, axes = plt.subplots(3, ncols, figsize=(11.8, 8.8))
    if axes.ndim == 1:
        axes = axes.reshape(3, -1)

    # Row 0: Voltage LSB distributions
    for idx, ch in enumerate(ch_list):
        ax = axes[0, idx]
        v = ds.channels[ch].v_v
        v_fin = v[np.isfinite(v)]
        qa = ds.quantization_audits[f"ch{ch}_v_v"]
        uniq, cnts = np.unique(np.round(v_fin, 2), return_counts=True)
        ax.bar(uniq, cnts / max(len(v_fin), 1) * 100.0, width=0.065, color=PALETTE["blue"], edgecolor=PALETTE["dark"], lw=0.5)
        ax.set_title(f"(a{idx+1}) CH{ch} Voltage (LSB={qa.lsb} V | dither={qa.dither_ratio:.3f}, mode={qa.mode_fraction*100:.1f}%)", loc="left", fontsize=9)
        ax.set_xlabel("Measured Voltage (V)")
        ax.set_ylabel("Samples (%)")
        if qa.under_dithered:
            ax.text(
                0.03,
                0.92,
                "UNDER-DITHERED (< 0.5 LSB)\nGate: Do NOT form G = I / V",
                transform=ax.transAxes,
                va="top",
                fontsize=7.8,
                color=PALETTE["red"],
                fontweight="bold",
                bbox={"facecolor": "#FFF3F3", "edgecolor": PALETTE["red"], "alpha": 0.94},
            )
    for idx in range(n_ch, ncols):
        axes[0, idx].set_visible(False)

    # Row 1: Current LSB distributions
    for idx, ch in enumerate(ch_list):
        ax = axes[1, idx]
        i_na = ds.channels[ch].i_a * 1e9
        i_fin = i_na[np.isfinite(i_na)]
        qa = ds.quantization_audits[f"ch{ch}_i_a"]
        uniq, cnts = np.unique(np.round(i_fin, 2), return_counts=True)
        ax.bar(uniq, cnts / max(len(i_fin), 1) * 100.0, width=0.075, color=CH_COLORS[idx % len(CH_COLORS)], edgecolor=PALETTE["dark"], lw=0.5, alpha=0.88)
        ax.set_title(f"(b{idx+1}) CH{ch} Current (LSB=0.1 nA | dither={qa.dither_ratio:.3f}, levels={qa.unique_levels})", loc="left", fontsize=9)
        ax.set_xlabel("Measured Current (nA)")
        ax.set_ylabel("Samples (%)")
    for idx in range(n_ch, ncols):
        axes[1, idx].set_visible(False)

    # Row 2 Col 0: SHT31 sentinel dropout raster
    ax = axes[2, 0]
    sa = ds.sentinel_audits["board_temp_c"]
    if sa.sentinel_count > 0:
        drop_hr = sa.dropout_timestamps_s / 3600.0
        ax.eventplot(drop_hr, orientation="horizontal", colors=PALETTE["vermilion"], lineoffsets=0.5, linelengths=0.65, linewidths=1.1)
        ax.set_ylim(0, 1)
        ax.set_yticks([])
        ax.set_title(f"(c1) On-Board SHT31 Sentinel Dropouts (n={sa.sentinel_count}, {sa.dropout_fraction*100:.3f}%)", loc="left", fontsize=9)
        ax.set_xlabel("Elapsed Time (hours)")
    else:
        ax.text(0.5, 0.5, "No SHT31 sentinel dropouts detected", ha="center", va="center", transform=ax.transAxes)
        ax.set_title("(c1) On-Board SHT31 Sentinel Dropouts (n=0)", loc="left", fontsize=9)

    # Row 2 Col 1: SHT31 inter-dropout interval histogram
    ax = axes[2, 1]
    if sa.sentinel_count >= 2:
        drop_s = sa.dropout_timestamps_s
        events = [drop_s[0]]
        for ts in drop_s[1:]:
            if ts - events[-1] > 2.5:
                events.append(ts)
        if len(events) >= 2:
            dts = np.diff(np.asarray(events))
            ax.hist(dts, bins=min(24, max(5, len(dts) // 2)), color=PALETTE["vermilion"], edgecolor=PALETTE["dark"], alpha=0.82)
            if sa.median_interval_s is not None:
                iqr_str = f" (IQR={sa.iqr_interval_s:.1f} s)" if sa.iqr_interval_s is not None else ""
                ax.axvline(sa.median_interval_s, color=PALETTE["dark"], ls="--", lw=1.3, label=f"Median={sa.median_interval_s:.1f} s{iqr_str}")
                ax.legend(loc="best", fontsize=7.8)
        ax.set_title("(c2) SHT31 Inter-Dropout Interval Distribution (Periodic)", loc="left", fontsize=9)
        ax.set_xlabel("Inter-Dropout Interval (s)")
        ax.set_ylabel("Event Count")
    else:
        ax.text(0.5, 0.5, "Insufficient dropouts for interval histogram", ha="center", va="center", transform=ax.transAxes)
        ax.set_title("(c2) SHT31 Inter-Dropout Intervals", loc="left", fontsize=9)
    for idx in range(2, ncols):
        axes[2, idx].set_visible(False)

    return _save_fig(fig, out_dir / "04_audit_quantization_sentinels.png")


# ---------------------------------------------------------------------------
# Figure 5: Partial Residual (Added-Variable) Decomposition Plots
# ---------------------------------------------------------------------------
def plot_partial_residual_decomposition(
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
) -> str:
    """2x4 partial residual plots isolating T_ext, dT, e_ext, and t_hr effects."""
    ch_list = sorted(ch_results.keys())
    ss_mask, _ = _steady_mask(frame, ch_results, startup_hours)
    X_ss = frame.feature_matrix(ORTHOGONAL_FEATURES, mask=ss_mask)

    target_feats = [
        ("T_ext", "T_ext (°C)", "ppm/°C", PALETTE["blue"]),
        ("dT_brd_ext", "dT = T_brd - T_ext (°C)", "ppm/°C", PALETTE["green"]),
        ("e_ext", "Water Vapor Press. e_ext (hPa)", "ppm/hPa", PALETTE["purple"]),
        ("t_hr", "Elapsed Time t_hr (h)", "ppm/h", PALETTE["vermilion"]),
    ]

    fig, axes = plt.subplots(len(ch_list), len(target_feats), figsize=(14.0, 3.8 * len(ch_list)))
    if len(ch_list) == 1:
        axes = axes.reshape(1, -1)

    for r_idx, ch in enumerate(ch_list):
        reg = ch_results[ch]["steady_pw"]
        y_ss = frame.ch_i_ppm[ch][ss_mask]
        b0 = reg.coefs["intercept"].estimate
        betas = np.array([reg.coefs[f].estimate for f in ORTHOGONAL_FEATURES], dtype=np.float64)
        full_pred = b0 + X_ss @ betas
        raw_resid = y_ss - full_pred

        for c_idx, (fname, xlabel, unit, col) in enumerate(target_feats):
            ax = axes[r_idx, c_idx]
            f_pos = ORTHOGONAL_FEATURES.index(fname)
            xj = X_ss[:, f_pos]
            c_est = reg.coefs[fname]
            # Component + residual centered at mean(xj)
            xj_c = xj - float(np.mean(xj))
            pr = raw_resid + c_est.estimate * xj_c

            ax.scatter(xj, pr, s=7, alpha=0.22, color=PALETTE["slate"], edgecolors="none")
            bx, by, bse = _binned_stats(xj, pr, n_bins=10)
            if len(bx) > 0:
                ax.errorbar(bx, by, yerr=1.96 * bse, fmt="o", markersize=4, capsize=2.5, color=col, ecolor=col, lw=1.1, label="Decile mean ±95% CI")

            x_line = np.linspace(float(np.min(xj)), float(np.max(xj)), 80)
            xl_c = x_line - float(np.mean(xj))
            y_line = c_est.estimate * xl_c
            y_lo = c_est.ci_low * xl_c
            y_hi = c_est.ci_high * xl_c
            ax.fill_between(x_line, np.minimum(y_lo, y_hi), np.maximum(y_lo, y_hi), color=col, alpha=0.18)
            ax.plot(x_line, y_line, color=col, lw=1.8)
            ax.axhline(0.0, color=PALETTE["dark"], ls=":", lw=0.7, alpha=0.5)

            sig_tag = "p<0.001" if c_est.p_value < 1e-3 else (f"p={c_est.p_value:.3f}" if c_est.p_value < 0.05 else f"n.s. (p={c_est.p_value:.2f})")
            ax.text(
                0.04,
                0.94,
                f"β = {c_est.estimate:+.1f} ± {c_est.se:.1f} {unit}\n{sig_tag}",
                transform=ax.transAxes,
                va="top",
                fontsize=7.8,
                fontweight="bold" if c_est.p_value < 0.05 else "normal",
                color=PALETTE["dark"],
                bbox={"facecolor": "white", "edgecolor": col if c_est.p_value < 0.05 else "#CCCCCC", "alpha": 0.9},
            )
            if r_idx == 0:
                ax.set_title(f"Partial Effect: {fname}", loc="left")
            if r_idx == len(ch_list) - 1:
                ax.set_xlabel(xlabel)
            if c_idx == 0:
                ax.set_ylabel(f"CH{ch} Partial Resid. (ppm)")

    fig.suptitle("Steady-State Partial Residual Decomposition (Controlling for All Other Orthogonal Factors)", y=1.01, fontweight="bold")
    return _save_fig(fig, out_dir / "05_partial_residual_decomposition.png")


# ---------------------------------------------------------------------------
# Figure 6: Sensitivity Forest Plot Across Estimators & Regimes
# ---------------------------------------------------------------------------
def plot_regression_comparison(
    ch_results: Dict[int, Dict[str, Any]],
    out_dir: Path,
) -> str:
    """Publication forest plot with significance encoding across estimators, regimes, and sub-periods."""
    ch_list = sorted(ch_results.keys())
    features = ["T_ext", "dT_brd_ext", "e_ext", "P_ext", "t_hr"]
    units = {
        "T_ext": "ppm/°C",
        "dT_brd_ext": "ppm/°C",
        "e_ext": "ppm/hPa",
        "P_ext": "ppm/hPa",
        "t_hr": "ppm/h",
    }

    fig, axes = plt.subplots(len(ch_list), len(features), figsize=(14.0, 3.8 * len(ch_list)), sharey="row")
    if len(ch_list) == 1:
        axes = axes.reshape(1, -1)

    for r_idx, ch in enumerate(ch_list):
        res = ch_results[ch]
        models = [
            ("Full PW-GLS", res["full_pw"]),
            ("SS PW-GLS ★", res["steady_pw"]),
            ("SS HAC-OLS", res["steady_nw"]),
        ]
        for b_name, _, _, b_reg in res["subperiod"].blocks:
            models.append((f"SS {b_name}", b_reg))
        hyst = res["hysteresis"]
        if hyst.cooling_reg is not None:
            models.append(("Cooling PW", hyst.cooling_reg))
        if hyst.warming_reg is not None:
            models.append(("Warming PW", hyst.warming_reg))

        y_pos = np.arange(len(models))
        labels = [m[0] for m in models]

        for c_idx, feat in enumerate(features):
            ax = axes[r_idx, c_idx]
            ax.axvline(0.0, color=PALETTE["dark"], ls="--", lw=0.85, alpha=0.65)
            ax.axhspan(0.55, 1.45, color=PALETTE["sky"], alpha=0.12)

            for m_idx, (_, m_reg) in enumerate(models):
                c = m_reg.coefs[feat]
                sig = c.p_value < 0.05
                col = PALETTE["blue"] if sig else PALETTE["gray"]
                mfc = col if sig else "white"
                ax.errorbar(
                    c.estimate,
                    m_idx,
                    xerr=[[c.estimate - c.ci_low], [c.ci_high - c.estimate]],
                    fmt="o",
                    capsize=3,
                    color=col,
                    mfc=mfc,
                    mec=col,
                    ecolor=col,
                    markersize=5.2,
                    lw=1.2,
                )
            ax.set_yticks(y_pos)
            if c_idx == 0:
                ax.set_yticklabels(labels)
                ax.set_ylabel(f"CH{ch}")
            if r_idx == 0:
                ax.set_title(f"{feat}\n({units[feat]})")
            ax.invert_yaxis()

    fig.suptitle("Sensitivity Forest Plot Across Estimators & Regimes (95% CI; Filled = p < 0.05, Hollow = n.s., ★ = Primary)", y=1.02, fontweight="bold")
    return _save_fig(fig, out_dir / "06_regression_forest_comparison.png")


# ---------------------------------------------------------------------------
# Figure 7: Dynamic Identification (CCF + DLM Impulse + DLM Step Response)
# ---------------------------------------------------------------------------
def plot_dynamics_ccf_dlm(
    ch_results: Dict[int, Dict[str, Any]],
    out_dir: Path,
) -> str:
    """2x3 dynamic identification: Pre-whitened CCF (T vs e), DLM impulse weights, DLM cumulative step."""
    ch_list = sorted(ch_results.keys())
    fig, axes = plt.subplots(len(ch_list), 3, figsize=(14.2, 4.0 * len(ch_list)))
    if len(ch_list) == 1:
        axes = axes.reshape(1, 3)

    for idx, ch in enumerate(ch_list):
        ccf_T = ch_results[ch]["ccf_T_ext"]
        ccf_e = ch_results[ch]["ccf_e_ext"]
        dlm = ch_results[ch]["dlm_T_ext"]
        gr_T = ch_results[ch]["granger_T_ext"]
        gr_e = ch_results[ch]["granger_e_ext"]

        # Col 0: Pre-whitened CCF comparing T_ext vs e_ext
        ax = axes[idx, 0]
        ax.stem(ccf_T.lags - 0.15, ccf_T.ccf, basefmt=" ", linefmt=PALETTE["blue"], markerfmt="o", label="T_ext → I")
        ax.stem(ccf_e.lags + 0.15, ccf_e.ccf, basefmt=" ", linefmt=PALETTE["purple"], markerfmt="s", label="e_ext → I")
        ax.axhline(ccf_T.conf_95, color=PALETTE["red"], ls="--", lw=0.9, label="95% Bartlett")
        ax.axhline(-ccf_T.conf_95, color=PALETTE["red"], ls="--", lw=0.9)
        ax.axvline(0, color=PALETTE["dark"], lw=0.8, alpha=0.6)
        gr_T_p = f"{gr_T.forward_p:.1e}" if (gr_T.forward_p is not None and np.isfinite(gr_T.forward_p)) else "N/A"
        gr_e_p = f"{gr_e.forward_p:.2f}" if (gr_e.forward_p is not None and np.isfinite(gr_e.forward_p)) else "N/A"
        ax.text(
            0.03,
            0.95,
            f"Granger T→I: p={gr_T_p}\nGranger e→I: p={gr_e_p}",
            transform=ax.transAxes,
            va="top",
            fontsize=7.6,
            bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.9},
        )
        ax.set_title(f"(a{idx+1}) CH{ch} Pre-Whitened CCF (AR({ccf_T.ar_order}))", loc="left")
        ax.set_xlabel("Lag (min; >0 means Env leads I)")
        ax.set_ylabel("Cross-Correlation")
        ax.legend(loc="lower right", fontsize=7.5)

        # Col 1: DLM impulse response weights h_k
        ax = axes[idx, 1]
        ax.axhline(0.0, color=PALETTE["dark"], lw=0.8, alpha=0.6)
        bar_cols = [PALETTE["blue"] if w >= 0 else PALETTE["vermilion"] for w in dlm.weights]
        ax.bar(dlm.lag_min, dlm.weights, width=0.72, color=bar_cols, alpha=0.8, edgecolor=PALETTE["dark"], lw=0.35)
        ax.errorbar(dlm.lag_min, dlm.weights, yerr=1.96 * dlm.weight_se, fmt="none", ecolor=PALETTE["slate"], elinewidth=0.8, capsize=1.5)
        ax.set_title(f"(b{idx+1}) CH{ch} DLM Impulse Weights (±95% HAC)", loc="left")
        ax.set_xlabel("Lag k (min)")
        ax.set_ylabel("Impulse h_k (ppm/°C)")

        # Col 2: DLM cumulative step response
        ax = axes[idx, 2]
        ax.axhline(0.0, color=PALETTE["dark"], ls="--", lw=0.85, alpha=0.65)
        max_lag_m = float(np.max(dlm.lag_min)) if len(dlm.lag_min) else 30.0
        ax.axvspan(0, min(3.0, max_lag_m), color=PALETTE["sky"], alpha=0.14, label="Fast load (0–3 min)")
        if max_lag_m >= 12.0:
            ax.axvspan(10.0, max_lag_m, color=PALETTE["amber"], alpha=0.10, label="Slow board/HV (10–30 min)")
        ax.fill_between(dlm.lag_min, dlm.cum_ci_low, dlm.cum_ci_high, color=PALETTE["blue"], alpha=0.22, label="95% HAC CI")
        ax.plot(dlm.lag_min, dlm.cum_response, color=PALETTE["blue"], lw=1.8, marker="o", markersize=3.2, label="Cumulative step")
        if len(dlm.cum_response) > 0:
            ax.annotate(
                f"0m: {dlm.cum_response[0]:+.1f}",
                xy=(dlm.lag_min[0], dlm.cum_response[0]),
                xytext=(4, 6),
                textcoords="offset points",
                fontsize=7.6,
                fontweight="bold",
                color=PALETTE["blue"],
            )
            ax.annotate(
                f"{dlm.lag_min[-1]:.0f}m: {dlm.cum_response[-1]:+.1f}",
                xy=(dlm.lag_min[-1], dlm.cum_response[-1]),
                xytext=(-48, 8 if dlm.cum_response[-1] >= 0 else -14),
                textcoords="offset points",
                fontsize=7.6,
                fontweight="bold",
                color=PALETTE["dark"],
            )
        ax.set_title(f"(c{idx+1}) CH{ch} DLM Step Response (+1 °C in T_ext)", loc="left")
        ax.set_xlabel("Horizon After Step (min)")
        ax.set_ylabel("Cumulative Drift (ppm/°C)")
        ax.legend(loc="best", fontsize=7.3)

    return _save_fig(fig, out_dir / "07_dynamics_ccf_dlm.png")


# ---------------------------------------------------------------------------
# Figure 8: Multi-Scale Differencing, Thermal Hysteresis & OLS vs PW-GLS ACF
# ---------------------------------------------------------------------------
def plot_multiscale_hysteresis_residuals(
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
) -> str:
    """2x3 multi-scale differencing, cooling-vs-warming hysteresis, and OLS vs PW-GLS ACF."""
    ch_list = sorted(ch_results.keys())
    ss_mask, _ = _steady_mask(frame, ch_results, startup_hours)
    T_ss = frame.T_ext[ss_mask]
    dT_dt = _smoothed_dT_dt(T_ss, frame.dt_s)

    fig, axes = plt.subplots(len(ch_list), 3, figsize=(13.8, 3.9 * len(ch_list)))
    if len(ch_list) == 1:
        axes = axes.reshape(1, 3)

    for idx, ch in enumerate(ch_list):
        res = ch_results[ch]

        # Col 0: Multi-scale differencing slope for T_ext
        ax = axes[idx, 0]
        ms = res["multiscale"]
        if ms:
            horiz = [m.horizon_min for m in ms]
            est = [m.reg.coefs["T_ext"].estimate for m in ms]
            lo = [m.reg.coefs["T_ext"].ci_low for m in ms]
            hi = [m.reg.coefs["T_ext"].ci_high for m in ms]
            yerr = np.vstack([np.array(est) - np.array(lo), np.array(hi) - np.array(est)])
            ax.axhline(0.0, color=PALETTE["dark"], ls="--", lw=0.8)
            ax.errorbar(horiz, est, yerr=yerr, fmt="-o", capsize=3.5, lw=1.6, color=PALETTE["green"], markersize=5)
            ax.set_xscale("log")
            ax.set_xticks(horiz)
            ax.set_xticklabels([f"{int(h)}" for h in horiz])
        ax.set_title(f"(a{idx+1}) CH{ch} Multi-Scale Diff: dI/dT_ext (±95% HAC)", loc="left")
        ax.set_xlabel("Differencing Horizon Δt (min, log scale)")
        ax.set_ylabel("Sensitivity (ppm/°C)")

        # Col 1: Cooling vs warming hysteresis scatter + trendlines
        ax = axes[idx, 1]
        y_ss = frame.ch_i_ppm[ch][ss_mask]
        cool = dT_dt < 0
        warm = dT_dt >= 0
        ax.scatter(T_ss[cool], y_ss[cool], s=9, alpha=0.38, color=PALETTE["blue"], edgecolors="none", label=f"Cooling (n={int(np.sum(cool))})")
        ax.scatter(T_ss[warm], y_ss[warm], s=9, alpha=0.38, color=PALETTE["vermilion"], edgecolors="none", label=f"Warming (n={int(np.sum(warm))})")
        hyst = res["hysteresis"]
        for mask_sub, col, reg_sub in [(cool, PALETTE["blue"], hyst.cooling_reg), (warm, PALETTE["vermilion"], hyst.warming_reg)]:
            if reg_sub is not None and int(np.sum(mask_sub)) >= 5:
                xs = np.linspace(float(np.min(T_ss[mask_sub])), float(np.max(T_ss[mask_sub])), 40)
                sl = reg_sub.coefs["T_ext"].estimate
                yc = float(np.mean(y_ss[mask_sub])) + sl * (xs - float(np.mean(T_ss[mask_sub])))
                ax.plot(xs, yc, color=col, lw=1.8)
        if hyst.slope_diff_ppm_per_c is not None and np.isfinite(hyst.slope_diff_ppm_per_c):
            ax.text(
                0.03,
                0.95,
                f"Δslope = {hyst.slope_diff_ppm_per_c:+.1f} ± {hyst.slope_diff_se:.1f}\n(p={hyst.slope_diff_p_value:.3f})",
                transform=ax.transAxes,
                va="top",
                fontsize=7.6,
                bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.9},
            )
        ax.set_title(f"(b{idx+1}) CH{ch} Thermal Hysteresis (Steady-State)", loc="left")
        ax.set_xlabel("T_ext (°C)")
        ax.set_ylabel("Current Drift (ppm)")
        ax.legend(loc="lower right", markerscale=1.8, fontsize=7.5)

        # Col 2: OLS vs PW-GLS Residual ACF comparison
        ax = axes[idx, 2]
        u_ols = res["steady_ols"].residuals
        u_pw = res["steady_pw"].residuals
        max_acf_lag = min(20, max(2, len(u_pw) // 5))
        lags = np.arange(1, max_acf_lag + 1)

        def _acf(u_vec: np.ndarray) -> List[float]:
            u0 = u_vec - np.mean(u_vec)
            den = float(np.sum(u0 ** 2))
            return [float(np.sum(u0[k:] * u0[:-k]) / den) if den > 0 else 0.0 for k in lags]

        acf_ols = _acf(u_ols)
        acf_pw = _acf(u_pw)
        band = 1.96 / np.sqrt(max(1, len(u_pw)))
        ax.bar(lags - 0.18, acf_ols, width=0.35, color=PALETTE["gray"], alpha=0.7, label=f"OLS (DW={res['steady_ols'].durbin_watson:.2f})")
        ax.bar(lags + 0.18, acf_pw, width=0.35, color=PALETTE["purple"], alpha=0.9, label=f"PW-GLS (DW={res['steady_pw'].durbin_watson:.2f})")
        ax.axhline(band, color=PALETTE["red"], ls="--", lw=0.85)
        ax.axhline(-band, color=PALETTE["red"], ls="--", lw=0.85)
        ax.axhline(0.0, color=PALETTE["dark"], lw=0.6)
        ax.set_title(f"(c{idx+1}) CH{ch} Residual Whitening (OLS → PW-GLS)", loc="left")
        ax.set_xlabel("Lag (min)")
        ax.set_ylabel("Residual ACF")
        ax.legend(loc="upper right", fontsize=7.5)

    return _save_fig(fig, out_dir / "08_multiscale_hysteresis_residuals.png")


# ---------------------------------------------------------------------------
# Figure 9: Time-Domain Signal Decomposition & Out-of-Sample Validation
# ---------------------------------------------------------------------------
def plot_signal_decomposition_and_oos(
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
) -> str:
    """2x2 time-domain factor decomposition and out-of-sample (block_1 -> block_2) failure proof."""
    ch_list = sorted(ch_results.keys())
    ss_mask, _ = _steady_mask(frame, ch_results, startup_hours)
    X_ss = frame.feature_matrix(ORTHOGONAL_FEATURES, mask=ss_mask)
    t_ss = frame.t_hr[ss_mask]

    fig, axes = plt.subplots(len(ch_list), 2, figsize=(13.2, 4.0 * len(ch_list)))
    if len(ch_list) == 1:
        axes = axes.reshape(1, 2)

    for idx, ch in enumerate(ch_list):
        reg = ch_results[ch]["steady_pw"]
        y_ss = frame.ch_i_ppm[ch][ss_mask]
        y_c = y_ss - float(np.mean(y_ss))

        def _comp(names: List[str]) -> np.ndarray:
            tot = np.zeros(len(y_ss), dtype=np.float64)
            for fn in names:
                j = ORTHOGONAL_FEATURES.index(fn)
                tot += reg.coefs[fn].estimate * (X_ss[:, j] - float(np.mean(X_ss[:, j])))
            return tot

        comp_time = _comp(["t_hr"])
        comp_therm = _comp(["T_ext", "dT_brd_ext"])
        comp_moist = _comp(["e_ext", "P_ext"])
        comp_resid = y_c - (comp_time + comp_therm + comp_moist)

        # Left: Decomposed signal trajectories
        ax = axes[idx, 0]
        ax.plot(t_ss, y_c, lw=1.3, color=PALETTE["dark"], alpha=0.85, label=f"Observed (SD={np.std(y_c, ddof=1):.1f} ppm)")
        ax.plot(t_ss, comp_time, lw=1.5, ls="--", color=PALETTE["vermilion"], label=f"Slow time drift (SD={np.std(comp_time, ddof=1):.1f} ppm)")
        ax.plot(t_ss, comp_therm, lw=1.4, color=PALETTE["blue"], label=f"Thermal T_ext+dT (SD={np.std(comp_therm, ddof=1):.1f} ppm)")
        ax.plot(t_ss, comp_moist, lw=1.1, color=PALETTE["purple"], alpha=0.85, label=f"e_ext+P_ext (SD={np.std(comp_moist, ddof=1):.1f} ppm)")
        ax.plot(t_ss, comp_resid, lw=0.8, color=PALETTE["gray"], alpha=0.55, label=f"Unexplained resid (SD={np.std(comp_resid, ddof=1):.1f} ppm)")
        ax.axhline(0.0, color=PALETTE["dark"], lw=0.5, alpha=0.4)
        ax.set_title(f"(a{idx+1}) CH{ch} Steady-State Signal Decomposition", loc="left")
        ax.set_xlabel("Elapsed Time (hours)")
        ax.set_ylabel("Centered Drift (ppm)")
        ax.legend(loc="best", fontsize=7.3, ncol=2)

        # Right: Out-of-sample prediction (block_1 -> block_2)
        ax = axes[idx, 1]
        sp = ch_results[ch]["subperiod"]
        if len(sp.blocks) >= 2:
            mid = len(y_ss) // 2
            t_b2 = t_ss[mid:]
            y_b2 = y_ss[mid:]
            reg_b1 = sp.blocks[0][3]
            b0 = reg_b1.coefs["intercept"].estimate
            betas = np.array([reg_b1.coefs[f].estimate for f in ORTHOGONAL_FEATURES], dtype=np.float64)
            y_hat = b0 + X_ss[mid:] @ betas
            ax.plot(t_b2, y_b2, lw=1.4, color=PALETTE["dark"], label="Actual block_2")
            ax.plot(t_b2, y_hat, lw=1.4, ls="--", color=PALETTE["vermilion"], label="Predicted from block_1 PW-GLS")
            ax.fill_between(t_b2, y_b2, y_hat, color=PALETTE["vermilion"], alpha=0.14, label="OOS prediction error")
            ax.text(
                0.03,
                0.95,
                f"OOS RMSE = {sp.oos_rmse_ppm:.1f} ppm\nRaw SD = {sp.baseline_std_ppm:.1f} ppm\nOOS R² = {sp.oos_r2:.2f}",
                transform=ax.transAxes,
                va="top",
                fontsize=8,
                fontweight="bold",
                color=PALETTE["red"] if sp.oos_r2 < 0 else PALETTE["green"],
                bbox={"facecolor": "white", "edgecolor": PALETTE["red"] if sp.oos_r2 < 0 else PALETTE["green"], "alpha": 0.92},
            )
            ax.legend(loc="lower right", fontsize=7.5)
        else:
            ax.text(0.5, 0.5, "Insufficient steady-state data for OOS split", ha="center", va="center", transform=ax.transAxes)
        ax.set_title(f"(b{idx+1}) CH{ch} Out-of-Sample Validation (block_1 → block_2)", loc="left")
        ax.set_xlabel("Elapsed Time (hours)")
        ax.set_ylabel("Current Drift (ppm)")

    return _save_fig(fig, out_dir / "09_signal_decomposition_and_oos.png")


# ---------------------------------------------------------------------------
# Figure 10: Cross-Channel Common-Mode vs Differential-Mode (CH0/CH1)
# ---------------------------------------------------------------------------
def plot_cross_channel_differential(
    frame: ResampledFrame,
    ratio_result: Optional[Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
) -> Optional[str]:
    """1x3 cross-channel ratio analysis separating common-mode drift from load TCR mismatch."""
    if frame.ratio_ppm is None or ratio_result is None or len(frame.ch_i_ppm) < 2:
        return None

    eff_startup = ratio_result["effective_startup_hours"]
    ss_mask = frame.valid_mask & (frame.t_hr >= eff_startup)
    if int(np.sum(ss_mask)) < 15:
        ss_mask = frame.valid_mask

    ch_list = sorted(frame.ch_i_ppm.keys())[:2]
    t_ss = frame.t_hr[ss_mask]
    y0 = frame.ch_i_ppm[ch_list[0]][ss_mask]
    y1 = frame.ch_i_ppm[ch_list[1]][ss_mask]
    yr = frame.ratio_ppm[ss_mask]
    T_ss = frame.T_ext[ss_mask]
    e_ss = frame.e_ext[ss_mask]
    reg = ratio_result["steady_pw"]

    fig, axes = plt.subplots(1, 3, figsize=(14.0, 4.0))

    # (a) Time-series common-mode cancellation
    ax = axes[0]
    ax.plot(t_ss, y0 - float(np.mean(y0)), lw=1.1, color=PALETTE["blue"], alpha=0.75, label=f"CH{ch_list[0]} (centered)")
    ax.plot(t_ss, y1 - float(np.mean(y1)), lw=1.1, color=PALETTE["vermilion"], alpha=0.75, label=f"CH{ch_list[1]} (centered)")
    ax.plot(t_ss, yr - float(np.mean(yr)), lw=1.6, color=PALETTE["dark"], label=f"Ratio {frame.ratio_label}")
    c_t = reg.coefs["t_hr"]
    ax.text(
        0.04,
        0.95,
        f"Ratio time drift:\n{c_t.estimate:+.1f} ± {c_t.se:.1f} ppm/h (p={c_t.p_value:.2f})",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.9},
    )
    ax.set_title("(a) Common-Mode Slow Drift Cancellation", loc="left")
    ax.set_xlabel("Elapsed Time (hours)")
    ax.set_ylabel("Centered Drift (ppm)")
    ax.legend(loc="lower right", fontsize=7.5)

    # (b) Differential ratio vs T_ext (pure load TCR mismatch)
    ax = axes[1]
    yr_c = yr - float(np.mean(yr))
    ax.scatter(T_ss, yr_c, s=9, alpha=0.32, color=PALETTE["blue"], edgecolors="none")
    bx, by, bse = _binned_stats(T_ss, yr_c, n_bins=10)
    if len(bx) > 0:
        ax.errorbar(bx, by, yerr=1.96 * bse, fmt="o", markersize=4.5, capsize=2.5, color=PALETTE["blue"])
    c_T = reg.coefs["T_ext"]
    xs = np.linspace(float(np.min(T_ss)), float(np.max(T_ss)), 60)
    ax.plot(xs, c_T.estimate * (xs - float(np.mean(T_ss))), color=PALETTE["vermilion"], lw=1.9)
    ax.text(
        0.04,
        0.95,
        f"ΔTCR (CH0 − CH1):\n{c_T.estimate:+.1f} ± {c_T.se:.1f} ppm/°C (p={c_T.p_value:.4f})",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        fontweight="bold",
        bbox={"facecolor": "white", "edgecolor": PALETTE["blue"], "alpha": 0.9},
    )
    ax.set_title(f"(b) Differential {frame.ratio_label} vs. T_ext", loc="left")
    ax.set_xlabel("T_ext (°C)")
    ax.set_ylabel("Ratio Drift (ppm)")

    # (c) Differential ratio vs e_ext (null humidity check)
    ax = axes[2]
    ax.scatter(e_ss, yr_c, s=9, alpha=0.32, color=PALETTE["purple"], edgecolors="none")
    bx, by, bse = _binned_stats(e_ss, yr_c, n_bins=10)
    if len(bx) > 0:
        ax.errorbar(bx, by, yerr=1.96 * bse, fmt="o", markersize=4.5, capsize=2.5, color=PALETTE["purple"])
    c_e = reg.coefs["e_ext"]
    xs = np.linspace(float(np.min(e_ss)), float(np.max(e_ss)), 60)
    ax.plot(xs, c_e.estimate * (xs - float(np.mean(e_ss))), color=PALETTE["dark"], ls="--", lw=1.6)
    ax.text(
        0.04,
        0.95,
        f"Vapor Press. sensitivity:\n{c_e.estimate:+.1f} ± {c_e.se:.1f} ppm/hPa (p={c_e.p_value:.2f})",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.9},
    )
    ax.set_title(f"(c) Differential {frame.ratio_label} vs. e_ext (Null Check)", loc="left")
    ax.set_xlabel("Water Vapor Press. e_ext (hPa)")
    ax.set_ylabel("Ratio Drift (ppm)")

    return _save_fig(fig, out_dir / "10_cross_channel_differential.png")


# ---------------------------------------------------------------------------
# Figure 11: Environmental Sensor Cross-Validation (BME280 vs SHT31)
# ---------------------------------------------------------------------------
def plot_sensor_cross_validation(
    frame: ResampledFrame,
    out_dir: Path,
) -> str:
    """1x3 BME280 vs SHT31 cross-validation: VP tracking, RH-offset signature, and dT independence."""
    vm = frame.valid_mask
    t = frame.t_hr[vm]
    T_ext, RH_ext, e_ext = frame.T_ext[vm], frame.RH_ext[vm], frame.e_ext[vm]
    T_brd, RH_brd = frame.T_brd[vm], frame.RH_brd[vm]
    dT = frame.dT_brd_ext[vm]
    es_brd = 6.112 * np.exp(17.62 * T_brd / (243.12 + T_brd))
    e_brd = es_brd * (RH_brd / 100.0)

    ok = np.isfinite(e_ext) & np.isfinite(e_brd) & (e_ext > 0.1) & (RH_ext > 1.0)
    t_ok, e_ext_ok, e_brd_ok = t[ok], e_ext[ok], e_brd[ok]
    RH_ext_ok, dT_ok = RH_ext[ok], dT[ok]
    ratio = e_brd_ok / e_ext_ok

    r_vp = float(np.corrcoef(e_ext_ok, e_brd_ok)[0, 1]) if len(e_ext_ok) >= 3 else float("nan")
    r_rh = float(np.corrcoef(ratio, RH_ext_ok)[0, 1]) if len(ratio) >= 3 else float("nan")
    r_dt = float(np.corrcoef(ratio, dT_ok)[0, 1]) if len(ratio) >= 3 else float("nan")
    mean_diff = float(np.mean(e_brd_ok - e_ext_ok))
    rh_excess = float(np.mean(RH_brd[ok] - (e_ext_ok / es_brd[ok] * 100.0)))

    fig, axes = plt.subplots(1, 3, figsize=(14.2, 4.2))

    # (a) Water vapor pressure tracking
    ax = axes[0]
    ax.plot(t_ok, e_ext_ok, lw=1.35, color=PALETTE["blue"], label="e_ext (BME280, suspended)")
    ax.plot(t_ok, e_brd_ok, lw=1.35, color=PALETTE["vermilion"], label="e_brd (SHT31, on-board)")
    ax.fill_between(t_ok, e_ext_ok, e_brd_ok, color=PALETTE["amber"], alpha=0.14, label=f"Offset {mean_diff:+.2f} hPa")
    ax.text(
        0.04,
        0.95,
        f"Pearson r = {r_vp:.3f}\nMean e_brd − e_ext = {mean_diff:+.2f} hPa",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        fontweight="bold",
        bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.92},
    )
    ax.set_title("(a) Water Vapor Pressure Tracking (BME280 vs. SHT31)", loc="left")
    ax.set_xlabel("Elapsed Time (hours)")
    ax.set_ylabel("Water Vapor Pressure e (hPa)")
    ax.legend(loc="lower right", fontsize=7.4)

    # (b) Ratio vs RH_ext (additive RH offset diagnostic)
    ax = axes[1]
    ax.scatter(RH_ext_ok, ratio, s=9, alpha=0.32, color=PALETTE["purple"], edgecolors="none")
    bx, by, bse = _binned_stats(RH_ext_ok, ratio, n_bins=10)
    if len(bx) > 0:
        ax.errorbar(bx, by, yerr=1.96 * bse, fmt="o", markersize=4.2, capsize=2.5, color=PALETTE["purple"], label="Decile mean ±95% CI")
    xs = np.linspace(float(np.min(RH_ext_ok)), float(np.max(RH_ext_ok)), 80)
    # Theoretical 1 + delta_RH / RH curve (fitted via median implied additive offset)
    implied_dRH = float(np.median((ratio - 1.0) * RH_ext_ok))
    ax.plot(xs, 1.0 + implied_dRH / xs, color=PALETTE["dark"], ls="--", lw=1.6, label=f"1 + ΔRH/RH (Δ≈{implied_dRH:+.1f}%RH)")
    ax.axhline(1.0, color=PALETTE["gray"], ls=":", lw=0.9)
    ax.text(
        0.04,
        0.95,
        f"r(ratio, RH_ext) = {r_rh:+.3f}\nImplied RH offset ≈ {rh_excess:+.1f}%RH",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        fontweight="bold",
        bbox={"facecolor": "white", "edgecolor": PALETTE["purple"], "alpha": 0.92},
    )
    ax.set_title("(b) Additive RH Offset Signature (e_brd / e_ext vs. RH)", loc="left")
    ax.set_xlabel("External RH_ext (%RH)")
    ax.set_ylabel("Vapor Pressure Ratio (e_brd / e_ext)")
    ax.legend(loc="lower left", fontsize=7.4)

    # (c) Ratio vs dT (ruling out PCB thermal gradient)
    ax = axes[2]
    sc = ax.scatter(dT_ok, ratio, c=RH_ext_ok, cmap="viridis", s=10, alpha=0.55, edgecolors="none")
    bx, by, bse = _binned_stats(dT_ok, ratio, n_bins=8)
    if len(bx) > 0:
        ax.errorbar(bx, by, yerr=1.96 * bse, fmt="o", markersize=4.5, capsize=2.5, color=PALETTE["vermilion"], label="Binned mean ±95% CI")
    ax.axhline(1.0, color=PALETTE["gray"], ls=":", lw=0.9)
    cbar = fig.colorbar(sc, ax=ax, fraction=0.046, pad=0.03)
    cbar.set_label("RH_ext (%)")
    ax.text(
        0.04,
        0.95,
        f"r(ratio, dT) = {r_dt:+.3f}\nOffset persists at low dT\n→ NOT PCB heating",
        transform=ax.transAxes,
        va="top",
        fontsize=7.8,
        bbox={"facecolor": "white", "edgecolor": "#D0D7DE", "alpha": 0.92},
    )
    ax.set_title("(c) Independence from Board Heating (Ratio vs. dT)", loc="left")
    ax.set_xlabel("Board Gradient dT = T_brd − T_ext (°C)")
    ax.set_ylabel("Vapor Pressure Ratio (e_brd / e_ext)")
    ax.legend(loc="lower left", fontsize=7.4)

    return _save_fig(fig, out_dir / "11_sensor_cross_validation.png")


def generate_all_plots(
    ds: TelemetryDataset,
    frame: ResampledFrame,
    ch_results: Dict[int, Dict[str, Any]],
    startup_hours: float,
    out_dir: Path,
    vif_raw: Optional[VifDiagnostics] = None,
    vif_orth: Optional[VifDiagnostics] = None,
    ratio_result: Optional[Dict[str, Any]] = None,
) -> List[str]:
    """Generate the full publication-grade diagnostic plot suite in out_dir."""
    out_dir.mkdir(parents=True, exist_ok=True)
    files: List[str] = [
        plot_overview_timeseries(ds, frame, startup_hours, out_dir),
        plot_startup_and_ramp_mechanisms(ds, frame, ch_results, startup_hours, out_dir),
        plot_error_budget_and_collinearity(frame, vif_raw, vif_orth, startup_hours, out_dir),
        plot_audit_quantization_sentinels(ds, out_dir),
        plot_partial_residual_decomposition(frame, ch_results, startup_hours, out_dir),
        plot_regression_comparison(ch_results, out_dir),
        plot_dynamics_ccf_dlm(ch_results, out_dir),
        plot_multiscale_hysteresis_residuals(frame, ch_results, startup_hours, out_dir),
        plot_signal_decomposition_and_oos(frame, ch_results, startup_hours, out_dir),
    ]
    diff_plot = plot_cross_channel_differential(frame, ratio_result, startup_hours, out_dir)
    if diff_plot is not None:
        files.append(diff_plot)
    files.append(plot_sensor_cross_validation(frame, out_dir))
    return files
