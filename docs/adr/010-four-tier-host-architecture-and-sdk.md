# ADR 010: Four-Tier Host Architecture, Native WebView Shell, and Tier 0 SDK

Date: 2026-12-10  
Status: Accepted (Implemented)

## Purpose

Prior to this decision, the C++17 host codebase had grown into fragmented
packages with overlapping responsibilities:

- `host/libs/psb_modbus_core/` and `host/libs/psb_service_core/` split closely
  coupled hardware/topology types from `ServiceRuntime`, while exposing raw
  single-mutex polling loops alongside `BoardRuntime`.
- `host/services/psb_monitor/` embedded its own SQLite WAL store, InfluxDB sink,
  HTTP/SSE server (`Drogon`), and Vite/React frontend (`host/services/psb_monitor/web/`)
  independently of `psb-svc` and `psb-gateway`.
- `host/apps/` contained duplicated Qt6 QML GUIs (`psb_demo_gui`,
  `psb_factory_gui`, `shared_qml/`) that drifted behind Protocol v3.4 (`EXT_ENV_*`)
  and complicated MinGW static cross-builds, alongside separate `psb_demo_cli` and
  `psb_factory_tui` executables.
- `tools/psb_web_demo/` duplicated read-only browser monitoring in Node.js.

This ADR defines the consolidated **Four-Tier Host Architecture**, records the
Stage 2/3 `P1 > P2 > P3` technical stack decisions for Tier 2 desktop UI and
Tier 3 IPC, and establishes the boundary invariants enforced by
`tests/architecture/controller_split.sh`.

This ADR extends [ADR 006](006-psb-serial-bus-session-split-and-topology.md),
[ADR 007](007-psb-svc-service-layer-architecture.md),
[ADR 008](008-muon-domain-integration-and-gateway-boundary.md), and
[ADR 009](009-gateway-auth-and-write-ownership-lease.md).

---

## Decisions

### 1. Four-Tier Host Layout (`host/`)

```text
Tier 0  host/libs/         Psb::Sdk (zero 3rd-party deps), Psb::Core,
                           Psb::Store (+ Psb::StoreOpenMetrics),
                           Psb::Calibration, Psb::UiApi (+ Psb::UiInProcess),
                           Psb::ServiceGrpcClient / Psb::ServiceGrpc
                           CMake SDK export: find_package(Psb 2.0 COMPONENTS Sdk Core Store)

Tier 1  host/factory/      psb-calib (guided FTXUI wizard + single-page A4 PDF)
                           psb-factory (CLI + calibration REPL)
                           [SOLE tier permitted to link Psb::Calibration]

Tier 2  host/desktop/      psb-desktop (zero-port native WebView: WebKit2GTK / WebView2)
                           psb-tui (standalone FTXUI monitor & topology wizard)

Tier 3  host/services/     psb-svc (HTTP-free daemon, UDS + optional TLS/mTLS TCP gRPC)
                           psb-gateway (stateless Drogon HTTP/SSE adapter over gRPC)
                           psbctl (Unix-socket & TLS/TCP gRPC operator CLI)
```

Shared frontend sources live once under `host/web/` (React + Vite + uPlot) and
are compiled into gzip-compressed C++ assets (`host/libs/psb_ui_api/embedded_assets.h`
via `host/web/pack_assets.py`), consumed identically by both `psb-desktop` (Tier 2)
and `psb-gateway` (Tier 3).

### 2. Tier 0 SDK Composition and `find_package(Psb 2.0)`

- **`Psb::Sdk`** (`host/libs/psb_core/`, target `psb_sdk`, exported via `PsbSdkTargets.cmake`):
  - Pure C++17 STL (`Threads::Threads`, `POSITION_INDEPENDENT_CODE ON`), **zero third-party dependencies** (no `ModbusLib`, no `toml++`, no `SQLite3`, no background threads).
  - Exports clean namespaced `<psb/...>` headers (`INSTALL_INTERFACE` omits `<prefix>/include/psb` so flat `"types.h"` never collides with consumer headers):
    - `<psb/sdk_version.h>`, `<psb/error.h>`, `<psb/enums.h>`, `<psb/types_si.h>`, `<psb/psb_board.h>`, `<psb/psb.h>`.
    - `<psb/transport/modbus_transport.h>`: `IModbusTransport`, `CallbackModbusTransport`, `LockingModbusTransport`, `MemoryModbusTransport`.
    - Optional header-only `<psb/transport/libmodbus_transport.h>` (not included by `<psb/psb.h>`): `LibmodbusTransport` for `stephane/libmodbus` (`modbus_t*`) with macro-hygienic auto-include, `v3.0`/`v3.1` timeout ABI dispatch, and RAII save/restore of both `slaveId` (`>= 3.1.4`) and `response_timeout`.
  - Owns passive, zero-thread single-board SI handle **`psb::PsbBoard`** (`PsbBoard::fromModbus(transport, slaveId)`) plus low-level `PsbBoardSession` escape hatch (decoupled from `PsbSerialBus` and `ModbusLib`). Future CAN-FD support (`PsbBoard::fromCanFd(...)`) is planned as an additive `v2.1` minor addition once real firmware framing exists.
- **`Psb::Core`** (`host/libs/psb_core/`, target `psb_core`, exported via `PsbCoreTargets.cmake`):
  - Links `PUBLIC Psb::Sdk` and `PRIVATE` isolated `libpsb_bundled_modbuslib.a` (`MB_C_SUPPORT_DISABLE=ON`, hidden ELF visibility, `EXPORT_NAME detail_modbuslib`, `-fPIC`) + `toml++` — guaranteeing zero `-lmodbus` archive, header, or symbol collision with external `stephane/libmodbus`.
  - Owns `PsbSerialBus : public IModbusTransport`, `PsbModbusClient`, `scanBus(std::shared_ptr<IModbusTransport>, ...)`, `register_map.h`
    (consuming `../include/reg_store/reg_map.h`), `TopologyConfig` /
    `topology_rules`, `platform_paths`, `AppPreferences`, `BusScheduler`,
    `BoardRuntime` (including `BoardRuntime::fromTransport()`), `ServiceRuntime`, `ServiceConfig`, `EventRing`,
    `ServiceWriteGate`, `WriteOwnershipLease`, `OperatorAuthPolicy`, `sha256`,
    and `ServiceCommandAuditor`.
- **`Psb::Store` & `Psb::StoreOpenMetrics`** (`host/libs/psb_store/`, targets
  `psb_store`, `psb_store_openmetrics`, exported via `PsbStoreTargets.cmake`):
  - `TelemetryStore` (`telemetry_store.h`): SQLite WAL storage (`channel_samples`,
    `board_samples`, `channel_rollup_1m`, `service_events`), `:memory:` ephemeral
    support, Welford histograms (`queryHistogram`), ramp-exempt anomaly search
    (`searchEpisodes`), CSV export (`exportCsv`), online `VACUUM INTO` backups
    (`createSnapshotBackup`), history-preserving `renameBoard`, and watermark-safe
    retention pruning (`pruneOldData`).
  - `InfluxPushSink` (`influx_push_sink.h`): InfluxDB v2 Line Protocol push sink
    implemented over POSIX/Winsock sockets (strictly Drogon-free).
  - `StoreRuntimeAttachment` (`store_runtime_attachment.h`): `IRuntimeObserver`
    bridge with periodic retention pruning.
  - `formatOpenMetrics` (`openmetrics_format.h`): isolated in `Psb::StoreOpenMetrics`
    so `Psb::UiApi` and `Psb::ServiceGrpcClient` can format `/metrics` without
    linking `SQLite3`.
- **`Psb::Calibration`** (`host/libs/psb_calibration/`, target `psb_calibration`):
  - Owns `calibration_math.h` (`computeLinearFit`, `encodeAxisWithAutoExp`,
    `runCalibrationSweep`), `calibration_safety.h` (`CalibrationSessionGuard`,
    `safeRampDownDac`, `safeAllCalibrationChannels`, `unlockAndEnterCalibration`,
    `runFunctionalVerification`), `dmm_client.h` (cross-platform LAN/USBTMC/VISA/WinUSB/Serial SCPI DMM client), and `calibration_workflow.h` (guided instrumental/self-cal sweeps and closed-loop self-test, modularized across `calibration_workflow.cpp`, `calibration_workflow_sweeps.cpp`, and `calibration_workflow_selftest.cpp`).
  - Isolated from `Psb::Core`, `Psb::Store`, `Psb::UiApi`, Tier 2 (`host/desktop/`),
    and Tier 3 (`host/services/`).
- **`Psb::UiApi` & `Psb::UiInProcess`** (`host/libs/psb_ui_api/`, targets
  `psb_ui_api`, `psb_ui_in_process`):
  - Defines the backend abstraction `IPsbUiBackend` (`ui_backend.h`), HTTP/JSON
    router `PsbUiDispatcher` (`ui_dispatcher.h`), strict `jsoncpp` serializers
    (`ui_json.h`), and gzip asset decompression (`embedded_assets.h`,
    `asset_decompress.h`).
  - `Psb::UiInProcess` provides `InProcessUiBackend` (`in_process_ui_backend.h`)
    combining `ServiceRuntime`, `TelemetryStore`, and `InfluxPushSink` for
    standalone desktop execution without gRPC or HTTP listeners.
- **`Psb::ServiceGrpcClient` & `Psb::ServiceGrpc`** (`host/libs/psb_service_grpc/`):
  - `psb_service_grpc_client` links `Psb::Core`, `Psb::StoreOpenMetrics`, `gRPC::grpc++`,
    and `protobuf::libprotobuf` — intentionally free of `Psb::Store` / `SQLite3`
    so `psb-gateway` and `psbctl` remain stateless gRPC clients.
  - `psb_service_grpc` adds `GrpcServer` (`grpc_server.h`) and links `Psb::Store`
    exclusively for `psb-svc`.
- **CMake SDK Export (`BUILD_SDK_INSTALL=ON`, `PsbConfigVersion 2.0.0`)**:
  - Installs 3 opt-in target sets (`PsbSdkTargets.cmake`, `PsbCoreTargets.cmake`,
    `PsbStoreTargets.cmake` + `PsbConfig.cmake` from `host/cmake/PsbConfig.cmake.in`),
    `POSITION_INDEPENDENT_CODE ON` on all archives (including bundled `sqlite3_static`
    and `libpsb_bundled_modbuslib.a`), whitelisted public headers under
    `${CMAKE_INSTALL_INCLUDEDIR}/psb` (excluding `test_temp_dir.h`, `store_detail.h`,
    `sha256.h`, `app_preferences.h`), and shared firmware wire headers
    (`reg_store`, `env_monitor`, `dt-bindings`) under
    `${CMAKE_INSTALL_INCLUDEDIR}/psb/firmware`.
  - Verified on every native CTest run via `psb_sdk_consumer_test`
    (`host/tests/sdk_consumer/`): legacy `find_package(Psb CONFIG REQUIRED)`,
    forbidden-file checks (no `libmodbus.a`, no internal headers), a `SHARED` `.so`
    plugin linking `Psb::Sdk` + `-lmodbus` + local `"types.h"`, and a coexistence
    executable linking both `-lmodbus` and `Psb::Core` (`libpsb_bundled_modbuslib.a`).

### 3. Tier 1–3 Deliverables

- **Tier 1 (`psb-calib` & `psb-factory`, `host/factory/`)**:
  - `psb-calib` (`host/factory/psb_calib/`): guided FTXUI production calibration wizard (`wizard_app.cpp` + FTXUI-free `wizard_workers.cpp`), non-interactive `--headless` CLI engine (`headless_runner.cpp`, wrapped by thin Python stubs in `tools/factory/06_self_cal/` and `07_instrumental_cal/`), and single-page A4 `PDF-Writer` certificate exporter.
  - `psb-factory` (`host/factory/`): unified direct-Modbus CLI and calibration REPL executable (`cli` / `repl` subcommands) linking `Psb::Calibration`, `Psb::Core`, `CLI11`, and `daniele77/cli`.
  - Legacy compatibility aliases (`psb_demo_cli`, `psb_factory_tui`, `psb_demo_tui`, and the pre-rename `psb-cal` name) were retired in Host v2.0/v2.1 and are barred by `tests/architecture/controller_split.sh`.
- **Tier 2 (`psb-desktop` & `psb-tui`, `host/desktop/`)**:
  - `psb-desktop` runs `InProcessUiBackend` + `PsbUiDispatcher` behind the thin
    native `IPsbWebViewShell` (`psb_webview_shell.h`) with `--portable`
    (`<exeDir>/data`) and `--ephemeral` (`:memory:` + ephemeral WebView data)
    modes and zero listening network sockets.
  - `psb-tui` remains a lean FTXUI terminal dashboard and
    Topology/Group authoring tool linking `Psb::Core` + `FTXUI` + `CLI11` only.
- **Tier 3 (`psb-svc`, `psb-gateway`, `psbctl`, `host/services/`)**:
  - `psb-svc` owns serial buses, optional `TelemetryStore` + `InfluxPushSink`,
    command audit output (`psb-svc-audit` stdout + optional `--audit-log` JSONL),
    and `GrpcServer`. It has zero HTTP/Drogon dependencies.
  - `psb-gateway` hosts the Drogon HTTP/SSE server over `GrpcUiBackend`,
    `GatewayEventRelay` (`/api/events/stream` and `/api/live/stream`), and
    `PsbUiDispatcher`, with zero serial, Modbus, or SQLite dependencies.
  - `psbctl` targets either the local Unix socket (`--socket`) or a remote
    TLS/TCP `psb-svc` listener (`--target`, `--api-key`, `--tls`, `--tls-ca`).

---

## Stage 2 / Stage 3 Technical Stack Selection (`P1 > P2 > P3`)

### 1. Tier 3 IPC & Remote Service Transport

| Priority | Candidate | Status | Rationale |
| --- | --- | --- | --- |
| **P1 (Active)** | **gRPC C++ (`psb_service.proto`)** | Implemented | Versioned protobuf schema, server streaming (`SubscribeEvents`, `ExportCsv`, `ExportSqliteBackup`), dual Unix-socket + TLS/mTLS TCP listener in `GrpcServer`, and native alignment with the Muon control plane (ADR 008). |
| **P2 (Fallback)** | ZeroMQ / Cap'n Proto RPC | Vetted fallback | Rejected as primary due to manual schema/streaming/TLS framing boilerplate, though `Psb::Core` (`ServiceRuntime`) remains transport-independent if a brokerless bus is later needed. |
| **P3 (Rejected)** | Bespoke framing / HTTP-in-daemon | Rejected | Would violate `psb-svc` HTTP isolation (ADR 008) or duplicate schema/keepalive/auth tooling. |

**Stage 2 `SIGKILL` fault-test finding**: Default gRPC C++ global subchannel pool
and exponential reconnect backoff delayed client recovery well past interactive
thresholds when `psb-svc` was killed with `SIGKILL` and restarted on the same
Unix socket path. Configuring `GrpcClient::recreateChannelLocked()` with:

- `GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL = 1`
- `GRPC_ARG_INITIAL_RECONNECT_BACKOFF_MS = 50`
- `GRPC_ARG_MAX_RECONNECT_BACKOFF_MS = 150`
- `GRPC_ARG_DNS_MIN_TIME_BETWEEN_RESOLUTIONS_MS = 50`
- `resetChannelIfSameStub()` on `grpc::StatusCode::UNAVAILABLE` (with automatic
  one-shot retry in `callReadUnary()`)

reduced out-of-process `SIGKILL`-to-healthy recovery to **`~65 ms`** during
Stage 2 verification (continuously regression-tested under `< 250 ms` in
`host/libs/psb_service_grpc/tests/test_grpc_server.cpp` via
`test_grpc_daemon`).

### 2. Tier 2 Desktop GUI Shell

| Priority | Candidate | Status | Rationale |
| --- | --- | --- | --- |
| **P1 (Active)** | **Thin C++17 `IPsbWebViewShell` (`WebKit2GTK-4.1` / `ICoreWebView2`)** | Implemented | Renders the exact `host/web/` React/Vite/uPlot UI and `Psb::UiApi` dispatcher used by `psb-gateway` with zero open TCP/HTTP ports, native window close-guard hooks, and single-`.exe` MinGW static build (`WebView2LoaderStatic.cpp`). |
| **P2 (Fallback)** | **Dear ImGui + ImPlot** | Vetted fallback | Retained as documented fallback behind `IPsbWebViewShell` / `Psb::UiApi` if an air-gapped Linux/Windows target lacks WebKit2GTK-4.1 or Edge WebView2 runtime support. |
| **P3 (Retired)** | Qt6 QML (`psb_demo_gui` / `psb_factory_gui`) | Retired | Removed due to duplicate frontend maintenance drift, missing Protocol v3.4 (`EXT_ENV_*`) coverage, and heavy Windows static cross-compile footprint. |

---

## Key Architectural Invariants

1. **Priority-Preempting `BusScheduler` (`host/libs/psb_core/bus_scheduler.h`)**:
   - One worker thread per physical serial bus executes three strict priority
     queues: `Emergency` (`P0`) preempts `Command` (`P1`), which preempts `Poll`
     (`P2`).
   - `BoardRuntime::emergencyOutputOff()` submits on `BusTaskPriority::Emergency`,
     and steady-clock per-board scheduling + exponential backoff reconnect (`50 ms`
     floor, configurable initial/max backoff) replaces ad-hoc polling loops.
2. **Copy-on-Write (`COW`) `BoardSnapshot` (`host/libs/psb_core/board_runtime.h`)**:
   - `BoardRuntime` publishes immutable snapshots via
     `std::shared_ptr<const BoardSnapshot> m_snapshotPtr` (`mutateSnapshotLocked`),
     allowing `snapshotPtr()` / `ServiceRuntime::snapshot()` readers to proceed in
     `< 10 ms` even while `m_io->poll()` is blocked on slow RS-485 I/O.
3. **Drogon-Free `Psb::Store` (`host/libs/psb_store/`)**:
   - `InfluxPushSink` implements HTTP Line Protocol writes directly over
     POSIX/Winsock sockets so Tier 0 (`Psb::Store`), Tier 2 (`psb-desktop`), and
     `psb-svc` carry zero Drogon/Trantor/JsonCpp dependencies.
4. **Lease-Exempt Emergency `allOutputsOff`**:
   - Emergency shutoff (`POST /api/safety/all-off`, `POST /api/hv/all-off`,
     `psbctl all-off`, `PsbService::AllOutputsOff`, and `psb-desktop` HV close
     guard) clears `expectedLeaseId` and bypasses `WriteOwnershipLease` so any
     write-authorized operator can de-energize hardware immediately without
     disturbing another operator's active lease, while still enforcing role and
     deployment write-policy checks (`authorizeServiceOperation`) and executing
     on `BusTaskPriority::Emergency` (`P0`).
5. **Zero-Port Native WebView & Dual-Stage HV Close Guard (`host/desktop/psb_desktop/`)**:
   - `GtkWebViewShell` registers `psb://app` and `Win32WebViewShell` intercepts
     `https://psb.local` over `window.psbInvoke` / `window.__psbOnPush`, opening
     zero loopback TCP/HTTP ports (verified in `psb_desktop_self_test` by
     auditing `/proc/self/fd` and `/proc/self/net/*`).
   - Window close evaluates `evaluateHvCloseGuard()`: if any channel reports
     active `OUTPUT_ENABLE_ACTIVE` or `OUTPUT_DRIVE_NONZERO`, close is vetoed and
     `hv_close_blocked` prompts the frontend (`HvCloseBlockedDialog.tsx`), with a
     rapid second click or non-ready WebView escalating to a native modal offering
     `All Outputs Off & Exit` via `forceAllOutputsOff()`.
6. **Pre-Dispatch Auth Guards & Clean `SIGTERM` Shutdown**:
   - `PsbServiceImpl` invokes `authorizeCall()` at entry to every RPC (including
     `RequireLocalAuth` when configured and RBAC over TCP listeners).
   - `PsbUiDispatcher::dispatch()` checks `authStatus()` (`401` / `403`) before
     handling any `/api/*` or `/metrics` route (except public static shell assets
     and `GET /api/auth/status`).
   - `GatewayServer::start()` calls `drogon::app().disableSigtermHandling()` so
     `main.cpp` owns `SIGINT`/`SIGTERM`, cancels `GatewayEventRelay` gRPC streams,
     calls `drogon::app().quit()`, and exits `0` cleanly with active SSE clients.
7. **Automated Boundary Enforcement (`tests/architecture/controller_split.sh`)**:
   - CI / `./check.sh` verifies that retired paths (`host/libs/psb_modbus_core`,
     `host/libs/psb_service_core`, `host/services/psb_monitor`,
     `tools/psb_web_demo`, `host/apps`) stay absent and enforces header/target
     isolation across `psb_core`, `psb_store`, `psb_ui_api`, `Psb::Calibration`,
     and `host/desktop/`.

---

## Retired Components

| Retired Artifact | Replacement |
| --- | --- |
| `host/libs/psb_modbus_core/`, `host/libs/psb_service_core/` | `host/libs/psb_core/` (`Psb::Core`) |
| `host/services/psb_monitor/` | `Psb::Store` + `Psb::UiApi` + `psb-desktop` (local) / `psb-svc` + `psb-gateway` (central) |
| `host/services/psb_monitor/web/` | `host/web/` (single shared React/Vite frontend) |
| `tools/psb_web_demo/` | `psb-gateway` (remote) & `psb-desktop` (local) |
| `host/apps/psb_demo_app/gui/`, `host/apps/psb_factory_tool/gui/`, `host/apps/shared_qml/` | `host/desktop/psb_desktop/` (UI) & `host/factory/` (calibration) |
| `host/apps/psb_demo_app/cli/`, `host/apps/psb_factory_tool/repl/` | `host/factory/psb-factory` (`cli` / `repl`; legacy `psb_demo_cli` & `psb_factory_tui` aliases retired in v2.0) |
| `host/apps/psb_demo_app/tui/` | `host/desktop/psb_tui/` (`psb-tui`; legacy `psb_demo_tui` alias retired in v2.0) |
| `psb-cal` (`psb_cal`, pre-rename factory wizard) | `host/factory/psb_calib/` (`psb-calib`, renamed in v2.1 / `psb-calib-v1.0.0`) |
| `host/deploy_*.sh` (5 separate packaging scripts) | `host/package_release.sh` (unified ADR 005 per-component packager) |

---

## Relationship to ADRs 006–009

- **ADR 006**: `PsbSerialBus` / `PsbBoardSession` split and shared `TopologyConfig`
  TOML schema remain intact inside `Psb::Core`.
- **ADR 007**: `psb-svc` ownership, `psb_service.proto`, `psbctl`, and permanent
  calibration exclusion remain intact, extended with `BusScheduler`, COW snapshots,
  optional `TelemetryStore`/`InfluxPushSink`, and dual Unix/TLS-TCP gRPC listeners.
- **ADR 008**: The Muon control-plane boundary and stateless Drogon `psb-gateway`
  boundary remain intact, strengthened by `Psb::UiApi` code sharing with
  `psb-desktop` and CMake `find_package(Psb)` SDK export for external domain
  integrators.
- **ADR 009**: Operator Identity, RBAC, `WriteOwnershipLease`, `expectedLeaseId`,
  and `Local Override` audit remain intact, with explicit lease exemption
  documented for emergency `allOutputsOff` safety routes.
