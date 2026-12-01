#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Antigravity PreToolUse guardrail hook for hvb_firmware.git."""

import glob
import json
import os
import re
import sys


_SERIAL_CLIENTS_RE = re.compile(
    r"\b(psb_demo_cli|psb_demo_tui|psb_demo_gui|psb_factory_tui|psb-svc|"
    r"mbpoll|board_test\.sh|stress_test\.py|picocom|minicom|tio|stty)\b"
    r"|serial\.Serial|open\([^)]*/dev/tty(?:ACM|USB)"
)


def _find_port_holders(port_path: str) -> list[str]:
    """Return ['PID (comm)', ...] of processes currently holding `port_path` open."""
    try:
        target = os.path.realpath(port_path)
    except OSError:
        return []
    if not os.path.exists(target):
        return []

    my_pid = os.getpid()
    holders: list[str] = []
    seen_pids: set[int] = set()

    for fd_dir in glob.iglob("/proc/[0-9]*/fd"):
        try:
            pid = int(fd_dir.split("/")[2])
        except ValueError:
            continue
        if pid == my_pid or pid in seen_pids:
            continue
        try:
            entries = os.listdir(fd_dir)
        except OSError:
            continue
        for entry in entries:
            try:
                resolved = os.path.realpath(os.path.join(fd_dir, entry))
            except OSError:
                continue
            if resolved == target:
                seen_pids.add(pid)
                comm = "unknown"
                try:
                    with open(f"/proc/{pid}/comm", "r", encoding="utf-8") as fh:
                        comm = fh.read().strip()
                except OSError:
                    pass
                holders.append(f"PID {pid} ({comm})")
                break
    return holders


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

    # 4. Block concurrent RS-485 / UART serial master contention on /dev/ttyACM* or /dev/ttyUSB*
    ports = sorted(set(re.findall(r"/dev/tty(?:ACM|USB)\d+", cmd)))
    if ports and _SERIAL_CLIENTS_RE.search(cmd):
        for port in ports:
            holders = _find_port_holders(port)
            if holders:
                return {
                    "decision": "deny",
                    "reason": (
                        f"Serial port {port} is already held open by {', '.join(holders)}. "
                        "Two RS-485/UART clients cannot share one port without corrupting traffic; "
                        "stop or coordinate with the existing owner first."
                    ),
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
