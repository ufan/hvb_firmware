# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Command-line interface for the PSB current-drift analysis toolkit."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys
from typing import List, Optional, Sequence

from .ingest import parse_iso_to_ms
from .report import run_analysis


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="drift_analysis",
        description="Statistical current-drift analysis for psb_monitor SQLite telemetry.",
    )
    parser.add_argument(
        "--db",
        type=Path,
        required=True,
        help="Path to psb_monitor.sqlite (opened strictly read-only via mode=ro).",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Directory to write analysis_report.md, analysis_report.json, and PNG plots.",
    )
    parser.add_argument(
        "--board-pk",
        type=int,
        default=None,
        help="Board primary key in SQLite `boards` table.",
    )
    parser.add_argument(
        "--board-id",
        type=str,
        default=None,
        help="Board ID string in SQLite `boards` table (e.g., home_jw_hvb).",
    )
    parser.add_argument(
        "--channels",
        type=int,
        nargs="+",
        default=None,
        help="Channel indices to analyze (default: all channels present for the board).",
    )
    parser.add_argument(
        "--start",
        type=str,
        default=None,
        help="Start timestamp (ISO-8601, e.g. 2026-12-17T17:40:00+08:00).",
    )
    parser.add_argument(
        "--end",
        type=str,
        default=None,
        help="End timestamp (ISO-8601).",
    )
    parser.add_argument(
        "--min-target-v",
        type=float,
        default=None,
        help="Minimum target voltage [V] to include (e.g. 790.0 for 800 V run).",
    )
    parser.add_argument(
        "--include-ramping",
        action="store_true",
        help="Do not filter out ramping / unsettled voltage samples.",
    )
    parser.add_argument(
        "--startup-hours",
        type=float,
        default=2.0,
        help="Startup relaxation cutoff in hours (default: 2.0).",
    )
    parser.add_argument(
        "--resample-s",
        type=int,
        default=60,
        help="Uniform resampling bin size in seconds (default: 60).",
    )
    parser.add_argument(
        "--dlm-max-lag",
        type=int,
        default=30,
        help="Maximum lag in resampled steps for CCF and DLM (default: 30).",
    )
    parser.add_argument(
        "--granger-order",
        type=int,
        default=5,
        help="Lag order for bidirectional Granger causality F-test (default: 5).",
    )
    parser.add_argument(
        "--horizons",
        type=int,
        nargs="+",
        default=[1, 5, 15, 30, 60],
        help="Differencing horizons in resampled steps (default: 1 5 15 30 60).",
    )
    parser.add_argument(
        "--no-plots",
        action="store_true",
        help="Skip PNG figure generation (writes only Markdown and JSON reports).",
    )
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    start_ms = parse_iso_to_ms(args.start) if args.start else None
    end_ms = parse_iso_to_ms(args.end) if args.end else None

    payload = run_analysis(
        db_path=args.db,
        out_dir=args.out_dir,
        board_pk=args.board_pk,
        board_id=args.board_id,
        channels=args.channels,
        start_ms=start_ms,
        end_ms=end_ms,
        min_target_v=args.min_target_v,
        exclude_ramping=not args.include_ramping,
        startup_hours=args.startup_hours,
        resample_s=args.resample_s,
        dlm_max_lag=args.dlm_max_lag,
        granger_order=args.granger_order,
        multiscale_horizons=args.horizons,
        generate_plots=not args.no_plots,
    )

    board_id = payload["board"]["board_id"]
    dur_h = payload["time_window"]["duration_hours"]
    n_bins = payload["resample"]["valid_bins"]
    print(
        f"[drift_analysis] Completed for {board_id} ({dur_h:.2f} h, {n_bins} bins). "
        f"Report: {args.out_dir / 'analysis_report.md'}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
