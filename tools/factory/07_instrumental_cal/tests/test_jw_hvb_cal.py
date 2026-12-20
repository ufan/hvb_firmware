#!/usr/bin/env python3
"""Unit tests for the thin Python compatibility wrappers delegating to psb-calib --headless.

Copyright (c) 2026 Jianwei
SPDX-License-Identifier: Apache-2.0
"""

import importlib.util
import io
import os
import pathlib
import subprocess
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[4]


def _load_module(name: str, path: pathlib.Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


hvb_cal = _load_module(
    "jw_hvb_cal",
    REPO_ROOT / "tools" / "factory" / "07_instrumental_cal" / "jw_hvb_cal.py",
)
hvb_self = _load_module(
    "jw_hvb_selfcal",
    REPO_ROOT / "tools" / "factory" / "06_self_cal" / "jw_hvb" / "jw_hvb_selfcal.py",
)
lvb_cal = _load_module(
    "jw_lvb_calibrate",
    REPO_ROOT / "tools" / "factory" / "06_self_cal" / "jw_lvb" / "jw_lvb_calibrate.py",
)


class WrapperTranslationTests(unittest.TestCase):
    def test_hvb_instrumental_full_flags_and_timing(self):
        cmd = hvb_cal.build_psb_calib_cmd([
            "--port", "/dev/ttyACM2",
            "--slave", "3",
            "--dmm", "usb",
            "--channels", "0",
            "--fractions", "0.2,0.5,0.8",
            "--samples-per-point", "6,4,3",
            "--settle-timeout-s", "8.5",
            "--ramp-down-step-s", "1.2",
            "--step1-countdown-s", "5",
            "--verify-current", "0:1e9,1:2e9",
            "--verify-current-tol-pct", "5.5",
            "--operator", "yong",
            "--serial", "SN-01",
            "--no-report",
            "--dry-run",
            "-y",
        ], psb_calib_bin="/opt/bin/psb-calib")
        self.assertEqual(cmd[0], "/opt/bin/psb-calib")
        self.assertIn("--headless", cmd)
        self.assertEqual(cmd[cmd.index("--mode") + 1], "instrumental")
        self.assertEqual(cmd[cmd.index("--expect-board") + 1], "hvb")
        self.assertEqual(cmd[cmd.index("--settle-timeout-ms") + 1], "8500")
        self.assertEqual(cmd[cmd.index("--ramp-down-step-ms") + 1], "1200")
        self.assertEqual(cmd[cmd.index("--step1-countdown-s") + 1], "5")
        self.assertEqual(cmd[cmd.index("--verify-loads") + 1], "0:1e9,1:2e9")
        self.assertEqual(cmd[cmd.index("--verify-tol-pct") + 1], "5.5")
        self.assertEqual(cmd[cmd.index("--sn") + 1], "SN-01")
        self.assertEqual(cmd[cmd.index("--channels") + 1], "0")
        self.assertIn("--no-report", cmd)
        self.assertIn("--no-ledger", cmd)
        self.assertIn("--dry-run", cmd)
        self.assertIn("--yes", cmd)

    def test_hvb_instrumental_verify_only_and_unloaded_default(self):
        cmd_unloaded = hvb_cal.build_psb_calib_cmd(["--port", "/dev/ttyACM2"])
        self.assertEqual(cmd_unloaded[cmd_unloaded.index("--verify-loads") + 1], "none")
        self.assertNotIn("--verify-only", cmd_unloaded)

        cmd_vo = hvb_cal.build_psb_calib_cmd([
            "--port", "/dev/ttyACM2",
            "--verify-current-only",
            "--verify-current", "1e9",
        ])
        self.assertIn("--verify-only", cmd_vo)
        self.assertEqual(cmd_vo[cmd_vo.index("--verify-loads") + 1], "1e9")

        with self.assertRaises(ValueError):
            hvb_cal.build_psb_calib_cmd(["--verify-current-only"])

        with self.assertRaises(ValueError):
            hvb_cal.build_psb_calib_cmd(["--fractions", "0.2,0.8", "--samples-per-point", "5"])

    def test_hvb_selfcal_translation(self):
        cmd = hvb_self.build_psb_calib_cmd([
            "--port", "/dev/ttyUSB0",
            "--channels", "1",
            "--max-residual-v", "12.0",
            "--dry-run",
        ], psb_calib_bin="/usr/bin/psb-calib")
        self.assertEqual(cmd[cmd.index("--mode") + 1], "self")
        self.assertEqual(cmd[cmd.index("--expect-board") + 1], "hvb")
        self.assertEqual(cmd[cmd.index("--dmm") + 1], "none")
        self.assertEqual(cmd[cmd.index("--verify-loads") + 1], "none")
        self.assertEqual(cmd[cmd.index("--max-residual-v") + 1], "12.0")
        self.assertEqual(cmd[cmd.index("--channels") + 1], "1")
        self.assertIn("--dry-run", cmd)

    def test_lvb_calibrate_translation_and_interval_clamp(self):
        stderr = io.StringIO()
        with mock.patch("sys.stderr", stderr):
            cmd = lvb_cal.build_psb_calib_cmd([
                "--port", "/dev/ttyACM0",
                "--samples", "8",
                "--interval", "0.6",
                "--force-loaded",
                "--serial", "LVB-09",
                "--no-report",
                "-y",
            ], psb_calib_bin="/usr/bin/psb-calib")
        self.assertEqual(cmd[cmd.index("--mode") + 1], "self")
        self.assertEqual(cmd[cmd.index("--expect-board") + 1], "lvb")
        self.assertEqual(cmd[cmd.index("--lvb-samples") + 1], "8")
        self.assertEqual(cmd[cmd.index("--lvb-interval-ms") + 1], "2000")
        self.assertIn("--force-loaded", cmd)
        self.assertEqual(cmd[cmd.index("--sn") + 1], "LVB-09")
        self.assertIn("--no-report", cmd)
        self.assertIn("--no-ledger", cmd)
        self.assertIn("--yes", cmd)
        self.assertIn("Clamping --interval 0.6 s -> 2 s", stderr.getvalue())

        with self.assertRaises(ValueError):
            lvb_cal.build_psb_calib_cmd(["--samples", "0"])

    def test_resolve_psb_calib_bin_env_override(self):
        with mock.patch.dict(os.environ, {"PSB_CALIB_BIN": "/custom/psb-calib"}):
            self.assertEqual(hvb_cal.resolve_psb_calib_bin(), "/custom/psb-calib")
            self.assertEqual(hvb_self.resolve_psb_calib_bin(), "/custom/psb-calib")
            self.assertEqual(lvb_cal.resolve_psb_calib_bin(), "/custom/psb-calib")

    def test_live_binary_accepts_all_wrapper_flags_when_built(self):
        bin_path = REPO_ROOT / "host" / "bin" / ("psb-calib.exe" if os.name == "nt" else "psb-calib")
        if not bin_path.is_file():
            self.skipTest("host/bin/psb-calib not built yet")
        help_res = subprocess.run([str(bin_path), "--help"], capture_output=True, text=True, check=False)
        self.assertEqual(help_res.returncode, 0)
        for flag in (
            "--headless", "--mode", "--expect-board", "--channels", "--dry-run",
            "--barrier-cmd", "--verify-loads", "--verify-only", "--skip-self-test",
            "--pdf-out", "--no-report", "--no-ledger", "--lvb-samples", "--lvb-interval-ms",
            "--force-loaded", "--dmm-nplc", "--dmm-range-v", "--dmm-disconnect-max-v",
            "--settle-timeout-ms", "--ramp-down-step-ms", "--max-residual-v",
            "--load-suspect-fraction", "--verify-tol-pct", "--step1-countdown-s",
        ):
            self.assertIn(flag, help_res.stdout)


if __name__ == "__main__":
    unittest.main()
