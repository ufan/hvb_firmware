# Living Guides & Specifications (`docs/guide/`)

Canonical behavioral, protocol, operational, calibration, and developer guides for the Jianwei Power Supply System (`jw_hvb`, `jw_lvb`, host tools, and `psb-svc` / `psb-gateway`).

> **Keeping guides current:** Files in `docs/guide/` are **living specifications** — update them *in place* whenever register semantics, protection policies, CLI/TUI workflows, or hardware integration rules change. For enduring architectural boundary decisions see [`../adr/README.md`](../adr/README.md); for structural PlantUML diagrams see [`../architecture/README.md`](../architecture/README.md).

---

## 1. End Users & System Operators

Day-to-day monitoring, voltage/current configuration, operating modes, and production service deployment:

| Guide | What It Covers |
| --- | --- |
| [`../USER_GUIDE.md`](../USER_GUIDE.md) | Packaged quick-start guide for Tier 1–3 release bundles (`psb-calib`, `psb-factory`, `psb-desktop`, `psb-tui`, `psb-svc`, `psb-gateway`, `psbctl`) |
| [psb-monitor-guide.md](psb-monitor-guide.md) | Tier 2 standalone desktop monitor (`psb-desktop`) and Tier 3 central service (`psb-svc` + `psb-gateway` + `psbctl`): telemetry charts, SQLite retention, histograms, and InfluxDB v2 push |
| [psb-tui-guide.md](psb-tui-guide.md) *(中文: [zh/psb-tui-guide.zh.md](zh/psb-tui-guide.zh.md))* | Interactive `psb-tui` terminal dashboard: single/multi-board setup wizard, Operator Channel Groups, live telemetry, and channel controls |
| [operating-mode-guide.md](operating-mode-guide.md) | **Normal vs. Automatic** operating modes, current protection trips, safe-band recovery, auto-derate retry, and channel state machine |
| [parameter-reference.md](parameter-reference.md) | Per-parameter units, valid ranges, default values, and scaling formulas across HVB and LVB variants |
| [compatibility-matrix.md](compatibility-matrix.md) | Board variants (`jw_hvb`, `jw_lvb`), hardware revisions, and minimum firmware / protocol version requirements |
| [`host/services/psb_svc/README.md`](../../host/services/psb_svc/README.md) & [`host/services/psb_gateway/README.md`](../../host/services/psb_gateway/README.md) | Running the headless `psb-svc` daemon, `psbctl` CLI, and `psb-gateway` browser UI (operator auth & write ownership leases) |
| [ok3568-buildroot-deployment.md](ok3568-buildroot-deployment.md) | **OK3568-C (`aarch64`) Buildroot appliance adaptation**: cross-compilation (static `gRPC`), `/data` NVMe primary + eMMC fallback storage, `0.0.0.0:28080` systemd services, `PATH` layout, and `fs-overlay` checklist |

---

## 2. Factory & Bench Technicians

Board bring-up, flashing, 7-stage manufacturing pipeline, calibration, UART shell diagnostics, and burn-in testing:

| Guide | What It Covers |
| --- | --- |
| [factory-procedures.md](factory-procedures.md) *(中文: [zh/factory-procedures.zh.md](zh/factory-procedures.zh.md))* | End-to-end 7-stage manufacturing & verification sequence (`tools/factory/01_flash` → `psb-calib` / `07_instrumental_cal`) |
| [psb-calib-guide.md](psb-calib-guide.md) *(中文: [zh/psb-calib-guide.zh.md](zh/psb-calib-guide.zh.md))* | **Factory operator SOP** for `psb-calib` (`psb-calib.exe`): dedicated fixture wiring (`J_HI`/`J_GND`/`SW_LOAD`), `HDM3065` LAN/USB setup, PASS/FAIL closed-loop self-test, and single-page A4 PDF stamping |
| [calibration-theory.md](calibration-theory.md) *(中文: [zh/calibration-theory.zh.md](zh/calibration-theory.zh.md))* | **Metrology & circuit physics**: three-axis `k × 10^exp + b` model, `LO → GND1` (`R26`/`D1`), `25.12 MΩ` droop cancellation, `i_cal_k` analysis, `jw_lvb` Hall zero-offset, and NVS persistence rules |
| [psb-factory-reference.md](psb-factory-reference.md) *(中文: [zh/psb-factory-reference.zh.md](zh/psb-factory-reference.zh.md))* | **Expert CLI/REPL & automation reference**: `psb-factory repl/cli` commands, manual calibration walkthrough, and `tools/factory/*.py` automation scripts |
| [flashing-and-debug-guide.md](flashing-and-debug-guide.md) | Flashing and SWD debugging via J-Link or CMSIS-DAP / OpenOCD (`west flash` without wiping Bank 2 NVS calibration) |
| [shell-reference.md](shell-reference.md) | Technician UART/RTT console command reference (`vc`, `mb`, `ss`, `env`) |
| [stress-test.md](stress-test.md) | Automated hardware burn-in, ramp/fault cycling, and RS-485 bus stress testing |

---

## 3. Third-Party Client & Host-Tool Integrators

Implementing a custom Modbus RTU master, integrating against `psb-svc` gRPC, or extending C++ host tools:

| Guide | What It Covers |
| --- | --- |
| [modbus-reference.md](modbus-reference.md) *(中文: [zh/modbus-reference.zh.md](zh/modbus-reference.zh.md))* | **Complete Modbus RTU Protocol v4.0 wire specification**: System (`CURRENT_UNIT_EXP`/`VOLTAGE_UNIT_EXP`/`EXT_ENV_*`), Channel (`0..15`, stride 64), and Extension register blocks, scaling, exceptions, and bring-up sequence |
| [channel-capability-model.md](channel-capability-model.md) | `CH_CAP_*` bitmask contract, capability-gated registers, and multi-variant client discovery rules |
| [client-architecture-and-pitfalls.md](client-architecture-and-pitfalls.md) | Hard-won RS-485 timing, single-worker-per-bus serialization, capability self-healing, and atomic UI table publishing lessons |
| [build-tools.md](build-tools.md) | Building Linux, Windows/MinGW, `find_package(Psb)` SDK, `psb-calib`/`psb-factory`, `psb-desktop`/`psb-tui`, and `psb-svc`/`psb-gateway`/`psbctl` deliverables from `host/` |
| [test-tools.md](test-tools.md) & [`tests/README.md`](../../tests/README.md) | Host CLI/Python verification utilities, `demos/modbus_sim`, 4-tier test/rig architecture (`L0..L3`), and local `tests/bench.local.md` setup |

---

## 4. Firmware & Hardware Engineers

Zephyr RTOS internals, adding board variants or channel drivers, PCB/sensor integration, and release tagging:

| Guide | What It Covers |
| --- | --- |
| [vc-runtime-execution.md](vc-runtime-execution.md) | Single-writer `vc_runtime` worker, `vc_channel` SMF state machine, `reg_store` catalog lifecycle, and step-by-step guide to writing a new hardware channel driver |
| [api-reference.md](api-reference.md) | Internal C firmware APIs (`vc_runtime`, `vc_controller`, `vc_channel_api`, `reg_store`, `modbus_adapter`, `sys_status`) and NVS storage layout |
| [version-management-guide.md](version-management-guide.md) | Cutting `firmware-vX.Y.Z` and `<tool>-vX.Y.Z` tags, bumping `VC_PROTOCOL_MINOR`, and adding board revisions/variants |
| [bme280-micromegas-integration-guide.md](bme280-micromegas-integration-guide.md) | Hardware/PCB milling, HV creepage/clearance, shielded `J7` grounding, and **as-built Protocol v3.4 (`lib/env_monitor/`)** BME280 `P/T/H` Micromegas gas-gain integration guide |
| [mcu-requirements-16ch.md](mcu-requirements-16ch.md) | **Exploratory 16-channel MCU scaling study**: pin, SPI/GPIO/UART, flash/RAM, isolator, and BOM trade-off analysis for a hypothetical 16-channel board redesign (not an active firmware spec) |

---

## Subdirectories

- [`assets/`](assets/) — Mermaid (`*.mmd`) sources and rendered (`*.png`) diagrams embedded by the guides above.
- [`zh/`](zh/) — Simplified Chinese translations (`*.zh.md`) of operator, calibration, and Modbus guides.
