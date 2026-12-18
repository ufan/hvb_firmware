# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Unit and integration tests for tools/analysis/drift_analysis."""

from __future__ import annotations

import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import unittest

import numpy as np

# Ensure tools/analysis is importable regardless of test runner CWD
_ANALYSIS_DIR = Path(__file__).resolve().parents[1]
if str(_ANALYSIS_DIR) not in sys.path:
    sys.path.insert(0, str(_ANALYSIS_DIR))

from drift_analysis.cli import main as cli_main
from drift_analysis.dynamics import fit_dlm, granger_causality_test, prewhitened_ccf
from drift_analysis.features import (
    compute_vif,
    dew_point_c,
    saturation_vapor_pressure_hpa,
    vapor_pressure_hpa,
)
from drift_analysis.ingest import (
    CH_STATUS_OUTPUT_ENABLE_ACTIVE,
    CH_STATUS_RAMPING_ACTIVE,
    ENV_HUMIDITY_INVALID_RAW,
    ENV_TEMP_INVALID_RAW,
    EXT_ENV_STATUS_PRESENT,
    EXT_ENV_STATUS_VALID,
    audit_quantization,
    audit_sentinels,
    load_telemetry,
)
from drift_analysis.stats import (
    fit_multiscale_diff,
    fit_newey_west,
    fit_ols,
    fit_prais_winsten,
    fit_startup_relaxation,
    hysteresis_analysis,
)


def _create_synthetic_db(db_path: Path, n_sec: int = 18000, seed: int = 42) -> None:
    """Create a synthetic psb_monitor SQLite DB with known ground-truth drift."""
    rng = np.random.default_rng(seed)
    conn = sqlite3.connect(db_path)
    cur = conn.cursor()
    cur.executescript(
        """
        CREATE TABLE boards (
            board_pk INTEGER PRIMARY KEY,
            board_id TEXT UNIQUE NOT NULL,
            variant_id INTEGER,
            hw_revision INTEGER,
            current_unit_exp INTEGER DEFAULT -10,
            supported_channels INTEGER
        );
        CREATE TABLE board_samples (
            sample_id INTEGER PRIMARY KEY,
            board_pk INTEGER NOT NULL,
            ts_ms INTEGER NOT NULL,
            state INTEGER,
            board_temp_raw INTEGER,
            board_rh_raw INTEGER,
            ext_temp_raw INTEGER,
            ext_rh_raw INTEGER,
            ext_press_raw INTEGER,
            ext_status INTEGER,
            uptime_s INTEGER,
            sys_status INTEGER,
            fault_cause INTEGER
        );
        CREATE TABLE channel_samples (
            sample_id INTEGER PRIMARY KEY,
            board_pk INTEGER NOT NULL,
            ch INTEGER NOT NULL,
            ts_ms INTEGER NOT NULL,
            online INTEGER,
            v_raw INTEGER,
            i_raw INTEGER,
            target_v_raw INTEGER,
            op_target_v_raw INTEGER,
            status_flags INTEGER,
            active_fault INTEGER,
            fault_history INTEGER
        );
        """
    )
    cur.execute(
        "INSERT INTO boards VALUES (1, 'test_jw_hvb', 1, 1, -10, 2)"
    )

    t0_ms = 1797500000000
    t_s = np.arange(n_sec, dtype=np.float64)
    t_hr = t_s / 3600.0

    # Smooth ambient temperature cycle (10 -> 18 degC), well-conditioned orthogonal covariates
    T_ext = 14.0 - 4.0 * np.cos(2.0 * np.pi * t_hr / 3.0) + rng.normal(0.0, 0.05, n_sec)
    dT = 1.5 + 0.5 * np.sin(2.0 * np.pi * t_hr / 1.3) + rng.normal(0.0, 0.03, n_sec)
    T_brd = T_ext + dT
    e_ext = 6.0 + 0.8 * np.sin(2.0 * np.pi * t_hr / 1.9 + 0.7)
    es = saturation_vapor_pressure_hpa(T_ext)
    RH_ext = np.clip((e_ext / es) * 100.0, 5.0, 95.0)
    RH_brd = np.clip((e_ext / saturation_vapor_pressure_hpa(T_brd)) * 100.0, 5.0, 95.0)
    P_ext = 1025.0 + 1.5 * np.cos(2.0 * np.pi * t_hr / 1.1 + 1.2)

    # Quantize env registers (0.1 unit LSB)
    et_raw = np.rint(T_ext * 10.0).astype(int)
    erh_raw = np.rint(RH_ext * 10.0).astype(int)
    ep_raw = np.rint(P_ext * 10.0).astype(int)
    bt_raw = np.rint(T_brd * 10.0).astype(int)
    brh_raw = np.rint(RH_brd * 10.0).astype(int)

    # Inject periodic SHT31 sentinel dropouts every 730 s
    for idx in range(730, n_sec, 730):
        bt_raw[idx] = ENV_TEMP_INVALID_RAW
        brh_raw[idx] = ENV_HUMIDITY_INVALID_RAW

    # True CH0 current: base 800 nA, -50 ppm/degC on T_ext, +0 on e_ext, startup relaxation +300 ppm
    # 1 Hz white noise = 100 ppm (0.8 LSB on 800 nA) so 1-min averaging is properly dithered
    i0_ref = 800.0e-9
    relax0 = -300.0 * np.exp(-t_hr / 0.25)
    drift0_ppm = -50.0 * (T_ext - 14.0) + 20.0 * (dT - 1.5) + relax0 + rng.normal(0.0, 100.0, n_sec)
    i0_raw = np.rint((i0_ref * (1.0 + drift0_ppm * 1e-6)) / 1e-10).astype(int)

    # True CH1 current: base 400 nA, -120 ppm/degC on T_ext
    # 1 Hz white noise = 200 ppm (0.8 LSB on 400 nA)
    i1_ref = 400.0e-9
    drift1_ppm = -120.0 * (T_ext - 14.0) + rng.normal(0.0, 200.0, n_sec)
    i1_raw = np.rint((i1_ref * (1.0 + drift1_ppm * 1e-6)) / 1e-10).astype(int)

    # Under-dithered voltage: 90% stuck at 800.0 V (8000), 10% at 799.9 V (7999)
    v_raw = np.where(rng.random(n_sec) < 0.90, 8000, 7999)

    b_rows = []
    c_rows = []
    ext_ok = EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID
    for i in range(n_sec):
        ts = t0_ms + i * 1000
        b_rows.append(
            (i + 1, 1, ts, 2, int(bt_raw[i]), int(brh_raw[i]), int(et_raw[i]), int(erh_raw[i]), int(ep_raw[i]), ext_ok, i, 0, 0)
        )
        # First 30 s are ramping (should be filtered out)
        is_ramp = i < 30
        st = (CH_STATUS_OUTPUT_ENABLE_ACTIVE | CH_STATUS_RAMPING_ACTIVE) if is_ramp else CH_STATUS_OUTPUT_ENABLE_ACTIVE
        v_i = int(500 + i * 250) if is_ramp else int(v_raw[i])
        c_rows.append((2 * i + 1, 1, 0, ts, 1, v_i, int(i0_raw[i]), 8000, 8000, st, 0, 0))
        c_rows.append((2 * i + 2, 1, 1, ts, 1, v_i, int(i1_raw[i]), 8000, 8000, st, 0, 0))

    cur.executemany("INSERT INTO board_samples VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)", b_rows)
    cur.executemany("INSERT INTO channel_samples VALUES (?,?,?,?,?,?,?,?,?,?,?,?)", c_rows)
    conn.commit()
    conn.close()


class TestThermodynamicsAndAudit(unittest.TestCase):
    def test_wmo_magnus_tetens_and_dew_point_inversion(self) -> None:
        es_20 = float(saturation_vapor_pressure_hpa(20.0))
        # WMO CIMO-2008: 6.112 * exp(17.62 * 20 / (243.12 + 20)) = 23.326 hPa
        self.assertAlmostEqual(es_20, 23.326, delta=0.01)
        e_val = float(vapor_pressure_hpa(20.0, 50.0))
        self.assertAlmostEqual(e_val, es_20 * 0.5, delta=1e-6)
        td = float(dew_point_c(20.0, 50.0))
        # Exact inverse check: e_s(Td) == e(T, RH)
        self.assertAlmostEqual(float(saturation_vapor_pressure_hpa(td)), e_val, delta=1e-9)
        self.assertAlmostEqual(td, 9.26, delta=0.1)
        # Edge case: RH = 0 -> NaN
        self.assertTrue(np.isnan(dew_point_c(20.0, 0.0)))

    def test_quantization_dither_gate(self) -> None:
        rng = np.random.default_rng(7)
        # Stuck 90% at 800.0, 10% at 799.9 -> severely under-dithered
        v_stuck = np.where(rng.random(5000) < 0.90, 800.0, 799.9)
        qa_bad = audit_quantization("v_stuck", v_stuck, lsb=0.1, unit="V")
        self.assertTrue(qa_bad.under_dithered)
        self.assertLess(qa_bad.dither_ratio, 0.5)
        self.assertGreater(qa_bad.mode_fraction, 0.85)

        # Well-dithered signal with sigma = 1.2 * LSB
        v_good = np.rint((800.0 + rng.normal(0.0, 0.12, 5000)) / 0.1) * 0.1
        qa_ok = audit_quantization("v_good", v_good, lsb=0.1, unit="V")
        self.assertFalse(qa_ok.under_dithered)
        self.assertGreater(qa_ok.dither_ratio, 0.8)

    def test_sentinel_audit_periodic_dropouts(self) -> None:
        ts = np.arange(5000, dtype=np.float64)
        mask = np.zeros(5000, dtype=bool)
        mask[730::730] = True
        sa = audit_sentinels("board_temp_c", ts, mask)
        self.assertEqual(sa.sentinel_count, 6)
        self.assertIsNotNone(sa.median_interval_s)
        self.assertAlmostEqual(sa.median_interval_s, 730.0, delta=1e-6)

    def test_vif_collinear_vs_orthogonal(self) -> None:
        rng = np.random.default_rng(11)
        n = 500
        T_ext = rng.normal(15.0, 3.0, n)
        dT = rng.normal(1.5, 0.2, n)
        T_brd = T_ext + dT
        e_ext = rng.normal(6.0, 0.5, n)
        P_ext = rng.normal(1025.0, 1.0, n)

        vif_raw = compute_vif(np.column_stack([T_ext, T_brd, e_ext, P_ext]), ["T_ext", "T_brd", "e_ext", "P_ext"])
        vif_orth = compute_vif(np.column_stack([T_ext, dT, e_ext, P_ext]), ["T_ext", "dT", "e_ext", "P_ext"])
        self.assertGreater(vif_raw.max_vif, 50.0)
        self.assertLess(vif_orth.max_vif, 2.0)


class TestStatisticalEstimators(unittest.TestCase):
    def test_prais_winsten_and_newey_west_under_ar1_errors(self) -> None:
        rng = np.random.default_rng(123)
        n = 600
        x1 = np.cumsum(rng.normal(0.0, 0.1, n))
        x2 = rng.normal(0.0, 1.0, n)
        rho_true = 0.90
        eps = np.zeros(n)
        u = rng.normal(0.0, 2.0, n)
        eps[0] = u[0] / np.sqrt(1.0 - rho_true ** 2)
        for t in range(1, n):
            eps[t] = rho_true * eps[t - 1] + u[t]

        y = 10.0 - 40.0 * x1 + 5.0 * x2 + eps
        X = np.column_stack([x1, x2])

        ols = fit_ols(y, X, ["x1", "x2"])
        nw = fit_newey_west(y, X, ["x1", "x2"])
        pw = fit_prais_winsten(y, X, ["x1", "x2"])

        # OLS exhibits severe positive residual autocorrelation
        self.assertLess(ols.durbin_watson, 0.5)
        # Newey-West HAC SE inflates above naive OLS SE for positively autocorrelated errors
        self.assertGreater(nw.coefs["x1"].se, ols.coefs["x1"].se * 1.5)
        # Prais-Winsten recovers rho and true betas and whitens residuals
        self.assertIsNotNone(pw.ar1_rho)
        self.assertAlmostEqual(pw.ar1_rho, rho_true, delta=0.06)
        self.assertAlmostEqual(pw.coefs["x1"].estimate, -40.0, delta=3.0)
        self.assertAlmostEqual(pw.coefs["x2"].estimate, 5.0, delta=0.5)
        self.assertGreater(pw.durbin_watson, 1.7)
        self.assertLess(pw.durbin_watson, 2.3)

    def test_startup_relaxation_fit(self) -> None:
        rng = np.random.default_rng(5)
        t_hr = np.linspace(0.0, 2.0, 120)
        y = 50.0 - 400.0 * np.exp(-t_hr / 0.45) + rng.normal(0.0, 3.0, len(t_hr))
        fit = fit_startup_relaxation(t_hr, y)
        self.assertTrue(fit.converged)
        self.assertAlmostEqual(fit.tau_hr, 0.45, delta=0.05)
        self.assertAlmostEqual(fit.amplitude_ppm, 400.0, delta=15.0)
        self.assertGreater(fit.r2, 0.99)

    def test_multiscale_and_hysteresis(self) -> None:
        rng = np.random.default_rng(99)
        n = 400
        t_hr = np.arange(n) / 60.0
        T = 14.0 - 4.0 * np.cos(2.0 * np.pi * t_hr / 6.0)
        e = rng.normal(6.0, 0.3, n)
        y = -60.0 * (T - 14.0) + rng.normal(0.0, 2.0, n)
        X = np.column_stack([T, e])
        ms = fit_multiscale_diff(y, X, ["T_ext", "e_ext"], horizons=(1, 5, 15))
        self.assertEqual(len(ms), 3)
        for m in ms:
            self.assertAlmostEqual(m.reg.coefs["T_ext"].estimate, -60.0, delta=5.0)

        hyst = hysteresis_analysis(y, X, ["T_ext", "e_ext"], temp_col="T_ext")
        self.assertIsNotNone(hyst.slope_diff_p_value)
        self.assertGreater(hyst.slope_diff_p_value, 0.05)

    def test_gap_aware_prais_winsten_and_multiscale_diff(self) -> None:
        """Verify PW-GLS and multiscale diff do not bridge across interior telemetry gaps."""
        rng = np.random.default_rng(77)
        n = 400
        x1 = np.cumsum(rng.normal(0.0, 0.1, n))
        x2 = rng.normal(0.0, 1.0, n)
        eps = np.zeros(n)
        for t in range(1, n):
            eps[t] = 0.85 * eps[t - 1] + rng.normal(0.0, 1.5)

        # Inject a 30-step outage gap with an abrupt covariate jump across the gap
        x1[230:] += 6.0
        y_clean = -50.0 * x1 + 5.0 * x2 + eps
        # Add an unmodeled DC offset after the gap to test multiscale diff immunity
        y_with_offset = y_clean.copy()
        y_with_offset[230:] += 150.0

        valid = np.ones(n, dtype=bool)
        valid[200:230] = False
        t_idx = np.flatnonzero(valid)

        X_v = np.column_stack([x1[valid], x2[valid]])
        ms = fit_multiscale_diff(y_with_offset[valid], X_v, ["x1", "x2"], horizons=(1, 5), time_idx=t_idx)
        self.assertEqual(len(ms), 2)
        # Gap-aware 1-step diff excludes the cross-gap jump and recovers true -50.0 slope
        self.assertAlmostEqual(ms[0].reg.coefs["x1"].estimate, -50.0, delta=3.0)

        # Segment-aware PW-GLS resets at segment starts instead of differencing across gap
        pw = fit_prais_winsten(y_clean[valid], X_v, ["x1", "x2"], time_idx=t_idx)
        self.assertIsNotNone(pw.ar1_rho)
        self.assertAlmostEqual(pw.ar1_rho, 0.85, delta=0.08)
        self.assertAlmostEqual(pw.coefs["x1"].estimate, -50.0, delta=2.0)
        self.assertGreater(pw.durbin_watson, 1.6)
        self.assertLess(pw.durbin_watson, 2.4)


class TestDynamicLagIdentification(unittest.TestCase):
    def test_two_timescale_dlm_ccf_granger(self) -> None:
        """Verify DLM + CCF + Granger recover fast positive + slow negative step response."""
        rng = np.random.default_rng(2026)
        n = 900
        # AR(1) innovations in dx so pre-whitening is exercised
        dx = np.zeros(n)
        for t in range(1, n):
            dx[t] = 0.6 * dx[t - 1] + rng.normal(0.0, 0.08)
        x = np.cumsum(dx)

        # True impulse weights: fast +40 at k=0, +20 at k=1 -> cum +60 at h=1..2
        # slow negative -20 at k=5..9 (5 lags = -100) -> cum -40 at h>=10
        w_true = np.zeros(20)
        w_true[0] = 40.0
        w_true[1] = 20.0
        w_true[5:10] = -20.0

        dy = rng.normal(0.0, 1.5, n)
        for t in range(20, n):
            for k in range(20):
                dy[t] += w_true[k] * dx[t - k]
        y = np.cumsum(dy)

        ccf = prewhitened_ccf(x, y, driver_name="T_ext", max_lag=15)
        self.assertIn(0, ccf.significant_causal_lags)

        dlm = fit_dlm(y, x, driver_name="T_ext", max_lag=15, dt_s=60)
        # Fast positive peak at h=1..2 (~+60 ppm/C)
        self.assertGreater(dlm.cum_response[1], 45.0)
        self.assertLess(dlm.cum_response[1], 75.0)
        # Slow negative steady-state at h=15 (~-40 ppm/C)
        self.assertLess(dlm.cum_response[15], -25.0)
        self.assertGreater(dlm.cum_response[15], -55.0)
        # True cumulative value -40 should lie inside 95% CI
        self.assertLessEqual(dlm.cum_ci_low[15], -40.0)
        self.assertGreaterEqual(dlm.cum_ci_high[15], -40.0)

        gr = granger_causality_test(x, y, driver_name="T_ext", order=6)
        self.assertLess(gr.forward_p, 1e-4)
        self.assertGreater(gr.reverse_p, 0.05)

    def test_dlm_and_ccf_preserve_accuracy_across_nan_gap(self) -> None:
        """Verify NaN interior gap with step jump does not bias DLM, CCF, or Granger."""
        rng = np.random.default_rng(1)
        n = 600
        dx = np.zeros(n)
        for t in range(1, n):
            dx[t] = 0.5 * dx[t - 1] + rng.normal(0.0, 0.05)
        x = np.cumsum(dx)
        dy = rng.normal(0.0, 0.5, n)
        for t in range(5, n):
            dy[t] += 50.0 * dx[t] - 30.0 * dx[t - 2]
        y = np.cumsum(dy)

        # Inject a 30-step outage gap with large jump in x and y
        x[310:] += 5.0
        y[310:] += 100.0
        x[280:310] = np.nan
        y[280:310] = np.nan

        dlm = fit_dlm(y, x, driver_name="T_ext", max_lag=10, dt_s=60)
        self.assertAlmostEqual(dlm.cum_response[0], 50.0, delta=4.0)
        self.assertAlmostEqual(dlm.cum_response[2], 20.0, delta=5.0)
        self.assertAlmostEqual(dlm.cum_response[10], 20.0, delta=8.0)

        ccf = prewhitened_ccf(x, y, driver_name="T_ext", max_lag=10)
        self.assertEqual(ccf.peak_causal_lag, 0)
        self.assertIn(2, ccf.significant_causal_lags)

        gr = granger_causality_test(x, y, driver_name="T_ext", order=4)
        self.assertLess(gr.forward_p, 1e-4)
        self.assertGreater(gr.reverse_p, 0.05)


class TestEndToEndIntegration(unittest.TestCase):
    def test_cli_end_to_end_and_error_paths(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            db_path = tmp_path / "synthetic.sqlite"
            out_dir = tmp_path / "out"
            _create_synthetic_db(db_path, n_sec=18000)

            rc = cli_main(
                [
                    "--db",
                    str(db_path),
                    "--board-id",
                    "test_jw_hvb",
                    "--min-target-v",
                    "790",
                    "--startup-hours",
                    "1.5",
                    "--resample-s",
                    "60",
                    "--dlm-max-lag",
                    "15",
                    "--out-dir",
                    str(out_dir),
                    "--no-plots",
                ]
            )
            self.assertEqual(rc, 0)
            json_path = out_dir / "analysis_report.json"
            md_path = out_dir / "analysis_report.md"
            self.assertTrue(json_path.exists())
            self.assertTrue(md_path.exists())

            data = json.loads(json_path.read_text(encoding="utf-8"))
            # 30 ramp samples filtered out
            self.assertEqual(data["filter_summary"]["filtered_out_samples"], 30)
            # Voltage flagged under-dithered
            self.assertTrue(data["quantization_audits"]["ch0_v_v"]["under_dithered"])
            # Periodic SHT31 dropouts audited (~730 s)
            self.assertGreaterEqual(data["sentinel_audits"]["board_temp_c"]["sentinel_count"], 20)
            self.assertAlmostEqual(
                data["sentinel_audits"]["board_temp_c"]["median_interval_s"], 730.0, delta=2.0
            )
            # Steady-state PW-GLS recovers injected slopes (-50 and +20 on CH0, -120 on CH1)
            ch0_coefs = data["channels"]["0"]["steady_pw"]["coefs"]
            ch1_coefs = data["channels"]["1"]["steady_pw"]["coefs"]
            self.assertAlmostEqual(ch0_coefs["T_ext"]["estimate"], -50.0, delta=4.0)
            self.assertAlmostEqual(ch0_coefs["dT_brd_ext"]["estimate"], 20.0, delta=8.0)
            self.assertAlmostEqual(ch1_coefs["T_ext"]["estimate"], -120.0, delta=6.0)
            # Moisture e_ext (true = 0) remains small on both channels
            self.assertLess(abs(ch0_coefs["e_ext"]["estimate"]), 10.0)
            self.assertGreater(ch1_coefs["e_ext"]["p_value"], 0.05)

            # Error path: nonexistent DB
            with self.assertRaises(FileNotFoundError):
                load_telemetry(tmp_path / "missing.sqlite")
            # Error path: nonexistent board
            with self.assertRaises(ValueError):
                load_telemetry(db_path, board_id="nonexistent_board")
            # Error path: impossible min_target_v filters all rows
            with self.assertRaises(ValueError):
                load_telemetry(db_path, min_target_v=9999.0)

    def test_short_run_single_channel_and_sqlite_nulls_with_plots(self) -> None:
        """Verify short-run startup fallback, single-channel plotting, and SQLite NULL safety."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            db_path = tmp_path / "short_nulls.sqlite"
            out_dir = tmp_path / "out_short"
            _create_synthetic_db(db_path, n_sec=5400)  # 1.5 h < default 2.0 h startup

            # Inject SQLite NULLs into board_samples and channel_samples
            conn = sqlite3.connect(db_path)
            conn.execute(
                "UPDATE board_samples SET board_temp_raw = NULL, ext_status = NULL WHERE sample_id IN (100, 200)"
            )
            conn.execute(
                "UPDATE channel_samples SET v_raw = NULL WHERE sample_id = 301"
            )
            conn.commit()
            conn.close()

            rc = cli_main(
                [
                    "--db",
                    str(db_path),
                    "--board-id",
                    "test_jw_hvb",
                    "--channels",
                    "0",
                    "--min-target-v",
                    "790",
                    "--startup-hours",
                    "2.0",
                    "--resample-s",
                    "60",
                    "--dlm-max-lag",
                    "10",
                    "--out-dir",
                    str(out_dir),
                ]
            )
            self.assertEqual(rc, 0)
            data = json.loads((out_dir / "analysis_report.json").read_text(encoding="utf-8"))
            self.assertIsNone(data["ratio"])
            self.assertEqual(list(data["channels"].keys()), ["0"])
            self.assertEqual(data["channels"]["0"]["effective_startup_hours"], 0.0)
            # NULL board_temp_raw rows are counted in sentinel_audits
            self.assertGreaterEqual(data["sentinel_audits"]["board_temp_c"]["sentinel_count"], 2)
            # All 10 single-channel diagnostic plots + standalone HTML generated cleanly
            self.assertEqual(len(data["plots"]), 10)
            for pf in data["plots"]:
                self.assertTrue((out_dir / pf).exists())
            html_path = out_dir / "analysis_report.html"
            self.assertTrue(html_path.exists())
            self.assertIn("data:image/png;base64,", html_path.read_text(encoding="utf-8"))

    def test_24bit_raw_adc_unlocks_conductance_decomposition(self) -> None:
        """Verify Option-C 24-bit raw_adc_v/i + channel_cal_configs pass dither gate and decompose dV/V vs dG/G."""
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "test_24bit.sqlite"
            out_dir = Path(tmp) / "out_24bit"
            rng = np.random.default_rng(20261218)
            n_sec = 5400  # 1.5 h
            t_s = np.arange(n_sec, dtype=np.float64)
            ts_ms = (1_797_500_000_000 + t_s * 1000).astype(np.int64)

            T_ext = 15.0 + 3.0 * np.sin(2.0 * np.pi * t_s / 2400.0) + rng.normal(0.0, 0.05, n_sec)
            T_brd = T_ext + 3.0 + rng.normal(0.0, 0.04, n_sec)
            e_true = 6.0 + 0.2 * np.cos(2.0 * np.pi * t_s / 3600.0)
            RH_ext = np.clip(100.0 * e_true / (6.112 * np.exp(17.62 * T_ext / (243.12 + T_ext))), 15.0, 85.0)
            RH_brd = np.clip(100.0 * e_true / (6.112 * np.exp(17.62 * T_brd / (243.12 + T_brd))), 15.0, 85.0)
            P_ext = 1025.0 + 0.5 * np.sin(2.0 * np.pi * t_s / 4000.0)

            # True HV drift = -20 ppm/C, True Load Conductance drift = +35 ppm/C => Net I drift = +15 ppm/C
            v_true = 800.0 * (1.0 - 20e-6 * (T_ext - 15.0)) + rng.normal(0.0, 0.0015, n_sec)
            g_true = 1e-9 * (1.0 + 35e-6 * (T_ext - 15.0))
            i_true = v_true * g_true + rng.normal(0.0, 8e-12, n_sec)

            # Firmware calibration: V_01V = raw_v * 23887 * 1e-7 + 0 (~0.239 mV/code); I_01nA = raw_i * 14901 * 1e-6 + 0 (~1.49 pA/code)
            gain_v = 23887 * 1e-7  # in 0.1 V / code => 2.3887e-4 V/code
            gain_i = 14901 * 1e-6  # in 0.1 nA / code => 1.4901e-12 A/code
            raw_adc_v = np.rint((v_true / 0.1) / gain_v).astype(np.int64)
            raw_adc_i = np.rint((i_true / 1e-10) / gain_i).astype(np.int64)
            v_q16 = np.rint(v_true / 0.1).astype(np.int64)
            i_q16 = np.rint(i_true / 1e-10).astype(np.int64)

            conn = sqlite3.connect(db_path)
            cur = conn.cursor()
            cur.executescript(
                """
                CREATE TABLE boards (
                    board_pk INTEGER PRIMARY KEY, board_id TEXT UNIQUE NOT NULL,
                    variant_id INTEGER, hw_revision INTEGER, current_unit_exp INTEGER NOT NULL, supported_channels INTEGER
                );
                CREATE TABLE board_samples (
                    board_sample_id INTEGER PRIMARY KEY, board_pk INTEGER NOT NULL, ts_ms INTEGER NOT NULL, state INTEGER,
                    board_temp_raw INTEGER, board_rh_raw INTEGER, ext_temp_raw INTEGER, ext_rh_raw INTEGER,
                    ext_press_raw INTEGER, ext_status INTEGER, uptime_s INTEGER, sys_status INTEGER, fault_cause INTEGER
                );
                CREATE TABLE channel_samples (
                    sample_id INTEGER PRIMARY KEY, board_pk INTEGER NOT NULL, ch INTEGER NOT NULL, ts_ms INTEGER NOT NULL,
                    online INTEGER, v_raw INTEGER, i_raw INTEGER, target_v_raw INTEGER, op_target_v_raw INTEGER,
                    status_flags INTEGER, active_fault INTEGER, fault_history INTEGER, raw_adc_v INTEGER, raw_adc_i INTEGER
                );
                CREATE TABLE channel_cal_configs (
                    board_pk INTEGER NOT NULL, ch INTEGER NOT NULL, updated_ms INTEGER NOT NULL,
                    out_cal_k INTEGER NOT NULL, out_cal_k_exp INTEGER NOT NULL, out_cal_b INTEGER NOT NULL,
                    meas_v_cal_k INTEGER NOT NULL, meas_v_cal_k_exp INTEGER NOT NULL, meas_v_cal_b INTEGER NOT NULL,
                    meas_i_cal_k INTEGER NOT NULL, meas_i_cal_k_exp INTEGER NOT NULL, meas_i_cal_b INTEGER NOT NULL,
                    PRIMARY KEY(board_pk, ch)
                );
                """
            )
            cur.execute("INSERT INTO boards VALUES (1, 'hvb_24bit', 1, 1, -10, 1)")
            cur.execute("INSERT INTO channel_cal_configs VALUES (1, 0, ?, 1, 0, 0, 23887, -7, 0, 14901, -6, 0)", (int(ts_ms[0]),))
            b_rows = [
                (1, int(ts_ms[k]), 2, int(round(T_brd[k] * 10)), int(round(RH_brd[k] * 10)),
                 int(round(T_ext[k] * 10)), int(round(RH_ext[k] * 10)), int(round(P_ext[k] * 10)), 3, int(t_s[k]), 0, 0)
                for k in range(n_sec)
            ]
            cur.executemany(
                "INSERT INTO board_samples (board_pk, ts_ms, state, board_temp_raw, board_rh_raw, ext_temp_raw, ext_rh_raw, ext_press_raw, ext_status, uptime_s, sys_status, fault_cause) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                b_rows,
            )
            c_rows = [
                (1, 0, int(ts_ms[k]), 1, int(v_q16[k]), int(i_q16[k]), 8000, 8000, 2, 0, 0, int(raw_adc_v[k]), int(raw_adc_i[k]))
                for k in range(n_sec)
            ]
            cur.executemany(
                "INSERT INTO channel_samples (board_pk, ch, ts_ms, online, v_raw, i_raw, target_v_raw, op_target_v_raw, status_flags, active_fault, fault_history, raw_adc_v, raw_adc_i) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                c_rows,
            )
            conn.commit()
            conn.close()

            rc = cli_main(["--db", str(db_path), "--board-id", "hvb_24bit", "--startup-hours", "0.0", "--no-plots", "--out-dir", str(out_dir)])
            self.assertEqual(rc, 0)
            data = json.loads((out_dir / "analysis_report.json").read_text(encoding="utf-8"))
            ch0 = data["channels"]["0"]
            self.assertTrue(ch0["using_24bit_v"])
            self.assertTrue(ch0["using_24bit_i"])
            self.assertFalse(data["quantization_audits"]["ch0_v_v"]["under_dithered"])
            self.assertIsNotNone(ch0["voltage_steady_pw"])
            self.assertIsNotNone(ch0["conductance_steady_pw"])
            # Recovers HV source drift (-20 ppm/C) and Conductance drift (+35 ppm/C) within +/-3 ppm/C!
            self.assertAlmostEqual(ch0["voltage_steady_pw"]["coefs"]["T_ext"]["estimate"], -20.0, delta=3.0)
            self.assertAlmostEqual(ch0["conductance_steady_pw"]["coefs"]["T_ext"]["estimate"], 35.0, delta=3.0)

    def test_v4_native_unit_exponents_bypass_raw_adc_reconstruction(self) -> None:
        """Verify v4.0 boards (voltage_unit_exp=-3, current_unit_exp=-12) scale directly without raw_adc."""
        from tools.analysis.drift_analysis.ingest import load_telemetry

        rng = np.random.default_rng(7)
        n_sec = 30
        ts_ms = (1_700_050_000 + np.arange(n_sec)) * 1000
        v_mv = np.full(n_sec, 800_037) + rng.integers(-2, 3, size=n_sec)
        i_pa = np.full(n_sec, 814_246) + rng.integers(-15, 16, size=n_sec)
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "v4_bench.sqlite"
            conn = sqlite3.connect(db_path)
            cur = conn.cursor()
            cur.executescript(
                """
                CREATE TABLE boards (
                    board_pk INTEGER PRIMARY KEY, board_id TEXT, variant_id INTEGER,
                    hw_revision INTEGER, current_unit_exp INTEGER, supported_channels INTEGER,
                    voltage_unit_exp INTEGER
                );
                CREATE TABLE board_samples (
                    board_pk INTEGER, ts_ms INTEGER, state INTEGER,
                    board_temp_raw INTEGER, board_rh_raw INTEGER,
                    ext_temp_raw INTEGER, ext_rh_raw INTEGER, ext_press_raw INTEGER,
                    ext_status INTEGER, uptime_s INTEGER, sys_status INTEGER, fault_cause INTEGER
                );
                CREATE TABLE channel_samples (
                    board_pk INTEGER, ch INTEGER, ts_ms INTEGER, online INTEGER,
                    v_raw INTEGER, i_raw INTEGER, target_v_raw INTEGER, op_target_v_raw INTEGER,
                    status_flags INTEGER, active_fault INTEGER, fault_history INTEGER,
                    raw_adc_v INTEGER, raw_adc_i INTEGER
                );
                """
            )
            cur.execute("INSERT INTO boards VALUES (1, 'jw_hvb', 1, 1, -12, 2, -3)")
            cur.executemany(
                "INSERT INTO board_samples VALUES (1, ?, 2, 240, 450, 230, 440, 10120, 3, ?, 0, 0)",
                [(int(ts_ms[k]), int(k)) for k in range(n_sec)],
            )
            cur.executemany(
                "INSERT INTO channel_samples VALUES (1, 0, ?, 1, ?, ?, 800000, 800000, 2, 0, 0, 9999999, 8888888)",
                [(int(ts_ms[k]), int(v_mv[k]), int(i_pa[k])) for k in range(n_sec)],
            )
            conn.commit()
            conn.close()

            ds = load_telemetry(db_path, board_id="jw_hvb", channels=[0])
            self.assertEqual(ds.board.voltage_unit_exp, -3)
            self.assertEqual(ds.board.current_unit_exp, -12)
            ch0 = ds.channels[0]
            self.assertFalse(ch0.using_24bit_v)
            self.assertFalse(ch0.using_24bit_i)
            self.assertAlmostEqual(float(ch0.v_v[0]), float(v_mv[0]) * 1e-3, places=6)
            self.assertAlmostEqual(float(ch0.i_a[0]), float(i_pa[0]) * 1e-12, places=15)
            self.assertAlmostEqual(ch0.v_lsb_v, 1e-3, places=9)
            self.assertAlmostEqual(ch0.i_lsb_a, 1e-12, places=18)


if __name__ == "__main__":
    unittest.main()
