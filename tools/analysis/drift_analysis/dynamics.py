# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Dynamic lag identification: pre-whitened CCF, DLM step response, Granger test."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from scipy import stats as sp_stats

from .stats import newey_west_cov


@dataclass
class CcfResult:
    driver_name: str
    ar_order: int
    n_eff: int
    lags: np.ndarray
    ccf: np.ndarray
    conf_95: float
    peak_causal_lag: int
    peak_causal_ccf: float
    significant_causal_lags: List[int]
    significant_anticausal_lags: List[int]


@dataclass
class DlmResult:
    driver_name: str
    control_names: List[str]
    max_lag: int
    dt_s: int
    n_obs: int
    df_resid: int
    hac_max_lag: int
    lags: np.ndarray
    lag_min: np.ndarray
    weights: np.ndarray
    weight_se: np.ndarray
    cum_response: np.ndarray
    cum_se: np.ndarray
    cum_ci_low: np.ndarray
    cum_ci_high: np.ndarray
    r2: float

    def milestone_summary(self, horizons_steps: Sequence[int] = (0, 2, 5, 10, 20, 30)) -> Dict[int, Dict[str, float]]:
        out: Dict[int, Dict[str, float]] = {}
        for h in horizons_steps:
            if 0 <= h <= self.max_lag:
                out[int(h)] = {
                    "lag_min": float(self.lag_min[h]),
                    "cum_response": float(self.cum_response[h]),
                    "se": float(self.cum_se[h]),
                    "ci_low": float(self.cum_ci_low[h]),
                    "ci_high": float(self.cum_ci_high[h]),
                }
        return out


@dataclass
class GrangerResult:
    driver_name: str
    order: int
    n_obs: int
    forward_f: float
    forward_p: float
    reverse_f: float
    reverse_p: float


def _fit_ar_bic(x: np.ndarray, max_p: int = 10) -> Tuple[int, np.ndarray, float]:
    """Select AR(p) model for demeaned series x by BIC (NaN-gap safe)."""
    x = np.asarray(x, dtype=np.float64)
    fin = np.isfinite(x)
    n_fin = int(np.sum(fin))
    if n_fin < 10:
        return 1, np.zeros(1, dtype=np.float64), 0.0
    x = x - float(np.nanmean(x))
    n = len(x)
    max_p = max(1, min(max_p, n_fin // 10))

    best_bic = float("inf")
    best_p = 1
    best_phi = np.zeros(1, dtype=np.float64)
    best_c = 0.0

    for p in range(1, max_p + 1):
        y_all = x[p:]
        n_rows = len(y_all)
        cols = [np.ones(n_rows, dtype=np.float64)] + [x[p - j : n - j] for j in range(1, p + 1)]
        X_all = np.column_stack(cols)
        ok = np.isfinite(y_all) & np.all(np.isfinite(X_all), axis=1)
        n_eff = int(np.sum(ok))
        if n_eff <= p + 2:
            continue
        y = y_all[ok]
        X = X_all[ok]
        beta, _, _, _ = np.linalg.lstsq(X, y, rcond=None)
        resid = y - X @ beta
        sigma2 = max(float(np.mean(resid ** 2)), 1e-18)
        bic = n_eff * np.log(sigma2) + (p + 1) * np.log(n_eff)
        if bic < best_bic:
            best_bic = bic
            best_p = p
            best_c = float(beta[0])
            best_phi = beta[1:].copy()

    return best_p, best_phi, best_c


def _apply_ar_filter(series: np.ndarray, phi: np.ndarray, const: float = 0.0) -> np.ndarray:
    """Apply AR(p) whitening filter e_t = s_t - const - sum_{j=1}^p phi_j s_{t-j} (NaN-safe)."""
    s = np.asarray(series, dtype=np.float64)
    mean_s = float(np.nanmean(s)) if np.any(np.isfinite(s)) else 0.0
    s = s - mean_s
    p = len(phi)
    n = len(s)
    out = s[p:].copy() - const
    for j in range(1, p + 1):
        out -= phi[j - 1] * s[p - j : n - j]
    return out


def prewhitened_ccf(
    x: np.ndarray,
    y: np.ndarray,
    driver_name: str = "T_ext",
    max_lag: int = 30,
    ar_max_p: int = 10,
) -> CcfResult:
    """Compute pre-whitened CCF between first-differenced x and y (NaN-gap safe).

    Positive lag k > 0 means x_{t-k} correlates with y_t (x leads y).
    """
    dx = np.diff(np.asarray(x, dtype=np.float64))
    dy = np.diff(np.asarray(y, dtype=np.float64))
    if len(dx) != len(dy):
        raise ValueError("x and y must have identical lengths.")
    if len(dx) < max_lag + 15:
        raise ValueError(f"Series too short ({len(dx)}) for max_lag={max_lag}.")

    p, phi, c = _fit_ar_bic(dx, max_p=ar_max_p)
    alpha = _apply_ar_filter(dx, phi, const=c)
    beta = _apply_ar_filter(dy, phi, const=0.0)

    fin_a = np.isfinite(alpha)
    fin_b = np.isfinite(beta)
    if np.any(fin_a):
        alpha = alpha - float(np.nanmean(alpha))
    if np.any(fin_b):
        beta = beta - float(np.nanmean(beta))

    both0 = fin_a & fin_b
    n_eff = int(np.sum(both0))
    if n_eff < 10:
        raise ValueError(f"Insufficient finite pre-whitened pairs (n_eff={n_eff}) for CCF.")

    denom = float(np.sqrt(np.nansum(alpha[fin_a] ** 2) * np.nansum(beta[fin_b] ** 2)))

    lags = np.arange(-max_lag, max_lag + 1, dtype=int)
    ccf_vals = np.zeros(len(lags), dtype=np.float64)
    if denom > 0:
        for idx, k in enumerate(lags):
            if k == 0:
                ok = fin_a & fin_b
                if np.any(ok):
                    ccf_vals[idx] = float(np.sum(alpha[ok] * beta[ok]) / denom)
            elif k > 0:
                # alpha_{t-k} vs beta_t
                a_sub, b_sub = alpha[:-k], beta[k:]
                ok = np.isfinite(a_sub) & np.isfinite(b_sub)
                if np.any(ok):
                    ccf_vals[idx] = float(np.sum(a_sub[ok] * b_sub[ok]) / denom)
            else:
                # k < 0: alpha_{t+|k|} vs beta_t (anti-causal)
                m = -k
                a_sub, b_sub = alpha[m:], beta[:-m]
                ok = np.isfinite(a_sub) & np.isfinite(b_sub)
                if np.any(ok):
                    ccf_vals[idx] = float(np.sum(a_sub[ok] * b_sub[ok]) / denom)

    conf_95 = float(1.96 / np.sqrt(n_eff))
    causal_mask = lags >= 0
    causal_lags = lags[causal_mask]
    causal_ccf = ccf_vals[causal_mask]
    peak_i = int(np.argmax(np.abs(causal_ccf)))
    peak_lag = int(causal_lags[peak_i])
    peak_val = float(causal_ccf[peak_i])

    sig_causal = [int(l) for l, v in zip(causal_lags, causal_ccf) if abs(v) > conf_95]
    anti_mask = lags < 0
    sig_anti = [int(l) for l, v in zip(lags[anti_mask], ccf_vals[anti_mask]) if abs(v) > conf_95]

    return CcfResult(
        driver_name=driver_name,
        ar_order=int(p),
        n_eff=n_eff,
        lags=lags,
        ccf=ccf_vals,
        conf_95=conf_95,
        peak_causal_lag=peak_lag,
        peak_causal_ccf=peak_val,
        significant_causal_lags=sig_causal,
        significant_anticausal_lags=sig_anti,
    )


def fit_dlm(
    y: np.ndarray,
    x_driver: np.ndarray,
    driver_name: str = "T_ext",
    controls: Optional[np.ndarray] = None,
    control_names: Optional[Sequence[str]] = None,
    max_lag: int = 30,
    dt_s: int = 60,
    hac_max_lag: Optional[int] = None,
) -> DlmResult:
    """Estimate finite Distributed Lag Model in first differences with HAC 95% CIs.

    dy_t = c + sum_{k=0}^{K} w_k dx_{t-k} + gamma^T dZ_t + u_t
    Cumulative step response S(h) = sum_{k=0}^{h} w_k.
    """
    y = np.asarray(y, dtype=np.float64)
    x = np.asarray(x_driver, dtype=np.float64)
    if len(y) != len(x):
        raise ValueError("y and x_driver must have identical lengths.")

    dy = np.diff(y)
    dx = np.diff(x)
    n_diff = len(dy)
    if n_diff <= max_lag + 10:
        raise ValueError(f"Series too short ({n_diff}) for DLM max_lag={max_lag}.")

    y_all = dy[max_lag:]
    n_rows = len(y_all)
    # Build design matrix: [intercept, dx_t, dx_{t-1}, ..., dx_{t-K}, dZ_t]
    lag_cols = [dx[max_lag - k : n_diff - k] for k in range(max_lag + 1)]
    cols = [np.ones(n_rows, dtype=np.float64), *lag_cols]

    c_names: List[str] = []
    if controls is not None:
        Z = np.asarray(controls, dtype=np.float64)
        if Z.ndim == 1:
            Z = Z[:, None]
        if Z.shape[0] != len(y):
            raise ValueError("controls row count must match y.")
        dZ = np.diff(Z, axis=0)[max_lag:, :]
        for j in range(dZ.shape[1]):
            cols.append(dZ[:, j])
        c_names = list(control_names) if control_names is not None else [f"ctrl_{j}" for j in range(dZ.shape[1])]

    Xd_all = np.column_stack(cols)
    ok = np.isfinite(y_all) & np.all(np.isfinite(Xd_all), axis=1)
    y_reg = y_all[ok]
    Xd = Xd_all[ok]
    ok_idx = np.flatnonzero(ok)

    n_obs = len(y_reg)
    k_params = Xd.shape[1]
    df_resid = n_obs - k_params
    if df_resid <= 5:
        raise ValueError(f"Insufficient degrees of freedom (df_resid={df_resid}) for DLM.")

    beta, _, _, _ = np.linalg.lstsq(Xd, y_reg, rcond=None)
    resid = y_reg - Xd @ beta
    cov, used_hac_lag = newey_west_cov(Xd, resid, max_lag=hac_max_lag, time_idx=ok_idx)

    # Extract lag weights (indices 1 .. max_lag+1) and their covariance submatrix
    w_slice = slice(1, max_lag + 2)
    w = beta[w_slice]
    cov_w = cov[w_slice, w_slice]
    w_se = np.sqrt(np.maximum(np.diag(cov_w), 0.0))

    # Cumulative step response S = L @ w where L is lower-triangular ones
    L = np.tril(np.ones((max_lag + 1, max_lag + 1), dtype=np.float64))
    cum_resp = L @ w
    cum_cov = L @ cov_w @ L.T
    cum_se = np.sqrt(np.maximum(np.diag(cum_cov), 0.0))
    t_crit = float(sp_stats.t.ppf(0.975, df_resid))

    ss_res = float(np.sum(resid ** 2))
    ss_tot = float(np.sum((y_reg - np.mean(y_reg)) ** 2))
    r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else float("nan")

    lags = np.arange(0, max_lag + 1, dtype=int)
    lag_min = lags * (dt_s / 60.0)

    return DlmResult(
        driver_name=driver_name,
        control_names=c_names,
        max_lag=int(max_lag),
        dt_s=int(dt_s),
        n_obs=int(n_obs),
        df_resid=int(df_resid),
        hac_max_lag=int(used_hac_lag),
        lags=lags,
        lag_min=lag_min,
        weights=w,
        weight_se=w_se,
        cum_response=cum_resp,
        cum_se=cum_se,
        cum_ci_low=cum_resp - t_crit * cum_se,
        cum_ci_high=cum_resp + t_crit * cum_se,
        r2=float(r2),
    )


def _granger_one_way(target: np.ndarray, cause: np.ndarray, order: int) -> Tuple[float, float, int]:
    """F-test for whether lagged `cause` improves prediction of `target` beyond its own lags (NaN-safe)."""
    n = len(target)
    if n <= 2 * order + 5:
        raise ValueError(f"Series too short ({n}) for Granger order={order}.")
    y_all = target[order:]
    n_rows = len(y_all)
    own_lags = [target[order - j : n - j] for j in range(1, order + 1)]
    cause_lags = [cause[order - j : n - j] for j in range(1, order + 1)]

    Xr_all = np.column_stack([np.ones(n_rows), *own_lags])
    Xu_all = np.column_stack([np.ones(n_rows), *own_lags, *cause_lags])
    ok = np.isfinite(y_all) & np.all(np.isfinite(Xu_all), axis=1)
    y = y_all[ok]
    Xr = Xr_all[ok]
    Xu = Xu_all[ok]
    n_obs = len(y)
    if n_obs <= Xu.shape[1] + 2:
        raise ValueError(f"Insufficient finite observations ({n_obs}) for Granger order={order}.")

    br, _, _, _ = np.linalg.lstsq(Xr, y, rcond=None)
    bu, _, _, _ = np.linalg.lstsq(Xu, y, rcond=None)
    rss_r = float(np.sum((y - Xr @ br) ** 2))
    rss_u = float(np.sum((y - Xu @ bu) ** 2))

    df_num = order
    df_den = n_obs - Xu.shape[1]
    if rss_u <= 0 or df_den <= 0:
        return float("nan"), float("nan"), n_obs

    f_stat = ((rss_r - rss_u) / df_num) / (rss_u / df_den)
    f_stat = max(0.0, float(f_stat))
    p_val = float(sp_stats.f.sf(f_stat, df_num, df_den))
    return f_stat, p_val, n_obs


def granger_causality_test(
    x: np.ndarray,
    y: np.ndarray,
    driver_name: str = "T_ext",
    order: int = 5,
) -> GrangerResult:
    """Bidirectional Granger causality F-test on stationary first differences."""
    dx = np.diff(np.asarray(x, dtype=np.float64))
    dy = np.diff(np.asarray(y, dtype=np.float64))
    fwd_f, fwd_p, n_obs = _granger_one_way(dy, dx, order=order)
    rev_f, rev_p, _ = _granger_one_way(dx, dy, order=order)
    return GrangerResult(
        driver_name=driver_name,
        order=int(order),
        n_obs=int(n_obs),
        forward_f=fwd_f,
        forward_p=fwd_p,
        reverse_f=rev_f,
        reverse_p=rev_p,
    )
