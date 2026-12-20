#!/usr/bin/env python3
"""Deprecated thin wrapper delegating to `psb-calib --headless --mode instrumental`.

Copyright (c) 2026 Jianwei
SPDX-License-Identifier: Apache-2.0

All Modbus RTU, HDM3065 SCPI/USBTMC/VISA/WinUSB, OLS fitting, safety barrier,
and PDF/JSON/ledger logic now lives solely in Tier 1 C++17 `psb-calib`
(`Psb::Calibration`) to eliminate dual-implementation drift.
"""

import argparse
import os
import pathlib
import shutil
import subprocess
import sys

DEFAULT_FRACTIONS = "0.10,0.30,0.50,0.70,0.90"
DEFAULT_SAMPLES_PER_POINT = "5,4,3,3,2"


def resolve_psb_calib_bin() -> str:
    env_bin = os.environ.get("PSB_CALIB_BIN")
    if env_bin:
        return env_bin
    exe_name = "psb-calib.exe" if os.name == "nt" else "psb-calib"
    repo_root = pathlib.Path(__file__).resolve().parents[3]
    local_bin = repo_root / "host" / "bin" / exe_name
    if local_bin.is_file():
        return str(local_bin)
    found = shutil.which(exe_name) or shutil.which("psb-calib")
    if found:
        return found
    return exe_name


def build_parser() -> argparse.ArgumentParser:
    default_report_dir = str(pathlib.Path(__file__).resolve().parent / "reports")
    parser = argparse.ArgumentParser(
        description=(
            "Compatibility wrapper delegating jw_hvb 2-step instrumental calibration "
            "to `psb-calib --headless --mode instrumental --expect-board hvb`."
        )
    )
    parser.add_argument("--port", default="/dev/ttyACM2", help="Modbus RTU serial port")
    parser.add_argument("--baud", type=int, default=115200, help="Modbus baud rate")
    parser.add_argument("--slave", type=int, default=1, help="Modbus slave ID")
    parser.add_argument("--dmm", default="scpi://192.168.101.9:5025",
                        help="DMM URI (scpi://..., usb, usbtmc://auto, serial://..., manual)")
    parser.add_argument("--dmm-nplc", type=float, default=10.0)
    parser.add_argument("--dmm-range-v", type=float, default=2000.0)
    parser.add_argument("--dmm-disconnect-max-v", type=float, default=5.0)
    parser.add_argument("--channels", default=None, help="Comma-separated channel indices")
    parser.add_argument("--fractions", default=DEFAULT_FRACTIONS)
    parser.add_argument("--samples-per-point", default=DEFAULT_SAMPLES_PER_POINT)
    parser.add_argument("--max-voltage", type=float, default=2000.0)
    parser.add_argument("--settle-timeout-s", type=float, default=15.0)
    parser.add_argument("--ramp-down-step-s", type=float, default=0.5)
    parser.add_argument("--step1-countdown-s", type=int, default=0)
    parser.add_argument("--load-suspect-fraction", type=float, default=0.05)
    parser.add_argument("--max-residual-v", type=float, default=5.0)
    parser.add_argument("--verify-current", default=None,
                        help="Load resistance spec (e.g. '1e9' or '0:1e9,1:2e9'); omit for unloaded")
    parser.add_argument("--verify-current-only", action="store_true",
                        help="Run only Normal-mode verification (requires --verify-current)")
    parser.add_argument("--verify-current-tol-pct", type=float, default=7.0)
    parser.add_argument("--operator", default="unknown")
    parser.add_argument("--serial", default="unknown")
    parser.add_argument("--report-dir", default=default_report_dir)
    parser.add_argument("--no-report", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("-y", "--yes", action="store_true")
    return parser


def build_psb_calib_cmd(argv=None, psb_calib_bin: str = "psb-calib") -> list[str]:
    args = build_parser().parse_args(argv)

    fractions = [x.strip() for x in args.fractions.split(",") if x.strip()]
    samples = [x.strip() for x in args.samples_per_point.split(",") if x.strip()]
    if len(fractions) < 2:
        raise ValueError("--fractions requires at least 2 points")
    if len(fractions) != len(samples):
        raise ValueError("--fractions and --samples-per-point must have the same length")
    if args.verify_current_only and not args.verify_current:
        raise ValueError("--verify-current-only requires --verify-current (e.g. 0:1e9,1:2e9)")

    cmd = [
        psb_calib_bin,
        "--headless",
        "--mode", "instrumental",
        "--expect-board", "hvb",
        "--port", args.port,
        "--baud", str(args.baud),
        "--slave", str(args.slave),
        "--dmm", args.dmm,
        "--dmm-nplc", str(args.dmm_nplc),
        "--dmm-range-v", str(args.dmm_range_v),
        "--dmm-disconnect-max-v", str(args.dmm_disconnect_max_v),
        "--fractions", ",".join(fractions),
        "--samples-per-point", ",".join(samples),
        "--max-voltage", str(args.max_voltage),
        "--settle-timeout-ms", str(max(1, round(args.settle_timeout_s * 1000.0))),
        "--ramp-down-step-ms", str(max(0, round(args.ramp_down_step_s * 1000.0))),
        "--step1-countdown-s", str(args.step1_countdown_s),
        "--load-suspect-fraction", str(args.load_suspect_fraction),
        "--max-residual-v", str(args.max_residual_v),
        "--verify-tol-pct", str(args.verify_current_tol_pct),
        "--operator", args.operator,
        "--sn", args.serial,
        "--report-dir", args.report_dir,
        "--verify-loads", args.verify_current if args.verify_current else "none",
    ]
    if args.channels:
        cmd.extend(["--channels", args.channels])
    if args.verify_current_only:
        cmd.append("--verify-only")
    if args.no_report:
        cmd.extend(["--no-report", "--no-ledger"])
    if args.dry_run:
        cmd.append("--dry-run")
    if args.yes:
        cmd.append("--yes")
    return cmd


def main(argv=None) -> int:
    try:
        psb_bin = resolve_psb_calib_bin()
        cmd = build_psb_calib_cmd(argv, psb_calib_bin=psb_bin)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    print(
        "[DEPRECATED] tools/factory/07_instrumental_cal/jw_hvb_cal.py now delegates "
        f"to '{psb_bin} --headless'. Prefer invoking `psb-calib --headless` directly.",
        file=sys.stderr,
    )
    try:
        return subprocess.run(cmd, check=False).returncode
    except FileNotFoundError:
        print(
            f"ERROR: Could not find '{psb_bin}'. Build host/ (`cmake --build host/build/linux-service "
            "--target psb-calib`) or set PSB_CALIB_BIN=/path/to/psb-calib.",
            file=sys.stderr,
        )
        return 127


if __name__ == "__main__":
    sys.exit(main())
