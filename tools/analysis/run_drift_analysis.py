#!/usr/bin/env python3
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Executable CLI wrapper for the Jianwei PSB current-drift analysis toolkit."""

from pathlib import Path
import sys

# Ensure tools/analysis is on sys.path regardless of caller's CWD
_SCRIPT_DIR = Path(__file__).resolve().parent
if str(_SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(_SCRIPT_DIR))

from drift_analysis.cli import main

if __name__ == "__main__":
    raise SystemExit(main())
