# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Rigorous time-series regression estimators (OLS, Newey-West HAC, Prais-Winsten GLS)."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from scipy import optimize, stats as sp_stats


@dataclass
class CoefStats:
    name: str
    estimate: float
    se: float
    t_stat: float
    p_value: float
    ci_low: float
    ci_high: float


@dataclass
class RegressionResult:
    method: str
    n_obs: int
    df_resid: int
    coefs: Dict[str, CoefStats]
    r2: float
    adj_r2: float
    resid_std: float
    durbin_watson: float
    resid_rho1: float
    ar1_rho: Optional[float] = None
    hac_max_lag: Optional[int] = None
    n_iter: Optional[int] = None
    residuals: np.ndarray = field(default_factory=lambda: np.array([]), repr=False)
    fitted: np.ndarray = field(default_factory=lambda: np.array([]), repr=False)


@dataclass
class MultiscaleDiffResult:
    horizon_steps: int
    horizon_min: float
    reg: RegressionResult


@dataclass
class RelaxationFit:
    converged: bool
    n_obs: int
    amplitude_ppm: float
    tau_hr: float
    asymptote_ppm: float
    total_change_ppm: float
    r2: float
    rmse_ppm: float


@dataclass
class SubperiodValidationResult:
    blocks: List[Tuple[str, float, float, RegressionResult]]
    oos_rmse_ppm: Optional[float]
    oos_r2: Optional[float]
    baseline_std_ppm: Optional[float]


@dataclass
class HysteresisResult:
    cooling_n: int
    warming_n: int
    cooling_reg: Optional[RegressionResult]
    warming_reg: Optional[RegressionResult]
    slope_diff_ppm_per_c: Optional[float]
    slope_diff_se: Optional[float]
    slope_diff_p_value: Optional[float]
    residual_offset_ppm: Optional[float]


def _contiguous_mask(n: int, time_idx: Optional[np.ndarray]) -> np.ndarray:
    """Return boolean mask where index i is immediately preceded by i-1 on the uniform grid."""
    is_cont = np.zeros(n, dtype=bool)
    if n <= 1:
        return is_cont
    if time_idx is None:
        is_cont[1:] = True
        return is_cont
    t_idx = np.asarray(time_idx, dtype=np.int64)
    if len(t_idx) != n:
        raise ValueError(f"time_idx length ({len(t_idx)}) does not match n ({n}).")
    is_cont[1:] = np.diff(t_idx) == 1
    return is_cont


def _durbin_watson(resid: np.ndarray, is_cont: Optional[np.ndarray] = None) -> float:
    denom = float(np.sum(resid ** 2))
    if denom <= 0 or len(resid) < 2:
        return float("nan")
    if is_cont is None or bool(np.all(is_cont[1:])):
        return float(np.sum(np.diff(resid) ** 2) / denom)
    cont_idx = np.flatnonzero(is_cont)
    if len(cont_idx) == 0:
        return float("nan")
    mean_diff2 = float(np.mean((resid[cont_idx] - resid[cont_idx - 1]) ** 2))
    mean_r2 = float(np.mean(resid ** 2))
    return mean_diff2 / mean_r2 if mean_r2 > 0 else float("nan")


def _lag1_autocorr(resid: np.ndarray, is_cont: Optional[np.ndarray] = None) -> float:
    if len(resid) < 3:
        return float("nan")
    if is_cont is None or bool(np.all(is_cont[1:])):
        r0 = resid[:-1] - np.mean(resid[:-1])
        r1 = resid[1:] - np.mean(resid[1:])
    else:
        cont_idx = np.flatnonzero(is_cont)
        if len(cont_idx) < 2:
            return float("nan")
        r0 = resid[cont_idx - 1] - np.mean(resid[cont_idx - 1])
        r1 = resid[cont_idx] - np.mean(resid[cont_idx])
    denom = float(np.sqrt(np.sum(r0 ** 2) * np.sum(r1 ** 2)))
    if denom <= 0:
        return 0.0
    return float(np.sum(r0 * r1) / denom)


def _build_design(
    X: np.ndarray,
    feature_names: Sequence[str],
    add_intercept: bool = True,
) -> Tuple[np.ndarray, List[str]]:
    X = np.asarray(X, dtype=np.float64)
    if X.ndim == 1:
        X = X[:, None]
    names = list(feature_names)
    if X.shape[1] != len(names):
        raise ValueError(f"X has {X.shape[1]} columns, but got {len(names)} feature_names.")
    if add_intercept:
        Xd = np.column_stack([np.ones(X.shape[0], dtype=np.float64), X])
        return Xd, ["intercept", *names]
    return X.copy(), names


def _summarize_coefs(
    names: Sequence[str],
    beta: np.ndarray,
    cov: np.ndarray,
    df_resid: int,
) -> Dict[str, CoefStats]:
    se = np.sqrt(np.maximum(np.diag(cov), 0.0))
    t_crit = float(sp_stats.t.ppf(0.975, df_resid)) if df_resid > 0 else 1.96
    out: Dict[str, CoefStats] = {}
    for idx, name in enumerate(names):
        est = float(beta[idx])
        s = float(se[idx])
        if s > 0 and df_resid > 0:
            t_val = est / s
            p_val = float(2.0 * sp_stats.t.sf(abs(t_val), df_resid))
        else:
            t_val = float("nan")
            p_val = float("nan")
        out[name] = CoefStats(
            name=name,
            estimate=est,
            se=s,
            t_stat=float(t_val),
            p_value=p_val,
            ci_low=est - t_crit * s,
            ci_high=est + t_crit * s,
        )
    return out


def _xtx_inv_svd(X: np.ndarray, rcond: float = 1e-12) -> np.ndarray:
    """Numerically stable (X^T X)^+ via column-equilibrated thin SVD.

    Avoids forming X^T X directly (which squares the condition number) and
    handles large scale disparities (e.g., intercept=1 vs P_ext~1025 hPa).
    """
    col_norms = np.linalg.norm(X, axis=0)
    safe_norms = np.where(col_norms > 0.0, col_norms, 1.0)
    Xs = X / safe_norms[None, :]
    _, s, vt = np.linalg.svd(Xs, full_matrices=False)
    cutoff = rcond * s[0] if len(s) > 0 else 0.0
    inv_s2 = np.where(s > cutoff, 1.0 / (s ** 2), 0.0)
    cov_scaled = (vt.T * inv_s2[None, :]) @ vt
    return cov_scaled / np.outer(safe_norms, safe_norms)


def newey_west_cov(
    X: np.ndarray,
    resid: np.ndarray,
    max_lag: Optional[int] = None,
    time_idx: Optional[np.ndarray] = None,
) -> Tuple[np.ndarray, int]:
    """Compute Newey-West (1987) Bartlett-kernel HAC covariance matrix for OLS.

    When `time_idx` (integer grid indices) is provided with interior gaps,
    missing grid slots are zero-padded in the score matrix so Bartlett lag
    weights apply only to exact grid-lag pairs while preserving PSD covariance.
    """
    n, k = X.shape
    if max_lag is None:
        max_lag = max(1, int(np.floor(4.0 * ((n / 100.0) ** (2.0 / 9.0)))))
    max_lag = max(0, min(int(max_lag), n - 2))

    XtX_inv = _xtx_inv_svd(X)
    scores = X * resid[:, None]  # n x k
    S = scores.T @ scores

    if time_idx is not None:
        t_idx = np.asarray(time_idx, dtype=np.int64)
        offset = t_idx - int(t_idx[0])
        span = int(offset[-1]) + 1
        if span > n:
            scores_grid = np.zeros((span, k), dtype=np.float64)
            scores_grid[offset, :] = scores
            eff_lag = min(max_lag, span - 1)
            for lag in range(1, eff_lag + 1):
                w = 1.0 - lag / (eff_lag + 1.0)
                gamma = scores_grid[lag:].T @ scores_grid[:-lag]
                S += w * (gamma + gamma.T)
            scale = n / max(n - k, 1)
            cov = scale * (XtX_inv @ S @ XtX_inv)
            return cov, eff_lag

    for lag in range(1, max_lag + 1):
        w = 1.0 - lag / (max_lag + 1.0)
        gamma = scores[lag:].T @ scores[:-lag]
        S += w * (gamma + gamma.T)

    # Small-sample degrees-of-freedom adjustment n / (n - k)
    scale = n / max(n - k, 1)
    cov = scale * (XtX_inv @ S @ XtX_inv)
    return cov, max_lag


def fit_ols(
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    add_intercept: bool = True,
) -> RegressionResult:
    """Standard Ordinary Least Squares regression."""
    y = np.asarray(y, dtype=np.float64)
    Xd, names = _build_design(X, feature_names, add_intercept=add_intercept)
    n, k = Xd.shape
    if n <= k:
        raise ValueError(f"Insufficient observations (n={n}) for k={k} parameters.")

    beta, _, _, _ = np.linalg.lstsq(Xd, y, rcond=None)
    fitted = Xd @ beta
    resid = y - fitted
    df_resid = n - k
    sigma2 = float(np.sum(resid ** 2) / df_resid)
    cov = sigma2 * _xtx_inv_svd(Xd)

    ss_res = float(np.sum(resid ** 2))
    ss_tot = float(np.sum((y - np.mean(y)) ** 2)) if add_intercept else float(np.sum(y ** 2))
    r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else float("nan")
    adj_r2 = 1.0 - (1.0 - r2) * (n - 1) / df_resid if np.isfinite(r2) else float("nan")

    return RegressionResult(
        method="OLS",
        n_obs=n,
        df_resid=df_resid,
        coefs=_summarize_coefs(names, beta, cov, df_resid),
        r2=float(r2),
        adj_r2=float(adj_r2),
        resid_std=float(np.sqrt(sigma2)),
        durbin_watson=_durbin_watson(resid),
        resid_rho1=_lag1_autocorr(resid),
        residuals=resid,
        fitted=fitted,
    )


def fit_newey_west(
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    add_intercept: bool = True,
    max_lag: Optional[int] = None,
    time_idx: Optional[np.ndarray] = None,
) -> RegressionResult:
    """OLS point estimates with Newey-West Bartlett HAC standard errors."""
    y = np.asarray(y, dtype=np.float64)
    Xd, names = _build_design(X, feature_names, add_intercept=add_intercept)
    n, k = Xd.shape
    if n <= k:
        raise ValueError(f"Insufficient observations (n={n}) for k={k} parameters.")

    is_cont = _contiguous_mask(n, time_idx)
    beta, _, _, _ = np.linalg.lstsq(Xd, y, rcond=None)
    fitted = Xd @ beta
    resid = y - fitted
    df_resid = n - k
    cov, used_lag = newey_west_cov(Xd, resid, max_lag=max_lag, time_idx=time_idx)

    ss_res = float(np.sum(resid ** 2))
    ss_tot = float(np.sum((y - np.mean(y)) ** 2)) if add_intercept else float(np.sum(y ** 2))
    r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else float("nan")
    adj_r2 = 1.0 - (1.0 - r2) * (n - 1) / df_resid if np.isfinite(r2) else float("nan")

    return RegressionResult(
        method="Newey-West HAC-OLS",
        n_obs=n,
        df_resid=df_resid,
        coefs=_summarize_coefs(names, beta, cov, df_resid),
        r2=float(r2),
        adj_r2=float(adj_r2),
        resid_std=float(np.sqrt(ss_res / df_resid)),
        durbin_watson=_durbin_watson(resid, is_cont=is_cont),
        resid_rho1=_lag1_autocorr(resid, is_cont=is_cont),
        hac_max_lag=used_lag,
        residuals=resid,
        fitted=fitted,
    )


def fit_prais_winsten(
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    add_intercept: bool = True,
    max_iter: int = 50,
    tol: float = 1e-6,
    time_idx: Optional[np.ndarray] = None,
) -> RegressionResult:
    """Iterative Prais-Winsten Feasible GLS for AR(1) autocorrelated errors.

    When `time_idx` (integer grid indices) is provided with gaps or disjoint
    segments (e.g. cooling/warming subsets or telemetry outages), each segment
    start receives the exact stationary Prais-Winsten weight sqrt(1 - rho^2)
    and cross-gap pairs are excluded from AR(1) rho estimation.
    """
    y = np.asarray(y, dtype=np.float64)
    Xd, names = _build_design(X, feature_names, add_intercept=add_intercept)
    n, k = Xd.shape
    if n <= k + 1:
        raise ValueError(f"Insufficient observations (n={n}) for Prais-Winsten with k={k}.")

    is_cont = _contiguous_mask(n, time_idx)
    cont_idx = np.flatnonzero(is_cont)
    start_idx = np.flatnonzero(~is_cont)

    # Initial OLS step
    beta, _, _, _ = np.linalg.lstsq(Xd, y, rcond=None)
    resid = y - Xd @ beta
    rho = 0.0
    n_iter = 0

    for it in range(1, max_iter + 1):
        n_iter = it
        if len(cont_idx) > 0:
            r_prev = resid[cont_idx - 1]
            r_curr = resid[cont_idx]
            denom = float(np.sum(r_prev ** 2))
            rho_new = float(np.sum(r_curr * r_prev) / denom) if denom > 0 else 0.0
        else:
            rho_new = 0.0
        rho_new = float(np.clip(rho_new, -0.995, 0.995))

        w0 = np.sqrt(1.0 - rho_new ** 2)
        y_star = np.empty_like(y)
        y_star[start_idx] = w0 * y[start_idx]
        if len(cont_idx) > 0:
            y_star[cont_idx] = y[cont_idx] - rho_new * y[cont_idx - 1]

        X_star = np.empty_like(Xd)
        X_star[start_idx, :] = w0 * Xd[start_idx, :]
        if len(cont_idx) > 0:
            X_star[cont_idx, :] = Xd[cont_idx, :] - rho_new * Xd[cont_idx - 1, :]

        beta_new, _, _, _ = np.linalg.lstsq(X_star, y_star, rcond=None)
        resid_new = y - Xd @ beta_new

        if abs(rho_new - rho) < tol and np.max(np.abs(beta_new - beta)) < tol:
            rho = rho_new
            beta = beta_new
            resid = resid_new
            break
        rho = rho_new
        beta = beta_new
        resid = resid_new

    # Final transformed quantities for GLS inference
    w0 = np.sqrt(1.0 - rho ** 2)
    y_star = np.empty_like(y)
    y_star[start_idx] = w0 * y[start_idx]
    if len(cont_idx) > 0:
        y_star[cont_idx] = y[cont_idx] - rho * y[cont_idx - 1]

    X_star = np.empty_like(Xd)
    X_star[start_idx, :] = w0 * Xd[start_idx, :]
    if len(cont_idx) > 0:
        X_star[cont_idx, :] = Xd[cont_idx, :] - rho * Xd[cont_idx - 1, :]

    u_star = y_star - X_star @ beta
    df_resid = n - k
    sigma2_u = float(np.sum(u_star ** 2) / df_resid)
    cov = sigma2_u * _xtx_inv_svd(X_star)

    # Report R^2 on original scale for interpretability
    fitted = Xd @ beta
    ss_res = float(np.sum(resid ** 2))
    ss_tot = float(np.sum((y - np.mean(y)) ** 2)) if add_intercept else float(np.sum(y ** 2))
    r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else float("nan")
    adj_r2 = 1.0 - (1.0 - r2) * (n - 1) / df_resid if np.isfinite(r2) else float("nan")

    return RegressionResult(
        method="Prais-Winsten AR(1) GLS",
        n_obs=n,
        df_resid=df_resid,
        coefs=_summarize_coefs(names, beta, cov, df_resid),
        r2=float(r2),
        adj_r2=float(adj_r2),
        resid_std=float(np.sqrt(sigma2_u)),
        durbin_watson=_durbin_watson(u_star, is_cont=is_cont),
        resid_rho1=_lag1_autocorr(u_star, is_cont=is_cont),
        ar1_rho=float(rho),
        n_iter=n_iter,
        residuals=u_star,
        fitted=fitted,
    )


def fit_multiscale_diff(
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    horizons: Sequence[int] = (1, 5, 15, 30, 60),
    dt_s: int = 60,
    time_idx: Optional[np.ndarray] = None,
) -> List[MultiscaleDiffResult]:
    """Regress exact h-step differences dy_h on dX_h with Newey-West HAC SE (lag >= h)."""
    y = np.asarray(y, dtype=np.float64)
    X = np.asarray(X, dtype=np.float64)
    if X.ndim == 1:
        X = X[:, None]

    # Map onto uniform grid with NaNs for missing bins so differences never span gaps
    if time_idx is not None:
        t_idx = np.asarray(time_idx, dtype=np.int64)
        offset = t_idx - int(t_idx[0])
        span = int(offset[-1]) + 1
        y_grid = np.full(span, np.nan, dtype=np.float64)
        X_grid = np.full((span, X.shape[1]), np.nan, dtype=np.float64)
        y_grid[offset] = y
        X_grid[offset, :] = X
    else:
        y_grid = y
        X_grid = X
        span = len(y_grid)

    results: List[MultiscaleDiffResult] = []
    for h in horizons:
        if h <= 0 or span - h <= X_grid.shape[1] + 5:
            continue
        dy_all = y_grid[h:] - y_grid[:-h]
        dX_all = X_grid[h:, :] - X_grid[:-h, :]
        ok = np.isfinite(dy_all) & np.all(np.isfinite(dX_all), axis=1)
        if int(np.sum(ok)) <= X_grid.shape[1] + 5:
            continue
        dy = dy_all[ok]
        dX = dX_all[ok, :]
        ok_idx = np.flatnonzero(ok)
        # Overlapping h-step differences induce MA(h-1) autocorrelation
        nw_lag = max(h, int(np.floor(4.0 * ((len(dy) / 100.0) ** (2.0 / 9.0)))))
        reg = fit_newey_west(dy, dX, feature_names, add_intercept=True, max_lag=nw_lag, time_idx=ok_idx)
        results.append(
            MultiscaleDiffResult(
                horizon_steps=int(h),
                horizon_min=float(h * dt_s / 60.0),
                reg=reg,
            )
        )
    return results


def fit_startup_relaxation(t_hr: np.ndarray, y_ppm: np.ndarray) -> RelaxationFit:
    """Fit exponential relaxation y(t) = a + b * exp(-t / tau) on startup window."""
    t = np.asarray(t_hr, dtype=np.float64)
    y = np.asarray(y_ppm, dtype=np.float64)
    mask = np.isfinite(t) & np.isfinite(y)
    t, y = t[mask], y[mask]
    n = int(len(t))
    if n < 10:
        return RelaxationFit(
            converged=False,
            n_obs=n,
            amplitude_ppm=float("nan"),
            tau_hr=float("nan"),
            asymptote_ppm=float("nan"),
            total_change_ppm=float("nan"),
            r2=float("nan"),
            rmse_ppm=float("nan"),
        )

    t0 = t - t[0]
    span = float(t0[-1]) if t0[-1] > 0 else 1.0

    def model(x: np.ndarray, a: float, b: float, tau: float) -> np.ndarray:
        return a + b * np.exp(-x / tau)

    # Profile-grid seed over tau to avoid local minima
    best_sse = float("inf")
    best_p = (float(y[-1]), float(y[0] - y[-1]), max(0.25, span * 0.3))
    for tau_try in np.geomspace(max(0.05, span * 0.02), span * 5.0, 25):
        e = np.exp(-t0 / tau_try)
        A = np.column_stack([np.ones(n), e])
        ab, _, _, _ = np.linalg.lstsq(A, y, rcond=None)
        sse = float(np.sum((y - A @ ab) ** 2))
        if sse < best_sse:
            best_sse = sse
            best_p = (float(ab[0]), float(ab[1]), float(tau_try))

    try:
        popt, _ = optimize.curve_fit(
            model,
            t0,
            y,
            p0=best_p,
            bounds=([-np.inf, -np.inf, 0.01], [np.inf, np.inf, max(20.0, span * 10.0)]),
            maxfev=5000,
        )
        a, b, tau = float(popt[0]), float(popt[1]), float(popt[2])
        converged = True
    except Exception:
        a, b, tau = best_p
        converged = False

    pred = model(t0, a, b, tau)
    resid = y - pred
    ss_res = float(np.sum(resid ** 2))
    ss_tot = float(np.sum((y - np.mean(y)) ** 2))
    r2 = 1.0 - ss_res / ss_tot if ss_tot > 0 else float("nan")
    rmse = float(np.sqrt(ss_res / n))
    total_change = float(pred[-1] - pred[0])

    return RelaxationFit(
        converged=converged,
        n_obs=n,
        amplitude_ppm=float(-b),  # positive when y rises toward asymptote
        tau_hr=tau,
        asymptote_ppm=a,
        total_change_ppm=total_change,
        r2=float(r2),
        rmse_ppm=rmse,
    )


def subperiod_validation(
    t_hr: np.ndarray,
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    n_blocks: int = 2,
    time_idx: Optional[np.ndarray] = None,
) -> SubperiodValidationResult:
    """Split steady-state window into contiguous blocks and test out-of-sample stability."""
    n = len(y)
    if n < 2 * (X.shape[1] + 5):
        return SubperiodValidationResult(
            blocks=[],
            oos_rmse_ppm=None,
            oos_r2=None,
            baseline_std_ppm=None,
        )

    edges = np.linspace(0, n, n_blocks + 1, dtype=int)
    blocks: List[Tuple[str, float, float, RegressionResult]] = []
    for i in range(n_blocks):
        s, e = int(edges[i]), int(edges[i + 1])
        if e - s <= X.shape[1] + 2:
            continue
        t_sub = time_idx[s:e] if time_idx is not None else None
        reg = fit_prais_winsten(y[s:e], X[s:e], feature_names, time_idx=t_sub)
        blocks.append((f"block_{i + 1}", float(t_hr[s]), float(t_hr[e - 1]), reg))

    oos_rmse: Optional[float] = None
    oos_r2: Optional[float] = None
    base_std: Optional[float] = None
    if len(blocks) >= 2:
        s2, e2 = int(edges[1]), int(edges[2])
        reg1 = blocks[0][3]
        beta1 = np.array(
            [reg1.coefs["intercept"].estimate]
            + [reg1.coefs[name].estimate for name in feature_names],
            dtype=np.float64,
        )
        X2_d = np.column_stack([np.ones(e2 - s2), X[s2:e2]])
        y2 = y[s2:e2]
        pred2 = X2_d @ beta1
        err2 = y2 - pred2
        oos_rmse = float(np.sqrt(np.mean(err2 ** 2)))
        ss_tot = float(np.sum((y2 - np.mean(y2)) ** 2))
        oos_r2 = float(1.0 - np.sum(err2 ** 2) / ss_tot) if ss_tot > 0 else float("nan")
        base_std = float(np.std(y2, ddof=1))

    return SubperiodValidationResult(
        blocks=blocks,
        oos_rmse_ppm=oos_rmse,
        oos_r2=oos_r2,
        baseline_std_ppm=base_std,
    )


def hysteresis_analysis(
    y: np.ndarray,
    X: np.ndarray,
    feature_names: Sequence[str],
    temp_col: str = "T_ext",
    smooth_steps: int = 15,
    dt_s: int = 60,
    min_rate_c_per_hr: float = 0.05,
    time_idx: Optional[np.ndarray] = None,
) -> HysteresisResult:
    """Compare cooling vs warming branches for thermal hysteresis.

    Uses segment-aware Prais-Winsten AR(1) GLS so non-contiguous cooling or
    warming intervals never difference across multi-minute time jumps.
    """
    if temp_col not in feature_names:
        raise ValueError(f"{temp_col} not in feature_names")
    t_idx = list(feature_names).index(temp_col)
    T = np.asarray(X[:, t_idx], dtype=np.float64)
    n = len(T)
    grid_idx = np.arange(n, dtype=np.int64) if time_idx is None else np.asarray(time_idx, dtype=np.int64)

    # Central smoothed derivative dT/dt [degC / hr]
    w = max(3, min(smooth_steps, max(3, n // 4)))
    kernel = np.ones(w, dtype=np.float64) / w
    T_smooth = np.convolve(np.pad(T, (w // 2, w - 1 - w // 2), mode="edge"), kernel, mode="valid")
    dT_dt = np.gradient(T_smooth) * (3600.0 / dt_s)

    cool_mask = dT_dt < -min_rate_c_per_hr
    warm_mask = dT_dt > min_rate_c_per_hr

    n_cool = int(np.sum(cool_mask))
    n_warm = int(np.sum(warm_mask))
    min_req = X.shape[1] + 10

    cool_reg: Optional[RegressionResult] = None
    warm_reg: Optional[RegressionResult] = None
    if n_cool >= min_req:
        cool_reg = fit_prais_winsten(y[cool_mask], X[cool_mask], feature_names, time_idx=grid_idx[cool_mask])
    if n_warm >= min_req:
        warm_reg = fit_prais_winsten(y[warm_mask], X[warm_mask], feature_names, time_idx=grid_idx[warm_mask])

    slope_diff: Optional[float] = None
    slope_se: Optional[float] = None
    slope_p: Optional[float] = None
    resid_offset: Optional[float] = None

    if cool_reg is not None and warm_reg is not None:
        c_cool = cool_reg.coefs[temp_col]
        c_warm = warm_reg.coefs[temp_col]
        slope_diff = float(c_warm.estimate - c_cool.estimate)
        slope_se = float(np.hypot(c_warm.se, c_cool.se))
        if slope_se > 0:
            z = slope_diff / slope_se
            slope_p = float(2.0 * sp_stats.norm.sf(abs(z)))

        # Mean residual offset between warming and cooling using a pooled Prais-Winsten fit
        pooled = fit_prais_winsten(y, X, feature_names, time_idx=grid_idx)
        pooled_resid = y - pooled.fitted
        resid_offset = float(np.mean(pooled_resid[warm_mask]) - np.mean(pooled_resid[cool_mask]))

    return HysteresisResult(
        cooling_n=n_cool,
        warming_n=n_warm,
        cooling_reg=cool_reg,
        warming_reg=warm_reg,
        slope_diff_ppm_per_c=slope_diff,
        slope_diff_se=slope_se,
        slope_diff_p_value=slope_p,
        residual_offset_ppm=resid_offset,
    )
