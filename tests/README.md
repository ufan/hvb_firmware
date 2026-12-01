# Test Infrastructure & Hardware Rigs

This directory owns firmware unit/seam test suites, architecture boundary checks, and the repository-wide verification model spanning **host simulation → bench HIL → target appliance integration**.

For host/factory CLI test script flags (`board_test.sh`, `stress_test.py`, `dac_sweep_test.sh`, `factory_bringup.sh`), see [`../docs/guide/test-tools.md`](../docs/guide/test-tools.md).

---

## 1. Four-Tier Test & Hardware Rig Model

| Tier | Environment / Rig Archetype | Runner / Entrypoint | Speed | Hardware Required |
| --- | --- | --- | --- | --- |
| **L0 — Host & Native Sim** | Developer workstation or CI container (zero hardware) | `./check.sh --quick` (`< 2s`) / `./check.sh` (`~25s`) | `< 2s – 25s` | None (`native_posix`, `native_sim`, CTest mocks) |
| **L1 — Wire Simulator Rig** | Spare STM32 MCU board running `demos/modbus_sim` over RS-485 | `psb_demo_cli`, `psb_demo_tui`, `psb-svc` | Interactive | 1 MCU board + USB-RS485 adapter (no HV stage needed) |
| **L2 — Bench HIL Rig** | Workstation + SWD probe (J-Link / CMSIS-DAP) + USB-RS485 multi-drop bus + `jw_hvb` / `jw_lvb` boards | `flash.sh`, `board_test.sh`, `stress_test.py`, `dac_sweep_test.sh` | `15s – 60s` | Real `jw_hvb` / `jw_lvb` boards + SWD + RS-485 |
| **L3 — Target Appliance / IPC Rig** | SSH-accessible Linux edge SBC (`arm64`) or industrial PC (`x86_64` Ubuntu) connected to PSB boards | `deploy_psb_svc_linux.sh` tarball → `psb-svc` + `psb-gateway` + `psbctl` | `1 – 3 min` | Target Linux host (`x86_64` IPC or `arm64` SBC) + RS-485 bus |

### Hardware Rig Topologies (`L2` & `L3`)

- **L2 Engineering Bench HIL**:
  - **SWD Flash/Debug**: SEGGER J-Link (`-r jlink`, default) or CMSIS-DAP probe such as Raspberry Pi Debug Probe (`-r openocd`, optionally exposing the board's technician UART shell over CDC `/dev/ttyACM*`).
  - **RS-485 Bus**: USB-to-RS485 transceiver (`/dev/ttyACM*` or `/dev/ttyUSB*`) connected to 1..N `jw_hvb` / `jw_lvb` boards at distinct Modbus slave IDs (`1..247`).
  - **Safety rule**: Never run `west flash --erase` or `factory_bringup.sh` on calibrated boards (wipes Bank 2 NVS `vc/chN/cal`), and never toggle LV distribution rails that power downstream equipment without explicit confirmation.
- **L3 Target Appliance / IPC Integration**:
  - **Industrial PC (`x86_64` Ubuntu)** or **Edge SBC (`arm64` Linux, e.g. onboard `/dev/ttyS*` RS-485)**: validates packaged `psb-svc`, `psb-gateway`, `psbctl`, systemd units (`psb-svc@.service`), Unix-socket permissions, and remote HTTP/SSE + Write Ownership Lease behavior under real multi-process deployment conditions.

---

## 2. Local Bench Inventory (`tests/bench.local.md`)

Concrete lab machine hostnames, SSH aliases, USB port mappings (`/dev/ttyACM*`), slave IDs, and board calibration/load notes are **site-specific and excluded from Git**:

- **Template (tracked)**: [`tests/bench.example.md`](bench.example.md)
- **Live local inventory (gitignored)**: `tests/bench.local.md`

To configure a new workstation or bench:
```sh
cp tests/bench.example.md tests/bench.local.md
# Edit tests/bench.local.md with your attached probes, /dev/tty* ports, slave IDs, and SSH test hosts
```
Coding agents and the [`hw-bench-verify`](../.agents/skills/hw-bench-verify/SKILL.md) runbook read `tests/bench.local.md` automatically before touching hardware, while keeping tracked ADRs and guides free of lab hostnames and paths.

---

## 3. Two-Speed Local Verification (`./check.sh`)

From the repository root (or any isolated `git worktree`):

```sh
# Fast loop during prototyping / small edits (< 2s: arch guard + host CTest)
./check.sh --quick

# Full pre-push gate (~25s: arch guard + host CTest + Twister + jw_hvb/jw_lvb builds)
./check.sh
```

---

## 4. Running Individual Suites

### 4.1 Firmware Unit & Seam Tests (`L0`, `tests/`)

Always invoke `west` from the parent workspace virtualenv (`../.venv/bin/west`):

```sh
# All voltage-control suites (native_posix) + ADS1232 driver suite (native_sim)
../.venv/bin/west twister -p native_posix -p native_sim \
    -T tests/voltage_control -T tests/drivers/ads1232 -O build/twister

# Focused single suite (e.g. reg_store or shell)
../.venv/bin/west twister -p native_posix -T tests/voltage_control/reg_store -O build/twister
../.venv/bin/west twister -p native_posix -T tests/voltage_control/shell -O build/twister
```

Suites under `tests/voltage_control/` share the mock channel provider at `tests/voltage_control/common/vc_channel_stub.c`:
- `reg_store` — Semantic Register IDs, static catalog uniqueness, 16-channel composition, and Modbus v3 wire-offset invariants
- `vc` — Public `vc_init()` / `vc_ctx_start()` + `reg_store` read/write seam
- `modbus_adapter` — Protocol v3.3 register mapping, exceptions, and `CONFIG_SETTINGS` persistence
- `shell` — Consolidated embedded shell tests (`vc`, `mb`, `ss`, and `cal_verify`)
- `vc_channel_state`, `vc_controller`, `domain` — Protection, ramping, calibration gain/exponent, capability gating, and fault-recovery state machine

### 4.2 Host & Service Unit Tests (`L0`, `tools/`)

```sh
cmake --preset linux-service -S tools
cmake --build tools/build/linux-service -j
ctest --test-dir tools/build/linux-service --output-on-failure

# Single Catch2 suite
ctest --test-dir tools/build/linux-service -R psb_gateway_tests --output-on-failure
```

### 4.3 Hardware Feature & Stress Tests (`L2`, Connected Board)

```sh
# End-to-end Protocol v3.3 CLI & capability feature check (HV outputs stay off by default)
tools/factory/03_feature_test/board_test.sh --port <RS485_PORT> --slave <SLAVE_ID>

# RS-485 bus timing & register stress test (CI profile)
../.venv/bin/python3 tools/factory/04_stress_test/stress_test.py --mode ci --port <RS485_PORT> --slave <SLAVE_ID>
```

---

## 5. Testing Guidelines (Avoiding Test Bloat)

1. **Protect high-consequence seams**: Always cover HV safety/fault transitions, wire register layouts (`reg_store` / `modbus_adapter`), and host write-lease/policy rules (`psb_service_core`).
2. **Test public seams, not private internals**: Write new firmware tests against the `Register Catalog` (`reg_read`/`reg_write`) or protocol adapter rather than adding parallel internal `vc_controller_*` suites, and reuse `tests/voltage_control/common/vc_channel_stub.c`.
3. **Keep prototyping lightweight**: Skip ceremony during exploratory spikes or board bring-up; add focused seam tests once behavior stabilizes, and run `./check.sh` once before pushing to `main`.
