# host/AGENTS.md — Four-Tier Host Architecture & SDK

Scoped rules for C++17 host-side software under `host/` (inherits repo-wide workflow and terminology from root `../AGENTS.md`; 7-stage factory pipeline scripts live in `../tools/factory/`). See [ADR 010](../docs/adr/010-four-tier-host-architecture-and-sdk.md) for full architectural contracts.

## Four-Tier Directory Layout & Architecture Boundaries

- **Tier 0 — `libs/`** (reusable C++17 SDK & internal service adapters):
  - **`libs/psb_core/` (`Psb::Sdk`, `Psb::Core`)**:
    - **`Psb::Sdk`** (`psb_sdk`, pure C++17 STL + `Threads`, `-fPIC`, zero 3rd-party deps): BYOB `IModbusTransport`, `CallbackModbusTransport`, `LockingModbusTransport`, `MemoryModbusTransport`, optional header-only `LibmodbusTransport` (`modbus_t*`, macro-hygienic, `v3.0`/`v3.1` timeout ABI, RAII slave+timeout restore), passive single-board SI `PsbBoard` (`PsbBoard::fromModbus`), and decoupled `PsbBoardSession`.
    - **`Psb::Core`** (`psb_core`, links `PUBLIC Psb::Sdk` + isolated `libpsb_bundled_modbuslib.a` [`MB_C_SUPPORT_DISABLE=ON`, hidden visibility, zero `-lmodbus` collision] + `toml++`, `-fPIC`): `PsbSerialBus : public IModbusTransport`, `scanBus(IModbusTransport)`, `../include/reg_store/reg_map.h` wire consumer, `TopologyConfig`/`topology_rules`, `platform_paths`, `AppPreferences`, `BusScheduler` P0/P1/P2 queues, COW `BoardRuntime` (`BoardRuntime::fromTransport`), `ServiceRuntime`, `EventRing`, `ServiceWriteGate`, `WriteOwnershipLease`, `OperatorAuthPolicy`, `sha256`, `ServiceCommandAuditor`. Must remain free of gRPC, Drogon/Trantor, SQLite3, WebView, and Qt headers.
  - **`libs/psb_store/` (`Psb::Store`, `Psb::StoreOpenMetrics`)**: SQLite WAL history (`TelemetryStore`), `StoreRuntimeAttachment`, Drogon-free HTTP `InfluxPushSink` (POSIX/Winsock sockets), and OpenMetrics formatting (`openmetrics_format.h` separated into `Psb::StoreOpenMetrics`). Must remain free of Drogon/Trantor, gRPC, and `jsoncpp` headers.
  - **`libs/psb_calibration/` (`Psb::Calibration`)**: Calibration math (`calibration_math.h`), HV-safe calibration sweep/ramp-down guards (`calibration_safety.h`), cross-platform LAN/USBTMC/VISA/WinUSB/Serial DMM client (`dmm_client.h`), and guided instrumental/self-cal & closed-loop self-test workflows (`calibration_workflow.h`). **Solely linked by Tier 1 (`factory/`)**; never referenced in `libs/psb_core/`, `libs/psb_store/`, `libs/psb_ui_api/`, `desktop/`, or `services/`.
  - **`libs/psb_ui_api/` (`Psb::UiApi`, `Psb::UiInProcess`)**: Transport-agnostic `IPsbUiBackend`, `PsbUiDispatcher`, strict `jsoncpp` mapping (`ui_json.h`), gzip-packed frontend bundle (`embedded_assets.h`, built from `web/dist` via `web/pack_assets.py`), and `InProcessUiBackend` (combining `ServiceRuntime` + `TelemetryStore` + `InfluxPushSink`). Must remain free of Drogon/Trantor, gRPC, and WebKit2 headers.
  - **`libs/psb_service_grpc/` (`Psb::ServiceGrpcClient`, `Psb::ServiceGrpc`)**: Protobuf/gRPC contract (`proto/psb_service.proto`). `Psb::ServiceGrpcClient` stays free of `Psb::Store`/`SQLite3` for stateless downstream clients; `Psb::ServiceGrpc` attaches `GrpcServer` + `TelemetryStore` for `psb-svc`.
- **Tier 1 — `factory/`**:
  - **`psb-factory`**: Unified direct-Modbus CLI & calibration REPL (`BUILD_FACTORY=ON`), dispatching via subcommands (`cli` / `repl`) used by `../tools/factory/`. Never add full-chip erase to post-calibration steps.
  - **`psb_calib/` (`psb-calib`)**: Guided FTXUI batch production calibration TUI, scriptable `--headless` CLI mode (single source of truth wrapped by legacy `../tools/factory/06_self_cal/` & `07_instrumental_cal/` Python stubs), and single-page A4 `PDF-Writer` certificate exporter (`BUILD_FACTORY_TUI=ON`; links `Psb::Calibration` + `Psb::Core` + `FTXUI` + `PDF-Writer`), with bundled SIL OFL `fonts/NotoSansSC-*.otf` staged into `host/bin/fonts/`.
- **Tier 2 — `desktop/`**:
  - **`desktop/psb_desktop/` (`psb-desktop`)**: Standalone zero-port native WebView monitor (`BUILD_DESKTOP_GUI=ON`) built on `IPsbWebViewShell` (`WebKit2GTK-4.1` `psb://app` on Linux, `ICoreWebView2` `https://psb.local` on Windows/MinGW) over `Psb::UiInProcess` + `Psb::UiApi`.
  - **`desktop/psb_tui/` (`psb-tui`)**: Standalone FTXUI terminal dashboard & Topology/Group wizard (`BUILD_DESKTOP_TUI=ON`) linking `Psb::Core` + `FTXUI` + `CLI11` only (zero `Psb::Store`/`sqlite3`, zero gRPC/Drogon).
- **Tier 3 — `services/`**:
  - **`services/psb_svc/` (`psb-svc`)**: HTTP-free headless Linux daemon owning RS-485 serial ports, optional `TelemetryStore` + `InfluxPushSink`, `psb-svc-audit` / JSONL audit logging, and dual Unix-socket + optional TLS/mTLS TCP `GrpcServer` (`BUILD_SERVICE=ON`).
  - **`services/psb_gateway/` (`psb-gateway`, `psb_gateway_core`)**: Stateless Drogon HTTP/SSE gateway (`GatewayServer`, `GrpcUiBackend`, `GatewayEventRelay`, `PsbUiDispatcher`). Links `Psb::Core` + `Psb::UiApi` + `Psb::ServiceGrpcClient` + `Drogon` only (zero SQLite or direct serial).
  - **`services/psbctl/` (`psbctl`)**: Unix-socket and TLS/TCP gRPC operator CLI over `Psb::ServiceGrpcClient`.
- **Shared Web Frontend & SDK Tests**:
  - **`web/`**: React + TypeScript + Vite + uPlot SPA (`pack_assets.py --dist dist` regenerates `libs/psb_ui_api/embedded_assets.h`).
  - **`tests/sdk_consumer/`**: Out-of-tree CMake consumer smoke test (`psb_sdk_consumer_test`) validating `find_package(Psb CONFIG REQUIRED)` and `Psb::Core` / `Psb::Store`.

## Critical Implementation Guardrails

- **gRPC Subchannel Pool & Recovery**: `GrpcClient` (`libs/psb_service_grpc/grpc_client.cpp`) must enable `GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL = 1` with `50–150 ms` reconnect backoff and `resetChannelIfSameStub()` on `UNAVAILABLE` so `SIGKILL` daemon restarts recover rapidly.
- **Pre-Dispatch Auth Guards**: `GrpcServer` (`PsbServiceImpl::authorizeCall()`) must authorize every RPC before touching `ServiceRuntime` or `TelemetryStore`, and `PsbUiDispatcher::dispatch()` must enforce `authStatus()` (`401`/`403`) before dispatching `/api/*` or `/metrics` routes (keeping static shell + `/api/auth/status` accessible for login discovery).
- **Drogon Signal Handling**: `GatewayServer::start()` must call `drogon::app().disableSigtermHandling()` so `SIGINT`/`SIGTERM` cleanly stops `GatewayEventRelay` and `drogon::app().quit()` exits `0` with open SSE streams.
- **Drogon-Free `Psb::Store`**: Never introduce Drogon/Trantor/JsonCpp into `libs/psb_store/`; `InfluxPushSink` uses POSIX/Winsock sockets directly.
- **WebView Zero-Port & HV Close Guard**: `psb-desktop` must never bind loopback HTTP/TCP listeners (serve embedded assets via `psb://app` / `https://psb.local` and verify with `--ephemeral --self-test`), and must keep the dual-stage `evaluateHvCloseGuard` + `forceAllOutputsOff` protection active on window close.
- **Emergency `allOutputsOff`**: Safety shutoff (`AllOutputsOff` / `/api/safety/all-off` / `/api/hv/all-off` / `psbctl all-off`) clears `expectedLeaseId` and runs on `BusTaskPriority::Emergency` (`P0`) without disturbing active write leases.

## Build, SDK Export, Testing & Packaging

- **Standard C++17**, `-Wall -Wextra`, static linking (`BUILD_SHARED_LIBS=OFF`), Catch2 v3 for unit tests.
- Keep all CMake build trees inside `host/build/<preset>` (`host/CMakePresets.json`); binaries emit to `host/bin/` and release archives to `host/deploy/`.
- **Presets** (from repo root):
  - `linux-service`: `BUILD_SERVICE=ON`, `BUILD_DESKTOP_GUI=ON`, `BUILD_DESKTOP_TUI=ON`, `BUILD_FACTORY=ON`, `BUILD_FACTORY_TUI=ON`, `BUILD_SDK_INSTALL=ON` (full build + all Catch2, lifecycle, WebView self-test, `psb_calib_tests`, and SDK consumer CTests).
  - `linux-service-only`: `BUILD_SERVICE=ON`, `BUILD_FACTORY=ON`, `BUILD_FACTORY_TUI=OFF`, `BUILD_DESKTOP_GUI=OFF`, `BUILD_DESKTOP_TUI=OFF`, `BUILD_SDK_INSTALL=ON` (lean headless edge SBC build skipping FTXUI, PDF-Writer, and WebKit2GTK).
  - `linux-desktop` (and `linux-release` / `linux-debug`): `BUILD_SERVICE=OFF`, `BUILD_DESKTOP_GUI=ON`, `BUILD_DESKTOP_TUI=ON`, `BUILD_FACTORY=ON`, `BUILD_FACTORY_TUI=ON`, `BUILD_SDK_INSTALL=ON`.
  - `mingw-release` / `win-release`: `BUILD_SERVICE=OFF`, `BUILD_DESKTOP_GUI=ON`, `BUILD_DESKTOP_TUI=ON`, `BUILD_FACTORY=ON`, `BUILD_FACTORY_TUI=ON`, `BUILD_SDK_INSTALL=OFF` (MinGW produces standalone static `.exe` binaries embedding `WebView2LoaderStatic.cpp` and bundled `fonts/`).
- **Tier 0 SDK (`find_package(Psb 2.0)`)**: `BUILD_SDK_INSTALL=ON` (non-cross-compile) installs 3 opt-in CMake components (`PsbSdkTargets.cmake`, `PsbCoreTargets.cmake`, `PsbStoreTargets.cmake` + `PsbConfig.cmake` under `lib/cmake/Psb`), namespaced `include/psb/...` headers (explicit whitelist; excludes `test_temp_dir.h`, `store_detail.h`, `sha256.h`, `app_preferences.h`), `include/psb/firmware/`, and `libpsb_bundled_modbuslib.a` (never `libmodbus.a`). Verify via `ctest --test-dir host/build/linux-service -R "psb_sdk_tests|psb_sdk_consumer_test"`.
- **Test registration & isolation**: Register every Catch2 executable with `add_test(NAME <target> COMMAND <target>)` (avoid `catch_discover_tests`, which breaks MinGW cross-builds) and use `psb::test::tempPath(...)` from `libs/psb_core/test_temp_dir.h` instead of fixed `/tmp/` paths so concurrent worktree `ctest` runs stay isolated.
- **Unified release packaging**: `./host/package_release.sh [--platform linux|windows|all] [--bundle desktop|service|all] [--version <tag>] [--output-dir <dir>] [--no-build]` resolves per-component ADR 005 git tags (`psb-desktop-v*`, `psb-svc-v*`) and Linux `<arch>` (`uname -m`), emitting `psb-desktop-<ver>-linux-<arch>.tar.gz`, top-level-rooted `psb-desktop-<ver>-windows-x86_64.zip`, and `psb-service-<ver>-linux-<arch>.tar.gz` under `host/deploy/`.
- **Offline cache**: `cmake/deps_cache.cmake` auto-discovers `<WKSPC_ROOT>/.cache/psb-deps` (via `PSB_DEPS_CACHE_DIR` or `git rev-parse --git-common-dir`) plus cached `webkit2gtk-ubuntu2404` sysroot if system `webkit2gtk-4.1` is absent, enabling offline configures across presets and worktrees.
