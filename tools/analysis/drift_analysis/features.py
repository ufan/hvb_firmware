# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Thermodynamic feature engineering, uniform resampling, and VIF diagnostics."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np

from .ingest import TelemetryDataset

ORTHOGONAL_FEATURES: Tuple[str, ...] = (
    "T_ext",
    "dT_brd_ext",
    "e_ext",
    "P_ext",
    "t_hr",
)

RAW_COLLINEAR_FEATURES: Tuple[str, ...] = (
    "T_ext",
    "T_brd",
    "RH_ext",
    "P_ext",
    "t_hr",
)


@dataclass
class ResampledFrame:
    dt_s: int
    bin_ts_ms: np.ndarray
    t_hr: np.ndarray
    T_ext: np.ndarray
    RH_ext: np.ndarray
    P_ext: np.ndarray
    T_brd: np.ndarray
    RH_brd: np.ndarray
    dT_brd_ext: np.ndarray
    e_ext: np.ndarray
    e_brd: np.ndarray
    dew_point_ext: np.ndarray
    dew_margin_ext: np.ndarray
    sample_counts: np.ndarray
    ch_i_a: Dict[int, np.ndarray]
    ch_v_v: Dict[int, np.ndarray]
    ch_i_ppm: Dict[int, np.ndarray]
    ch_i_ref_a: Dict[int, float]
    ratio_ppm: Optional[np.ndarray]
    ratio_label: Optional[str]
    valid_mask: np.ndarray
    interpolated_bins: Dict[str, int]
    ch_v_ppm: Dict[int, np.ndarray] = None  # type: ignore[assignment]
    ch_g_ppm: Dict[int, np.ndarray] = None  # type: ignore[assignment]
    ch_v_ref_v: Dict[int, float] = None     # type: ignore[assignment]
    ch_g_ref_s: Dict[int, float] = None     # type: ignore[assignment]

    def feature_matrix(self, names: Sequence[str], mask: Optional[np.ndarray] = None) -> np.ndarray:
        """Assemble N x p feature matrix for requested feature names."""
        cols = []
        for name in names:
            if not hasattr(self, name):
                raise KeyError(f"Unknown feature column: {name}")
            arr = getattr(self, name)
            cols.append(arr if mask is None else arr[mask])
        return np.column_stack(cols)


@dataclass
class VifDiagnostics:
    feature_names: List[str]
    vifs: Dict[str, float]
    max_vif: float
    condition_number: float
    corr_matrix: np.ndarray


def saturation_vapor_pressure_hpa(temp_c: np.ndarray | float) -> np.ndarray:
    """WMO (2008) / Magnus-Tetens saturation vapor pressure over liquid water [hPa]."""
    t = np.asarray(temp_c, dtype=np.float64)
    return 6.112 * np.exp((17.62 * t) / (243.12 + t))


def vapor_pressure_hpa(temp_c: np.ndarray | float, rh_pct: np.ndarray | float) -> np.ndarray:
    """Actual water vapor partial pressure e = (RH / 100) * e_s(T) [hPa]."""
    rh = np.asarray(rh_pct, dtype=np.float64)
    return (rh / 100.0) * saturation_vapor_pressure_hpa(temp_c)


def dew_point_c(temp_c: np.ndarray | float, rh_pct: np.ndarray | float) -> np.ndarray:
    """Dew point temperature [degC] via inverse WMO Magnus-Tetens."""
    t = np.asarray(temp_c, dtype=np.float64)
    rh = np.asarray(rh_pct, dtype=np.float64)
    with np.errstate(divide="ignore", invalid="ignore"):
        rh_pos = np.where(rh > 0.0, rh, np.nan)
        gamma = np.log(rh_pos / 100.0) + (17.62 * t) / (243.12 + t)
        return (243.12 * gamma) / (17.62 - gamma)


def _bin_nanmean(
    bin_idx: np.ndarray,
    values: np.ndarray,
    n_bins: int,
    min_count: int = 1,
) -> np.ndarray:
    """Compute per-bin arithmetic mean ignoring NaNs."""
    out = np.full(n_bins, np.nan, dtype=np.float64)
    finite = np.isfinite(values)
    if not np.any(finite):
        return out
    b = bin_idx[finite]
    v = values[finite]
    counts = np.bincount(b, minlength=n_bins)
    sums = np.bincount(b, weights=v, minlength=n_bins)
    ok = counts >= min_count
    out[ok] = sums[ok] / counts[ok]
    return out


def _interpolate_short_gaps(arr: np.ndarray, max_gap: int = 2) -> Tuple[np.ndarray, int]:
    """Linearly interpolate interior NaN runs of length <= max_gap."""
    out = arr.copy()
    n = len(out)
    nans = ~np.isfinite(out)
    if not np.any(nans) or np.all(nans):
        return out, 0

    filled = 0
    i = 0
    while i < n:
        if nans[i]:
            j = i
            while j < n and nans[j]:
                j += 1
            gap_len = j - i
            if i > 0 and j < n and gap_len <= max_gap:
                x0, x1 = float(out[i - 1]), float(out[j])
                for k in range(gap_len):
                    frac = (k + 1) / (gap_len + 1)
                    out[i + k] = x0 + frac * (x1 - x0)
                filled += gap_len
            i = j
        else:
            i += 1
    return out, filled


def resample_dataset(
    ds: TelemetryDataset,
    dt_s: int = 60,
    min_bin_coverage: float = 0.25,
    max_interp_gap_bins: int = 2,
    ref_start_hours: float = 2.0,
) -> ResampledFrame:
    """Resample 1 Hz dataset onto a uniform dt_s grid and compute orthogonal features."""
    if dt_s <= 0:
        raise ValueError(f"dt_s must be positive, got {dt_s}")

    t_s = ds.t_rel_s
    n_bins = int(np.floor(t_s[-1] / dt_s)) + 1
    bin_idx = np.floor(t_s / dt_s).astype(np.int64)
    bin_idx = np.clip(bin_idx, 0, n_bins - 1)

    sample_counts = np.bincount(bin_idx, minlength=n_bins)
    min_count = max(1, int(np.floor(dt_s * min_bin_coverage)))

    bin_ts_ms = ds.ts_ms[0] + (np.arange(n_bins, dtype=np.int64) * dt_s + dt_s // 2) * 1000
    t_hr = (np.arange(n_bins, dtype=np.float64) * dt_s + 0.5 * dt_s) / 3600.0

    raw_series = {
        "T_ext": _bin_nanmean(bin_idx, ds.ext_temp_c, n_bins, min_count=1),
        "RH_ext": _bin_nanmean(bin_idx, ds.ext_rh_pct, n_bins, min_count=1),
        "P_ext": _bin_nanmean(bin_idx, ds.ext_press_hpa, n_bins, min_count=1),
        "T_brd": _bin_nanmean(bin_idx, ds.board_temp_c, n_bins, min_count=1),
        "RH_brd": _bin_nanmean(bin_idx, ds.board_rh_pct, n_bins, min_count=1),
    }

    interpolated_bins: Dict[str, int] = {}
    cleaned: Dict[str, np.ndarray] = {}
    for name, arr in raw_series.items():
        # Mask low-coverage bins before gap interpolation
        arr_cov = np.where(sample_counts >= min_count, arr, np.nan)
        interp, n_filled = _interpolate_short_gaps(arr_cov, max_gap=max_interp_gap_bins)
        cleaned[name] = interp
        interpolated_bins[name] = n_filled

    T_ext = cleaned["T_ext"]
    RH_ext = cleaned["RH_ext"]
    P_ext = cleaned["P_ext"]
    T_brd = cleaned["T_brd"]
    RH_brd = cleaned["RH_brd"]

    dT_brd_ext = T_brd - T_ext
    e_ext = vapor_pressure_hpa(T_ext, RH_ext)
    e_brd = vapor_pressure_hpa(T_brd, RH_brd)
    td_ext = dew_point_c(T_ext, RH_ext)
    dew_margin_ext = T_ext - td_ext

    ch_i_a: Dict[int, np.ndarray] = {}
    ch_v_v: Dict[int, np.ndarray] = {}
    ch_i_ppm: Dict[int, np.ndarray] = {}
    ch_i_ref_a: Dict[int, float] = {}
    ch_v_ppm: Dict[int, np.ndarray] = {}
    ch_g_ppm: Dict[int, np.ndarray] = {}
    ch_v_ref_v: Dict[int, float] = {}
    ch_g_ref_s: Dict[int, float] = {}

    for ch, c_data in ds.channels.items():
        i_bin = np.where(
            sample_counts >= min_count,
            _bin_nanmean(bin_idx, c_data.i_a, n_bins, min_count=1),
            np.nan,
        )
        v_bin = np.where(
            sample_counts >= min_count,
            _bin_nanmean(bin_idx, c_data.v_v, n_bins, min_count=1),
            np.nan,
        )
        i_bin, n_i_fill = _interpolate_short_gaps(i_bin, max_gap=max_interp_gap_bins)
        v_bin, _ = _interpolate_short_gaps(v_bin, max_gap=max_interp_gap_bins)
        interpolated_bins[f"ch{ch}_i_a"] = n_i_fill

        # Steady-state reference current (fallback to full-window mean if shorter than ref_start_hours)
        ss_mask = (t_hr >= ref_start_hours) & np.isfinite(i_bin)
        if np.any(ss_mask):
            i_ref = float(np.mean(i_bin[ss_mask]))
        else:
            finite_i = i_bin[np.isfinite(i_bin)]
            i_ref = float(np.mean(finite_i)) if len(finite_i) > 0 else float("nan")

        if np.isfinite(i_ref) and abs(i_ref) > 0.0:
            i_ppm = ((i_bin - i_ref) / i_ref) * 1e6
        else:
            i_ppm = np.full_like(i_bin, np.nan)

        # Compute V_ppm and apparent conductance G_ppm = (I/V) ppm ONLY when V passes the dither gate
        qa_v = ds.quantization_audits.get(f"ch{ch}_v_v")
        v_dither_ok = (qa_v is not None) and (not qa_v.under_dithered)
        ss_v = (t_hr >= ref_start_hours) & np.isfinite(v_bin)
        if np.any(ss_v):
            v_ref = float(np.mean(v_bin[ss_v]))
        else:
            fin_v = v_bin[np.isfinite(v_bin)]
            v_ref = float(np.mean(fin_v)) if len(fin_v) > 0 else float("nan")

        if np.isfinite(v_ref) and abs(v_ref) > 0.0:
            v_ppm = ((v_bin - v_ref) / v_ref) * 1e6
        else:
            v_ppm = np.full_like(v_bin, np.nan)

        if v_dither_ok and np.isfinite(v_ref) and abs(v_ref) > 0.0:
            with np.errstate(divide="ignore", invalid="ignore"):
                g_bin = np.where(np.abs(v_bin) > 0.0, i_bin / v_bin, np.nan)
            ss_g = (t_hr >= ref_start_hours) & np.isfinite(g_bin)
            if np.any(ss_g):
                g_ref = float(np.mean(g_bin[ss_g]))
            else:
                fin_g = g_bin[np.isfinite(g_bin)]
                g_ref = float(np.mean(fin_g)) if len(fin_g) > 0 else float("nan")
            if np.isfinite(g_ref) and abs(g_ref) > 0.0:
                ch_g_ppm[ch] = ((g_bin - g_ref) / g_ref) * 1e6
                ch_g_ref_s[ch] = g_ref

        ch_i_a[ch] = i_bin
        ch_v_v[ch] = v_bin
        ch_i_ppm[ch] = i_ppm
        ch_i_ref_a[ch] = i_ref
        ch_v_ppm[ch] = v_ppm
        ch_v_ref_v[ch] = v_ref

    # Cross-channel ratio drift when >= 2 channels are present
    ratio_ppm: Optional[np.ndarray] = None
    ratio_label: Optional[str] = None
    ch_sorted = sorted(ch_i_a.keys())
    if len(ch_sorted) >= 2:
        c0, c1 = ch_sorted[0], ch_sorted[1]
        with np.errstate(divide="ignore", invalid="ignore"):
            r_raw = np.where(np.abs(ch_i_a[c1]) > 0, ch_i_a[c0] / ch_i_a[c1], np.nan)
        ss_r = (t_hr >= ref_start_hours) & np.isfinite(r_raw)
        if np.any(ss_r):
            r_ref = float(np.mean(r_raw[ss_r]))
        else:
            fin_r = r_raw[np.isfinite(r_raw)]
            r_ref = float(np.mean(fin_r)) if len(fin_r) > 0 else float("nan")
        if np.isfinite(r_ref) and abs(r_ref) > 0:
            ratio_ppm = ((r_raw - r_ref) / r_ref) * 1e6
            ratio_label = f"ch{c0}/ch{c1}"

    valid_mask = (
        np.isfinite(T_ext)
        & np.isfinite(dT_brd_ext)
        & np.isfinite(e_ext)
        & np.isfinite(P_ext)
        & np.isfinite(t_hr)
    )
    for ch in ch_sorted:
        valid_mask &= np.isfinite(ch_i_ppm[ch])

    return ResampledFrame(
        dt_s=dt_s,
        bin_ts_ms=bin_ts_ms,
        t_hr=t_hr,
        T_ext=T_ext,
        RH_ext=RH_ext,
        P_ext=P_ext,
        T_brd=T_brd,
        RH_brd=RH_brd,
        dT_brd_ext=dT_brd_ext,
        e_ext=e_ext,
        e_brd=e_brd,
        dew_point_ext=td_ext,
        dew_margin_ext=dew_margin_ext,
        sample_counts=sample_counts,
        ch_i_a=ch_i_a,
        ch_v_v=ch_v_v,
        ch_i_ppm=ch_i_ppm,
        ch_i_ref_a=ch_i_ref_a,
        ratio_ppm=ratio_ppm,
        ratio_label=ratio_label,
        valid_mask=valid_mask,
        interpolated_bins=interpolated_bins,
        ch_v_ppm=ch_v_ppm,
        ch_g_ppm=ch_g_ppm,
        ch_v_ref_v=ch_v_ref_v,
        ch_g_ref_s=ch_g_ref_s,
    )


def compute_vif(X: np.ndarray, feature_names: Sequence[str]) -> VifDiagnostics:
    """Compute Variance Inflation Factors and condition number for feature matrix X."""
    X = np.asarray(X, dtype=np.float64)
    names = list(feature_names)
    if X.ndim != 2 or X.shape[1] != len(names):
        raise ValueError("X shape does not match feature_names length.")
    n, p = X.shape
    if n <= p + 1:
        raise ValueError(f"Insufficient observations ({n}) for {p} features.")

    means = np.mean(X, axis=0)
    stds = np.std(X, axis=0, ddof=1)
    if np.any(stds == 0):
        raise ValueError("One or more features have zero variance; VIF is undefined.")

    Z = (X - means) / stds
    corr = (Z.T @ Z) / (n - 1)
    cond = float(np.linalg.cond(Z))

    vifs: Dict[str, float] = {}
    for j, name in enumerate(names):
        y_j = X[:, j]
        others = [k for k in range(p) if k != j]
        X_other = np.column_stack([np.ones(n, dtype=np.float64), X[:, others]])
        beta, _, _, _ = np.linalg.lstsq(X_other, y_j, rcond=None)
        resid = y_j - X_other @ beta
        ss_res = float(np.sum(resid ** 2))
        ss_tot = float(np.sum((y_j - np.mean(y_j)) ** 2))
        r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else 1.0
        vif = float("inf") if r2 >= 1.0 - 1e-12 else float(1.0 / (1.0 - r2))
        vifs[name] = vif

    max_vif = max(vifs.values()) if vifs else 0.0
    return VifDiagnostics(
        feature_names=names,
        vifs=vifs,
        max_vif=max_vif,
        condition_number=cond,
        corr_matrix=corr,
    )
