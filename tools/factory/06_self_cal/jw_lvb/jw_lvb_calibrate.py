#!/usr/bin/env python3
"""Deprecated thin wrapper delegating to `psb-calib --headless --mode self --expect-board lvb`.

Copyright (c) 2026 Jianwei
SPDX-License-Identifier: Apache-2.0
"""

import argparse
import os
import pathlib
import shutil
import subprocess
import sys

MIN_LVB_INTERVAL_S = 2.0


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
    parser = argparse.ArgumentParser(
        description=(
            "Compatibility wrapper delegating jw_lvb 10-CH zero-offset calibration "
            "to `psb-calib --headless --mode self --expect-board lvb`."
        )
    )
    parser.add_argument("--port", default="/dev/ttyUSB0", help="Serial port")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate")
    parser.add_argument("--slave", type=int, default=1, help="Slave ID")
    parser.add_argument("--channels", default=None, help="Comma-separated channels")
    parser.add_argument("--samples", type=int, default=6, help="Live samples per channel")
    parser.add_argument("--interval", type=float, default=2.0,
                        help="Seconds between samples (clamped to >= 2.0 s for 1.92 s oversample window)")
    parser.add_argument("--force-loaded", action="store_true")
    parser.add_argument("--operator", default=None)
    parser.add_argument("--serial", default=None)
    parser.add_argument("--report-dir", default=None)
    parser.add_argument("--no-report", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("-y", "--yes", action="store_true")
    return parser


def build_psb_calib_cmd(argv=None, psb_calib_bin: str = "psb-calib") -> list[str]:
    args = build_parser().parse_args(argv)
    if args.samples < 1:
        raise ValueError("--samples must be >= 1")

    interval_s = args.interval
    if interval_s < MIN_LVB_INTERVAL_S:
        print(
            f"[NOTICE] Clamping --interval {interval_s:g} s -> {MIN_LVB_INTERVAL_S:g} s "
            "to exceed jw_lvb's 1.92 s ADC oversample window.",
            file=sys.stderr,
        )
        interval_s = MIN_LVB_INTERVAL_S

    cmd = [
        psb_calib_bin,
        "--headless",
        "--mode", "self",
        "--expect-board", "lvb",
        "--port", args.port,
        "--baud", str(args.baud),
        "--slave", str(args.slave),
        "--lvb-samples", str(args.samples),
        "--lvb-interval-ms", str(round(interval_s * 1000.0)),
    ]
    if args.channels:
        cmd.extend(["--channels", args.channels])
    if args.force_loaded:
        cmd.append("--force-loaded")
    if args.operator:
        cmd.extend(["--operator", args.operator])
    if args.serial:
        cmd.extend(["--sn", args.serial])
    if args.report_dir:
        cmd.extend(["--report-dir", args.report_dir])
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
        "[DEPRECATED] tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py now delegates "
        f"to '{psb_bin} --headless --mode self --expect-board lvb'. "
        "Prefer invoking `psb-calib --headless` directly.",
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
