# Jianwei Power Supply System — Living Engineering Roadmap

**Last Updated:** 2026-12-18<br>
**Baseline:** `hvb_firmware.git` `main` @ `dc0c2ab` (Protocol **v4.0**, Zephyr v3.7.2 T2 west workspace)

## Role in Workflow

`docs/ENGINEERING_ROADMAP.md` is the repository's **living engineering control tower** — the single source of truth answering *"how healthy is the system right now?"* and *"what should we work on next?"*:

- **What belongs here**: Current health scorecard, prioritized cross-cutting backlog (structural debt, scalability, next-gen features, hardware commissioning), and concise links to tactical execution plans.
- **What does NOT belong here**: Behavioral/wire specs (put in [`docs/guide/`](guide/README.md)), enduring architectural contracts (put in [`docs/adr/`](adr/)), step-by-step multi-session implementation checklists (put in [`docs/plans/`](plans/)), or per-release user notes (put in [`CHANGELOG.md`](../CHANGELOG.md)).
- **Maintenance rule** (see [`AGENTS.md`](../AGENTS.md)): Check off completed items in place, add `[ ]` items when diagnosis uncovers structural debt, refresh the scorecard at major milestones, and keep completed history concise so active work stays scannable.

---

## 1. Current Health Scorecard

| Dimension | Health | Core Strength | Remaining Gap / Next Focus |
| --- | --- | --- | --- |
| **Workspace & Repo Hygiene** | **A** | Anchored `.gitignore`, unified `ref/<board>/` schematics/datasheets, offline `.cache/psb-deps`, clean worktree support, unified `host/package_release.sh` bundle packaging | Keep build trees inside `build/` and `host/build/<preset>` |
| **Codebase Organization** | **A** | Clean Zephyr board/driver/lib layout; Four-Tier `host/{libs,factory,desktop,services,web}` + `tools/` split with `find_package(Psb)` SDK export, `linux-service-only` & `linux-desktop` presets, and `controller_split.sh` host boundary guards ([ADR 010](adr/010-four-tier-host-architecture-and-sdk.md)); shared `reg_map.h` / `reg_ids.h` / `vc_regs.def` | Maintain Four-Tier & `host/` vs `tools/` boundaries as new transports land |
| **Firmware Architecture** | **A** | Static build-time composition, $O(\log N)$ ROM-sorted `reg_describe()`, single-source `CH_CAP_*`, decoupled `lib/env_monitor/` + sensor-agnostic `lib/sys_status/`, hardened UART IRQ preemption, timer staggering (`0` errors / 10k+ frames on `jw_lvb`), dedicated `ads1232_wq` + per-bit `irq_lock` (`0/60` glitches, `92 ms` cal sample) | Live `I2C3` BME280 hot-plug/spark commissioning on `jw_hvb@B`; COBS+nanopb adapter; NVS schema versioning |
| **Host & Service Architecture** | **A** | Four-Tier C++17 SDK (`Psb::Core`, `Psb::Store`, `Psb::Calibration`, `Psb::UiApi`), factory `psb-cal` (`FTXUI` + `PDF-Writer` single-page A4 PDF + cross-platform `HDM3065` LAN/USBTMC/VISA/WinUSB) & `psb-factory` (`cli` / `repl`), zero-port `psb-desktop` (`WebKit2GTK-4.1` / `WebView2`) + `psb-tui`, HTTP-free `psb-svc` + stateless `psb-gateway` + `psbctl`, shared `host/web/` React UI; retired `psb_factory_tui`/`psb_demo_cli`/`psb_demo_tui` aliases | COBS+nanopb host transport inside `Psb::Core` |
| **Test & CI Infrastructure** | **A** | Two-speed `./check.sh`: `controller_split.sh` (firmware + Four-Tier host boundaries + retired alias guard) + Web TS tests + `13/13` CTests (including `psb_sdk_consumer_test`, `psb_cal_tests`, `psb_desktop_self_test`, isolated `mkdtemp`) + `15/15` Twister `native_sim` (`301` tests, `0` skipped) + `jw_hvb@A`/`@B`/`jw_lvb` builds + L0–L3 rig docs | Optional `.github/workflows/` CI pipeline if external collaborators join |
| **Agent & Spec Workflow** | **A** | `codebase-memory-mcp` full C/C++ indexing, `AGENTS.md` + `host/AGENTS.md`, `PreToolUse` NVS/west/port hooks, `hw-bench-verify` & `diagnose` skills, parallel `Workspace: "share"` worktrees | Keep living guides & roadmap synced as Phase 3 tracks land |

```mermaid
flowchart LR
    subgraph FW["Embedded Firmware (Zephyr v3.7.2, Protocol v4.0)"]
        DRV["Chip Drivers & Channel Providers<br/>(ads1232, ad5541, hvb/lvb_vc_channel)"] --> VCRT["Domain Runtime<br/>(vc_runtime / vc_controller)"]
        SYS["lib/sys_status & lib/env_monitor<br/>(DT aliases, deferred-init, NVS hook)"] <--> RCAT
        VCRT <--> RCAT["Register Catalog<br/>(ROM-sorted O(log N) bsearch)"]
        RCAT <--> MBAD["Modbus RTU / Shell Adapters"]
    end

    subgraph HOST["Four-Tier Host Stack (host/{libs,factory,desktop,services,web} + tools/)"]
        T0["Tier 0 SDK (host/libs/)<br/>Psb::Core, Psb::Store, Psb::Calibration, Psb::UiApi"]
        T1["Tier 1 Factory (host/factory/)<br/>psb-cal (wizard + PDF) + psb-factory (cli / repl)"]
        T2["Tier 2 Desktop (host/desktop/)<br/>psb-desktop (WebView) + psb-tui"]
        T3["Tier 3 Services (host/services/)<br/>psb-svc (gRPC) <-> psb-gateway (HTTP/SSE) + psbctl"]
        WEB["host/web/ (Shared React 19 UI)"]
    end

    MBAD <==>|"RS-485 RTU"| T0
    T0 --> T1
    T0 --> T2
    T0 --> T3
    WEB --> T2
    WEB --> T3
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
- [ ] **Official `jw_hvb` instrumental calibration (`HDM3065-2000V-50A`)** *(in progress — tracked in [`docs/plans/2026-12-08-jw-hvb-instrumental-calibration.md`](plans/2026-12-08-jw-hvb-instrumental-calibration.md))*: built & unit-tested `tools/factory/07_instrumental_cal/jw_hvb_cal.py` (SCPI TCP/USB-TMC/manual 2-step `HI → TP4, LO → GND1` `meas-v` → disconnect `25.12 MΩ` DMM → unloaded `out` + `i_cal_b`), and calibrated `jw_hvb@B` (`CH0` `0.166 V` / `0.092 V` resid, `CH1` `0.161 V` / `0.061 V` resid, 18/18 NVS registers reboot-verified, 10/10 Normal-mode `1 GΩ`/`2 GΩ` current verification PASS). Remaining: sector-erase reflash & calibrate `jw_hvb@A` `CH0` when back on the bench.
- [x] **Production calibration wizard (`psb-cal`), unified `psb-*` naming & 3-doc calibration suite** *(Completed 2026-12-17 — archived in [`docs/archive/plans/2026-12-17-psb-cal-factory-suite-plan.md`](archive/plans/2026-12-17-psb-cal-factory-suite-plan.md) & fixture spec [`ref/jw_hvb/cal_fixture_design.md`](../ref/jw_hvb/cal_fixture_design.md))*: implemented Tier 1 C++17/FTXUI `psb-cal` / `psb-cal.exe` (`jw_hvb` + `jw_lvb` instrumental & self-cal modes, cross-platform `HDM3065` LAN/USBTMC/VISA/WinUSB/Serial DMM support, `JW_HVB_CAL_FIXTURE` prompts, closed-loop reboot + NVS + load self-test, PASS/FAIL verdict, single-page A4 `PDF-Writer` certificates with bundled SIL OFL `NotoSansSC` fonts, `batch_ledger.csv`), retired legacy `psb_factory_tui`/`psb_demo_cli`/`psb_demo_tui` aliases, and split `calibration-guide.md` into `psb-cal-guide`, `calibration-theory`, and `psb-factory-reference` (EN + ZH).
- [ ] **Live `jw_hvb@B` + BME280 `I2C3` commissioning**: unplugged `I2C3` boot & `EXT_ENV_POLL_INTERVAL` controls verified; once `jw_bme280_breakout_v2` is plugged into `J7`, complete the remaining Section 5 checklist in [`docs/guide/bme280-micromegas-integration-guide.md`](guide/bme280-micromegas-integration-guide.md) (hot-plug `zephyr,deferred-init`, forced-mode readings, and `900 V` spark resilience).
- [x] **Normal-mode 24-bit `RAW_ADC_*` telemetry & `tools/analysis/` drift analysis suite** *(Completed 2026-12-18)*: exposed read-only FC04 `CH_RAW_ADC_VOLTAGE`/`CH_RAW_ADC_CURRENT` (offsets `12–15`) across all operating modes (gated by `CH_CAP_*_MEASUREMENT`), added single-transaction 16-word polling with legacy fallback in `Psb::Core`, migrated `Psb::Store` SQLite (`raw_adc_v`/`raw_adc_i` + `channel_cal_configs`), and built `tools/analysis/` (`drift_analysis`, 11 scientific figures, standalone HTML/MD/JSON, 13 unit/integration tests). Verified live on `jw_hvb@B` via 18 h baseline + 2.4 h CH0/CH1 `1 GΩ`/`2 GΩ` load-swap (`dither > 12 LSB`, `0.24 mV`/`1.49 pA` LSB): cleared `jw_hvb@B` CH0 of the `+556/+614 ppm` startup relaxation (100% traced to the `1 GΩ` `RI80` load resistor), measured symmetric `-31 to -32 ppm/°C` board-temp HV drift (`dV/V`), confirmed zero dry-air water-vapor effect (`RH 24–47%`, `p > 0.14–0.98`), and ruled out offline current T/RH software compensation (`OOS R² < 0`).
- [x] **Protocol v4.0 firmware-native 32-bit precision & host hotfix removal** *(Completed 2026-12-18)*: widened Modbus `CH_BLOCK_SIZE` `40 → 64` (`EXT_BLOCK_BASE = 1064`), added `SYS_VOLTAGE_UNIT_EXP` (input `21`, default `-3` = `1 mV/LSB`), set `SYS_CURRENT_UNIT_EXP` to `-12` (`1 pA/LSB`) on `jw_hvb` and `-6` (`1 µA/LSB`) on `jw_lvb`, promoted voltage/current/ramp/threshold/derate registers and calibration `[K_HI, K_LO, B_HI, B_LO, K_EXP]` triples (9-digit `uint32_t` mantissa `1..999,999,999`) to native 32-bit `HI/LO` with `FC16` support, added `vc_storage_settings.c` `'VC'` envelope header (`VC_SETTINGS_SCHEMA_VERSION = 1`), completely removed the temporary host-side `RAW_ADC_*` float-reconstruction hotfix across `Psb::Core`/`Store`/`Calibration`/`UiApi`/`gateway`/`web`, and deployed live to `jw_hvb@B` (`/dev/ttyACM2`) with per-channel `R26 = 199.9 kΩ` (`i_cal_k = 149086155`) / `R64 = 202.9 kΩ` (`i_cal_k = 146881825`) NVS calibration verified across soft reboot, `psb-svc`, `psb-gateway`, SQLite, and InfluxDB.
- [ ] **Extreme-condition environmental & hardware follow-ups (`jw_hvb@B`)**:
  - [x] **10 s `R26` vs. `R64` ohmmeter check (powered off) — ROOT CAUSE CONFIRMED (2026-12-18)**: `R26` (`CH0`) = **`199.9 kΩ`** (`-0.05%` vs. `200.0 kΩ`, within `0.1%` thin-film spec), whereas `R64` (`CH1`) = **`202.9 kΩ`** (`+1.45%` vs. `200.0 kΩ`, **14.5× outside `0.1%` spec**; `R64 / R26 = 1.01501` = **`+1.501%`**). Directly accounts for `74%` of the `+2.02%` true sense-gain offset (`+2.05%` on `1 GΩ`, `-1.94%` / `+1.98%` inverse on `2 GΩ`; remaining `+0.51%` is either `~25 nA`/`40 MΩ` in-circuit `D2`/`U21` parallel shunting at ohmmeter `V_test` or `U21` active-chain residual) AND explains the **`+28.5 ± 4.5 ppm/°C`** (`+32.0 ppm/°C` vs. `dT_brd`) excess `CH1` `dG/G` TCR as a wrong-reel/substituted general-purpose thick-film resistor (`±100–200 ppm/°C`) in place of schematic `PTFR1206B200KN9` / `TNPW1206200KBEEN` (`0.1%`, `10–25 ppm/°C`).
  - [ ] **Rework `R64` on `jw_hvb@B` & add PCBA shunt IQC gate**: desolder `R64` (measure out-of-circuit to separate true `R64` vs. in-circuit `D2`/`U21` shunting), replace with a pre-measured `200.0 kΩ ± 0.1%` (`≤ 25 ppm/°C`) thin-film 1206 resistor (`PTFR1206B200KN9` / `TNPW1206200KBEEN`), re-verify `i_cal_b` & `1 GΩ`/`2 GΩ` ratio, and enforce powered-off `R26`/`R64` ohmmeter screening (`≤ 200.2 kΩ`) before `psb-cal` (`±7%` `RI80` verify-only cannot catch `1–2%` wrong-reel shunts).
  - **Environmental chamber decoupling test (`15/25/35/45 °C × 30%/60%/80% RH`)**: keep low-TCR external load outside chamber + add open-circuit zero channel to characterize **(a) `60–85% RH` FR4 surface leakage cliff** and **(b) `5–15 µA` ($V_{R26}=1\text{–}3\text{ V}$) `D1 UDD32C03L01` TVS reverse thermal leakage** (no current software T/RH compensation needed in dry lab conditions).
  - **Env sensor tie-breaker & `SHT31` dropout audit**: resolve the `~7 %RH` additive offset between suspended `BME280` and on-board `SHT31` (`75.3% RH` saturated NaCl / calibrated hygrometer; cross-check Zephyr `dig_H4`/`dig_H5` sign-extension below), and investigate periodic (`~735–1092 s`) `SHT31` I2C1 sentinel dropouts in `lib/sys_status/sys_status.c`.
  - *(Optional next-stage precision upgrades)*: verify `DW-P202` vs. `R16/R17` divider TCR with external `HDM3065` before enabling opt-in bounded slow integral `V_out` trim (`±20 mV` deadband, `±2 V` clamp), firmware 10-sample boxcar averaging, and `ADS1232` on-chip `TEMP` MUX (`PE7/PI14`).
- [x] **Cut Protocol v3.4 & Four-Tier host v1.0.0 release**: updated [`CHANGELOG.md`](../CHANGELOG.md), tagged `firmware-v0.93.0` and Four-Tier host/service tags (`psb-desktop-v1.0.0`, `psb-tui-v1.0.0`, `psb-factory-v1.0.0`, `psb-svc-v1.0.0`, `psb-gateway-v1.0.0`, `psbctl-v1.0.0` per [ADR 005](adr/005-version-management-and-board-identity.md)), verified live on local `jw_lvb` (`/dev/ttyACM0`) and migrated `jw-muon-testbench` (`jw_hvb`) from `psb-monitor` to `psb-svc` + `psb-gateway`, and pushed `main` + tags. *(Edge SBC `aarch64` redeploy remains optional when back on SBC bench.)*

### Phase 3C — Next-Gen Architecture & Deferred Features
- [ ] **COBS + nanopb next-gen transport** *(unblocked by `reg_ids.h` + $O(\log N)$ `reg_describe()`; active plans tracked in `docs/plans/`)*:
  - Firmware adapter: [`docs/plans/2026-07-26-cobs-nanopb-firmware-adapter-plan.md`](plans/2026-07-26-cobs-nanopb-firmware-adapter-plan.md)
  - Host tooling: [`docs/plans/2026-07-26-cobs-nanopb-host-tooling-plan.md`](plans/2026-07-26-cobs-nanopb-host-tooling-plan.md)
- [ ] **On-device NVS config/calibration schema versioning**: `'VC'` envelope header (`VC_SETTINGS_SCHEMA_VERSION = 1`) added in Protocol v4.0 to reject stale/mismatched sizes cleanly; multi-version in-place NVS migration & provisioning lifecycle states remain deferred ([ADR 005 §8](adr/005-version-management-and-board-identity.md#L232-L240)).
- [ ] *(Optional — when collaborators join)* **Automated cloud CI (`.github/workflows/`)**: mirror `./check.sh` on GitHub Actions alongside the fast local gate.
- [ ] **BME280 humidity compensation edge cases** *(deferred, low priority)*. The Zephyr v3.7.2 [driver](https://github.com/zephyrproject-rtos/zephyr/blob/v3.7.2/drivers/sensor/bosch/bme280/bme280.c) applies runtime compensation but omits sign extension for signed 12-bit `dig_H4` and `dig_H5` and the zero clamp before unsigned humidity conversion. Impact on deployed sensors is unconfirmed. Revisit against [Bosch SensorAPI](https://github.com/boschsensortec/BME280_SensorAPI/blob/master/bme280.c) if anomalous humidity readings appear or during a Zephyr upgrade.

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

### Phase 3D — Four-Tier Host Architecture & SDK Unification *(Completed 2026-12-10)*
- [x] **Four-Tier C++17 Host Architecture ([ADR 010](adr/010-four-tier-host-architecture-and-sdk.md))**: consolidated `psb_modbus_core` + `psb_service_core` into **Tier 0** (`Psb::Core`, `Psb::Store`, `Psb::Calibration`, `Psb::UiApi`) with `find_package(Psb)` SDK install/export (`BUILD_SDK_INSTALL`, `psb_sdk_consumer_test`), **Tier 1** (`psb-factory` + `psb_demo_cli`/`psb_factory_tui` compat aliases), **Tier 2** (`psb-desktop` zero-port `WebKit2GTK-4.1`/`WebView2` `IPsbWebViewShell` + dual-stage HV close guard, plus SQLite-free `psb-tui`), and **Tier 3** (HTTP-free `psb-svc` + stateless `psb-gateway` with gRPC subchannel pool + `psbctl`), sharing `host/web/` React 19 UI (including Protocol v3.4 `SHT31`/`BME280` env & `EXT_ENV` controls).
- [x] **Retire legacy host prototypes & enforce architectural guardrails**: removed `psb-monitor`, `tools/psb_web_demo`, and Qt6 GUIs (`host/apps/`), added Four-Tier boundary assertions to `tests/architecture/controller_split.sh`, unified Linux/Windows archive creation in `host/package_release.sh`, and updated living specs (`host/AGENTS.md`, `docs/guide/psb-monitor-guide.md`, `tools/factory/`).
