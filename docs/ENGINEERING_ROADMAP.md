# Jianwei Power Supply System — Living Engineering Roadmap

**Last Updated:** 2026-12-08  
**Baseline:** `hvb_firmware.git` `main` @ `fc5ef00` (Protocol **v3.4**, Zephyr v3.7.2 T2 west workspace)

## Role in Workflow

`docs/ENGINEERING_ROADMAP.md` is the repository's **living engineering control tower** — the single source of truth answering *"how healthy is the system right now?"* and *"what should we work on next?"*:

- **What belongs here**: Current health scorecard, prioritized cross-cutting backlog (structural debt, scalability, next-gen features, hardware commissioning), and concise links to tactical execution plans.
- **What does NOT belong here**: Behavioral/wire specs (put in [`docs/guide/`](guide/README.md)), enduring architectural contracts (put in [`docs/adr/`](adr/)), step-by-step multi-session implementation checklists (put in [`docs/plans/`](plans/)), or per-release user notes (put in [`CHANGELOG.md`](../CHANGELOG.md)).
- **Maintenance rule** (see [`AGENTS.md`](../AGENTS.md)): Check off completed items in place, add `[ ]` items when diagnosis uncovers structural debt, refresh the scorecard at major milestones, and keep completed history concise so active work stays scannable.

---

## 1. Current Health Scorecard

| Dimension | Health | Core Strength | Remaining Gap / Next Focus |
| --- | --- | --- | --- |
| **Workspace & Repo Hygiene** | **A** | Anchored `.gitignore`, unified `ref/<board>/` schematics/datasheets, offline `.cache/psb-deps`, clean worktree support, residual local clutter removed | Keep build trees inside `build/` and `host/build/<preset>` |
| **Codebase Organization** | **A** | Clean Zephyr board/driver/lib layout; `host/{libs,services,apps}` + `tools/` split with dynamic MinGW sysroot & `linux-service-only` preset; shared `reg_map.h` / `reg_ids.h` / `vc_regs.def`; `docs/adr/` + `docs/guide/` | Maintain clear `host/` vs `tools/` boundaries as new transports land |
| **Firmware Architecture** | **A** | Static build-time composition, $O(\log N)$ ROM-sorted `reg_describe()`, single-source `CH_CAP_*`, decoupled `lib/env_monitor/` + sensor-agnostic `lib/sys_status/`, hardened UART IRQ preemption, timer staggering (`0` errors / 10k+ frames on `jw_lvb`), dedicated `ads1232_wq` + per-bit `irq_lock` (`0/60` glitches, `92 ms` cal sample) | Live `I2C3` BME280 hot-plug/spark commissioning on `jw_hvb@B`; COBS+nanopb adapter; NVS schema versioning |
| **Host & Service Architecture** | **A** | `host/{libs,services,apps}` layout with `BUILD_APPS`/`linux-service-only`, decomposed `psb_service_core` (`service_topology`, `service_audit`, `service_commands`, `service_runtime`), non-blocking SSE relay + shared `GrpcClient`, strict `jsoncpp`, symmetric Protocol `v3.0–v3.4` compatibility, atomic `readChannelInfo()` | `psb_demo_gui` (Qt6) Protocol v3.4 `EXT_ENV_*` UI parity; COBS+nanopb host transport |
| **Test & CI Infrastructure** | **A−** | Two-speed `./check.sh` (`< 2 s` quick / `~20 s` full): `controller_split.sh` + `7/7` CTest (`369` cases / `2,371` assertions, isolated `mkdtemp`) + `15/15` Twister `native_sim` (`301` tests) + `jw_hvb@A`/`@B`/`jw_lvb` builds + L0–L3 rig docs | Optional `.github/workflows/` CI pipeline if external collaborators join |
| **Agent & Spec Workflow** | **A** | `codebase-memory-mcp` full C/C++ indexing, `AGENTS.md` + `host/AGENTS.md`, `PreToolUse` NVS/west/port hooks, `hw-bench-verify` & `diagnose` skills, parallel `Workspace: "share"` worktrees | Keep living guides & roadmap synced as Phase 3 tracks land |

```mermaid
flowchart LR
    subgraph FW["Embedded Firmware (Zephyr v3.7.2, Protocol v3.4)"]
        DRV["Chip Drivers & Channel Providers<br/>(ads1232, ad5541, hvb/lvb_vc_channel)"] --> VCRT["Domain Runtime<br/>(vc_runtime / vc_controller)"]
        SYS["lib/sys_status & lib/env_monitor<br/>(DT aliases, deferred-init, NVS hook)"] <--> RCAT
        VCRT <--> RCAT["Register Catalog<br/>(ROM-sorted O(log N) bsearch)"]
        RCAT <--> MBAD["Modbus RTU / Shell Adapters"]
    end

    subgraph HOST["Host & Service Stack (host/{libs,services,apps} + tools/)"]
        MBCORE["host/libs/psb_modbus_core<br/>(Shared reg_map.h + reg_schema.h, v3.0-v3.4)"]
        SVCCORE["host/libs/psb_service_core<br/>(runtime, topology, audit, commands)"]
        GRPC["host/services/psb_svc + psb_service_grpc<br/>(Unix Socket, GetEvents + EventRing CV)"]
        GW["host/services/psb_gateway<br/>(Shared GrpcClient, Async SSE Relay, jsoncpp)"]
        CLI["host/apps/psb_demo_app & psb_factory_tool"]
    end

    MBAD <==>|"RS-485 RTU"| MBCORE
    MBCORE --> CLI
    MBCORE --> SVCCORE
    SVCCORE --> GRPC
    GRPC <-->|"Shared persistent gRPC"| GW
```

---

## 2. Active Backlog (Prioritized)

### Phase 3A — Repository Structure & Build Hygiene *(Completed 2026-12-02)*
- [x] **Restructure C++17 host codebase into `host/{libs,services,apps}` + `tools/`**:
  - Moved C++17 shared libraries (`libs/psb_modbus_core`, `libs/psb_service_core`, `libs/psb_service_grpc`), production daemons/CLI (`services/psb_svc`, `services/psb_gateway`, `services/psbctl`), interactive/factory apps (`apps/psb_demo_app`, `apps/psb_factory_tool`, `apps/shared_qml`), CMake presets, packaging scripts (`deploy_*.sh`), and `host/AGENTS.md` into top-level `host/`; kept 7-stage factory scripts (`factory/`) and `psb_web_demo/` under `tools/`; added `BUILD_APPS` option and lean `linux-service-only` preset for headless edge SBC builds.
- [x] **Remove hardcoded MinGW sysroot path in `host/CMakeLists.txt` & `host/cmake/toolchain-mingw64.cmake`**: derive the MinGW sysroot and library/header paths dynamically via `${CMAKE_CXX_COMPILER} -print-file-name=...` / `find_library` / `find_file` with explicit error diagnostics instead of hardcoding Debian's `/usr/x86_64-w64-mingw32`.
- [x] **Clean residual local workspace clutter**: removed obsolete local `tools/build/`, `tools/build-service/`, `tools/bin/`, `tools/deploy/`, IDE dot-dirs, and unused `.claude/` / `.codex/` dot-folders.

### Phase 3B — Hardware Commissioning, Factory Calibration & Release Sync
- [x] **Flash `jw_hvb@A` to v3.4 & run HIL verification alongside `jw_lvb`**: flashed bench `jw_hvb@A` (`Slave ID 3`, sector-erase preserving NVS 100% bit-for-bit), verified Protocol v3.4 (`BOARD_HW_REVISION=0`, `SYS_CAP_ENV_SENSOR=1` live SHT31, `SYS_CAP_EXT_ENV_SENSOR=0`), `board_test.sh` (`29/29 PASS` using new `host/bin/psb_demo_cli`), `stress_test.py --mode ci` (`0` errors across `8,344` reads, `178 Hz` burst), and `200/200` interleaved dual-board reads alongside `jw_lvb` (`Slave ID 1`). *(Bench `jw_hvb@A` CH1 physical ADC hardware fault remains open on that unit and truthfully reports `0x0040 Meas Stale`; sector-erase reflash with `e5947bc` when back on bench for the `ads1232_wq` fix.)*
- [x] **Bring up `jw_hvb@B` (`1v1_rev_b`), fix `ads1232` `k_sys_work_q` deadlock/`t_UP` glitch, & complete factory self-calibration**: flashed `jw_hvb@B` (`Slave ID 1`, Protocol `3.4`, `BOARD_HW_REVISION=1`), verified `board_test.sh` (`29/29 PASS`) & CI stress (`0/8,512`), moved `ads1232` onto dedicated `ads1232_wq` + per-bit `irq_lock` (`CH_CAL_SAMPLE_CMD` latency `1,030 ms → 92.2 ms`, `0/60` glitches, `e5947bc`), hardened HV factory tools with stepped ramp-down & reporting (`fc5ef00`), completed 13-point DAC sweep (`R² = 1.000000`) + 5-point self-cal (`CH0` `0.08 V` / `CH1` `0.05 V` max residual, NVS reboot & Normal-mode verified), and deployed `psb_demo_tui` release package to `jw-muon-testbench` (`/dev/ttyUSB2`).
- [ ] **Official `jw_hvb` instrumental calibration (`HDM3065-2000V-50A` + HV `1 GΩ`)** *(deferred — tracked in [`docs/plans/2026-12-08-jw-hvb-instrumental-calibration.md`](plans/2026-12-08-jw-hvb-instrumental-calibration.md))*: build `tools/factory/07_instrumental_cal/jw_hvb_cal.py` implementing the exact 2-step voltage calibration (`HI → TP4, LO → GND1` for `meas-v` → disconnect `10 MΩ` DMM → unloaded `out` fit) + low-side `1 GΩ` / `100 µA` DCI current verification pass, and calibrate `jw_hvb@B` & `jw_hvb@A` to traceable absolute accuracy.
- [ ] **Live `jw_hvb@B` + BME280 `I2C3` commissioning**: unplugged `I2C3` boot & `EXT_ENV_POLL_INTERVAL` controls verified; once `jw_bme280_breakout_v2` is plugged into `J7`, complete the remaining Section 5 checklist in [`docs/guide/bme280-micromegas-integration-guide.md`](guide/bme280-micromegas-integration-guide.md) (hot-plug `zephyr,deferred-init`, forced-mode readings, and `900 V` spark resilience).
- [ ] **Cut Protocol v3.4 release & sync remote**: update [`CHANGELOG.md`](../CHANGELOG.md), tag `firmware-v0.93.0` + updated host/service tags (`psb_demo_tui`, `psb_demo_cli`, `psb-svc`, etc. per [ADR 005](adr/005-version-management-and-board-identity.md)), push `main`, and redeploy v3.4 `psb-svc` + `psb-gateway` to the edge SBC.

### Phase 3C — Next-Gen Architecture & Deferred Features
- [ ] **COBS + nanopb next-gen transport** *(unblocked by `reg_ids.h` + $O(\log N)$ `reg_describe()`; active plans tracked in `docs/plans/`)*:
  - Firmware adapter: [`docs/plans/2026-07-26-cobs-nanopb-firmware-adapter-plan.md`](plans/2026-07-26-cobs-nanopb-firmware-adapter-plan.md)
  - Host tooling: [`docs/plans/2026-07-26-cobs-nanopb-host-tooling-plan.md`](plans/2026-07-26-cobs-nanopb-host-tooling-plan.md)
- [ ] **Qt6 GUI (`psb_demo_gui`) Protocol v3.4 parity**: surface `EXT_ENV_*` telemetry/status and `EXT_ENV_POLL_INTERVAL` controls in `host/apps/psb_demo_app/gui/` matching CLI/TUI/gateway.
- [ ] **On-device NVS config/calibration schema versioning**: implement persisted NVS schema migration & provisioning lifecycle states (deferred in [ADR 005 §8](adr/005-version-management-and-board-identity.md#L232-L240)).
- [ ] *(Optional — when collaborators join)* **Automated cloud CI (`.github/workflows/`)**: mirror `./check.sh` on GitHub Actions alongside the fast local gate.

---

## 3. Completed Milestones (Summary)

### Phase 0 — Workspace Hygiene, `.gitignore` & Agent Setup *(Completed 2026-12-01)*
- [x] Anchored `.gitignore` (`/build/`, `/build-*`, `/twister-out*`, `/uploads/`, removed unanchored `*.html`), tracked `docs/guide/build-tools.md`, reclaimed ~1.8 GB of stale build/twister/deploy clutter, and unified schematics & datasheets under `ref/<board>/`.
- [x] Re-indexed `codebase-memory-mcp` with `mode="full"`, wired CTest across all Catch2 suites, synced `CONTEXT.md` ↔ `UBIQUITOUS_LANGUAGE.md`, and pruned non-C/C++ skills.

### Phase 1 — Production Service Hardening & Local Verification Gate *(Completed 2026-12-01)*
- [x] Hardened `psb-gateway` & `psb-svc` (`EventRing` CV wakeup, unary `GetEvents`, shared persistent `GrpcClient`, non-blocking Drogon `GatewayEventRelay`, strict `jsoncpp`, and `psb_daemon_lifecycle_tests` verified L3 on `x86_64` IPC & `aarch64` edge SBC).
- [x] Added two-speed `./check.sh`, consolidated `vc_channel_stub.c` & `tests/voltage_control/shell/`, retired dead Protocol-v2 tests, documented L0–L3 test rig (`tests/README.md`, `tests/bench.example.md`), and reorganized `docs/` into `adr/`, `guide/`, `architecture/`, `plans/`, and `archive/`.

### Phase 2 — Firmware Scalability, Protocol v3.4 & Hardware Reliability *(Completed 2026-12-02)*
- [x] **Portable `reg_ids.h` + $O(\log N)$ ROM-sorted `reg_describe()`** (`STRUCT_SECTION_ITERABLE_NAMED` + `ITERABLE_SECTION_ROM`, zero RAM overhead) and **single-source `CH_CAP_*` gates** in `include/reg_store/vc_regs.def`.
- [x] **Decomposed `service_runtime.cpp`** (`1,401 → 592 LOC`) into `service_topology`, `service_audit`, `service_commands`, and `service_runtime` + 3 new Catch2 suites.
- [x] **Offline CMake deps cache** (`host/cmake/deps_cache.cmake` + `.cache/psb-deps`), worktree-safe `check.sh`, per-process `mkdtemp` CTest isolation, serial-port occupancy guard hook, and **`native_posix` → `native_sim`** Twister migration.
- [x] **Protocol v3.4 external env monitor & `sys_status` refactor**: standalone `lib/env_monitor/` (`REG_MODULE_ENV_MONITOR = 4`, `zephyr,deferred-init`, `i2c_recover_bus()`, NVS `VC_SYS_PARAM_HOOK_DEFINE`), build-time-configurable & sensor-agnostic `lib/sys_status/`, `jw_hvb@A`/`@B` revisions, symmetric `v3.0–v3.4` host compatibility, and full host/service/gateway/CLI/TUI vertical slice (`369` Catch2 cases + `300` Twister tests).
- [x] **Bench reliability fixes**: implemented capability-aware `MEASUREMENT_STALE` (`0x0040`), `ads1232` async timeout + `~PWDN` recovery, eliminated `jw_lvb` 30 ms `SysTick` `USART1` `ORE` drops (`1.75% → 0.00%` over 10k+ live frames via timer phase staggering + NVIC/workqueue priorities), hardened `jw_hvb` `USART6` IRQ/workqueue priorities symmetrically, and made `readChannelInfo()` atomic.
