---
name: hw-bench-verify
description: End-to-end hardware bench verification runbook for connected jw_hvb / jw_lvb boards over J-Link/OpenOCD and RS-485. Use when asked to build, flash, and smoke/stress-test firmware or psb-svc/psb-gateway against real hardware attached to /dev/ttyACM* or /dev/ttyUSB*.
---

# Hardware Bench Verification Runbook

Run hardware build/flash/test inside an isolated `self` subagent (`invoke_subagent`) whenever possible so build logs and multi-thousand-transaction stress outputs stay out of the main conversation context.

## 0. Read Local Bench Inventory First (`tests/bench.local.md`)
Before probing ports or SSH hosts, check `tests/bench.local.md` (or, inside a `git worktree`, `"$(dirname "$(git rev-parse --git-common-dir)")/tests/bench.local.md"`). It records the live SWD probes, RS-485 `/dev/tty*` port, per-board Slave IDs, power-rail safety constraints (e.g. `jw_lvb` channels powering downstream equipment), and SSH-configured `L3` test hosts. Never copy hostnames or `/home/...` paths from `tests/bench.local.md` into tracked docs or ADRs.

## 1. Mandatory Safety Invariants
1. **Never full-chip erase calibrated boards**: Use `tools/factory/01_flash/flash.sh` or plain `../.venv/bin/west flash` (sector-erase only) so Flash Bank 2 NVS calibration (`0x08100000` on `jw_hvb`) is preserved.
2. **Multi-drop RS-485 bus awareness**: A single `/dev/ttyACM*` adapter may host multiple boards at different slave IDs (check `~/.psb_demo_app/topology.toml` or probe slave IDs `1..5` with `tools/bin/psb_demo_cli -p <PORT> -i <ID> info` and match `VARIANT_ID`: `1 = jw_hvb`, `2 = jw_lvb`).
3. **Single Serial Bus Owner**: Check `pgrep -a 'psb-svc|psb_demo'` and `lsof <PORT>` before starting bench tests; stop any temporary `psb-svc`/`psb-gateway` daemons and leave all HV channels disabled (`0.0 V`, status `0x0000`) when finished.

## 2. Standard Verification Sequence

1. **Build firmware (using workspace venv)**:
   ```bash
   PATH="$(cd ../.venv/bin && pwd):$PATH" VIRTUAL_ENV="$(cd ../.venv && pwd)" \
       ../.venv/bin/west build -p auto -b jw_hvb -d build/hw_verify applications/psb_controller
   ```
2. **Flash firmware (sector-erase only)**:
   ```bash
   PATH="$(cd ../.venv/bin && pwd):$PATH" \
       tools/factory/01_flash/flash.sh --board jw_hvb --build-dir build/hw_verify --runner jlink
   ```
3. **Verify identity & preserved calibration**:
   ```bash
   tools/bin/psb_demo_cli -p <PORT> -i <SLAVE> info
   tools/bin/psb_demo_cli -p <PORT> -i <SLAVE> channel 0 cal
   ```
4. **Feature & CI stress suite (HV outputs remain off without `--exercise-outputs`)**:
   ```bash
   tools/factory/03_feature_test/board_test.sh --port <PORT> --baud 115200 --slave <SLAVE> --cli tools/bin/psb_demo_cli
   ../.venv/bin/python3 tools/factory/04_stress_test/stress_test.py --mode ci --port <PORT> --baud 115200 --slave <SLAVE>
   ```
   *(Note: `stress_test.py` writes and saves `CH0 target_v = 0`; restore any prior non-zero configured target if needed.)*
5. **Final safe-state check**:
   ```bash
   tools/bin/psb_demo_cli -p <PORT> -i <SLAVE> status
   ```
