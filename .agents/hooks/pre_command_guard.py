#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Antigravity PreToolUse guardrail hook for hvb_firmware.git."""

import json
import re
import sys


def decide(cmd: str) -> dict:
    # 1. Block bare `west` calls that forget ../.venv/bin/west (lacks pyelftools)
    if re.search(r"(?<![/\w.-])west\s+(build|twister|flash|debug)\b", cmd):
        if ".venv/bin" not in cmd and "WEST_BIN" not in cmd:
            return {
                "decision": "deny",
                "reason": (
                    "Bare `west` on PATH lacks Zephyr Python deps (`pyelftools`). "
                    "Use `../.venv/bin/west` (with PATH/VIRTUAL_ENV set) or `./check.sh`."
                ),
            }

    # 2. Require explicit human approval before any full-chip flash erase (wipes Bank 2 NVS calibration)
    if (
        re.search(r"west\s+flash\b.*--erase\b", cmd)
        or re.search(r"\bmass_erase\b", cmd)
        or "factory_bringup.sh" in cmd
    ):
        return {
            "decision": "force_ask",
            "reason": (
                "Full-chip erase wipes Flash Bank 2 NVS calibration data (0x08100000 on jw_hvb). "
                "Approve only for uncalibrated factory bring-up."
            ),
        }

    # 3. Require explicit human approval on destructive git commands
    if (
        re.search(r"\bgit\s+reset\s+--hard\b", cmd)
        or re.search(r"\bgit\s+push\b.*(\s--force\b|\s-f\b)", cmd)
        or re.search(r"\bgit\s+clean\s+-[a-zA-Z]*f", cmd)
        or re.search(r"\bgit\s+branch\s+-D\s+main\b", cmd)
    ):
        return {
            "decision": "force_ask",
            "reason": "Destructive git command detected — requires explicit user confirmation.",
        }

    return {"decision": "allow"}


def main() -> None:
    try:
        payload = json.load(sys.stdin)
    except Exception:
        print(json.dumps({"decision": "allow"}))
        return

    cmd = (
        payload.get("toolCall", {})
        .get("args", {})
        .get("CommandLine", "")
    )
    print(json.dumps(decide(cmd)))


if __name__ == "__main__":
    main()
