# Building Host Tools, SDK, and Services — Jianwei Power Supply System

This guide covers building the Four-Tier C++17 host software stack under
`host/` (see [ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md)):

- **Tier 0 (`host/libs/`)**: Installable C++17 SDK (`find_package(Psb)` →
  `Psb::Core`, `Psb::Store`, `Psb::StoreOpenMetrics`), plus internal libraries
  (`Psb::Calibration`, `Psb::UiApi`, `Psb::UiInProcess`, `Psb::ServiceGrpc`).
- **Tier 1 (`host/factory/`)**: Guided production calibration TUI + single-page A4 PDF exporter (`psb-calib`) and expert CLI/REPL (`psb-factory cli` / `repl`).
- **Tier 2 (`host/desktop/`)**: Standalone zero-port `psb-desktop` native
  WebView GUI (`WebKit2GTK-4.1` on Linux, `WebView2` on Windows) and `psb-tui`
  FTXUI terminal dashboard.
- **Tier 3 (`host/services/`, Linux-only)**: HTTP-free `psb-svc` gRPC daemon,
  stateless Drogon `psb-gateway` HTTP/SSE web server, and `psbctl` gRPC CLI.
- **Shared Frontend (`host/web/`)**: Single air-gapped `Preact` + `@preact/signals`
  + `uPlot` SPA packed into `host/libs/psb_ui_api/embedded_assets.h`.

The 7-stage factory automation scripts remain under `tools/factory/`.

## Target Inventory

### Executables (emitted to `host/bin/`)

| Target | Tier | Source Directory | Built When | Purpose |
|---|---|---|---|---|
| `psb-calib` | Tier 1 | `host/factory/psb_calib/` | `BUILD_FACTORY=ON` and `BUILD_FACTORY_TUI=ON` | Guided production calibration FTXUI wizard (`jw_hvb`/`jw_lvb`), USB/LAN SCPI DMM, closed-loop self-test, single-page A4 PDF + `batch_ledger.csv` |
| `psb-factory` | Tier 1 | `host/factory/` | `BUILD_FACTORY=ON` | Unified factory CLI & calibration REPL (`Psb::Core` + `Psb::Calibration`) |
| `psb-desktop` | Tier 2 | `host/desktop/psb_desktop/` | `BUILD_DESKTOP_GUI=ON` | Zero-port standalone desktop WebView monitor (SQLite WAL, HV close guard) |
| `psb-tui` | Tier 2 | `host/desktop/psb_tui/` | `BUILD_DESKTOP_TUI=ON` | Interactive FTXUI terminal dashboard & topology/group wizard |
| `psb-svc` | Tier 3 | `host/services/psb_svc/` | `BUILD_SERVICE=ON` (Linux) | Headless HTTP-free Power Supply Service gRPC daemon owning RS-485 buses, SQLite WAL, & InfluxDB v2 sink |
| `psb-gateway` | Tier 3 | `host/services/psb_gateway/` | `BUILD_SERVICE=ON` (Linux) | Stateless Drogon HTTP/REST + SSE + `/metrics` gateway serving embedded `host/web/` UI |
| `psbctl` | Tier 3 | `host/services/psbctl/` | `BUILD_SERVICE=ON` (Linux) | Local UDS / remote TLS gRPC operator CLI for `psb-svc` |

### Libraries (`host/libs/` & Service Internals)

| Target (Alias) | Source Directory | SDK Exported? | Purpose |
|---|---|---|---|
| `psb_core` (`Psb::Core`) | `host/libs/psb_core/` | **Yes** | Domain types, Modbus RTU (`PsbSerialBus` / `PsbBoardSession`), `ServiceRuntime`, `BusScheduler`, RBAC, write lease, topology TOML |
| `psb_store` (`Psb::Store`) & `psb_store_openmetrics` (`Psb::StoreOpenMetrics`) | `host/libs/psb_store/` | **Yes** | Drogon-free SQLite WAL & `:memory:` store, retention pruning, async HTTP/1.1 InfluxDB v2 push sink, OpenMetrics exporter |
| `psb_calibration` (`Psb::Calibration`) | `host/libs/psb_calibration/` | No (Tier 1 only) | OLS calibration math, SCPI LAN/USB/Serial DMM client, calibration & self-test workflows, stepped HV ramp-down |
| `psb_ui_api` (`Psb::UiApi`) & `psb_ui_in_process` (`Psb::UiInProcess`) | `host/libs/psb_ui_api/` | No | Transport-free `IPsbUiBackend`, `PsbUiDispatcher`, `InProcessUiBackend`, `embedded_assets.h` |
| `psb_service_grpc` (`Psb::ServiceGrpc`) & `psb_service_grpc_client` | `host/libs/psb_service_grpc/` | No | Protobuf/gRPC UDS + TCP/TLS server & persistent client adapter (`BUILD_SERVICE=ON`) |
| `psb_gateway_core` | `host/services/psb_gateway/` | No | Drogon gateway HTTP/SSE handlers and `GrpcUiBackend` (`BUILD_SERVICE=ON`) |
| `psbctl_json` | `host/services/psbctl/` | No | `jsoncpp`-based machine-readable JSON formatters for `psbctl --json` (`BUILD_SERVICE=ON`) |

### CTest Suites (`ctest`)

| Suite | Source Directory | Built When |
|---|---|---|
| `psb_sdk_consumer_test` | `host/tests/sdk_consumer/` | `BUILD_SDK_INSTALL=ON` (native builds) |
| `psb_core_tests` | `host/libs/psb_core/tests/` | Always |
| `psb_store_tests` | `host/libs/psb_store/tests/` | Always |
| `psb_calibration_tests` | `host/libs/psb_calibration/tests/` | Always |
| `psb_ui_api_tests` | `host/libs/psb_ui_api/tests/` | Always |
| `psb_factory_tests` | `host/factory/tests/` | `BUILD_FACTORY=ON` |
| `psb_calib_tests` | `host/factory/psb_calib/tests/` | `BUILD_FACTORY=ON` and `BUILD_FACTORY_TUI=ON` |
| `psb_tui_tests` | `host/desktop/psb_tui/tests/` | `BUILD_DESKTOP_TUI=ON` |
| `psb_desktop_self_test` | `host/desktop/psb_desktop/` | `BUILD_DESKTOP_GUI=ON` (Linux, runs under `xvfb-run` when headless) |
| `psb_service_grpc_tests` | `host/libs/psb_service_grpc/tests/` | `BUILD_SERVICE=ON` (Linux) |
| `psbctl_tests` | `host/services/psbctl/tests/` | `BUILD_SERVICE=ON` (Linux) |
| `psb_gateway_tests` | `host/services/psb_gateway/tests/` | `BUILD_SERVICE=ON` (Linux) |
| `psb_daemon_lifecycle_tests` | `host/services/psb_gateway/tests/` | `BUILD_SERVICE=ON` (Linux) |

## Prerequisites

| Requirement | Version / Package | Notes |
|---|---|---|
| C++17 compiler | GCC 11+ or Clang 14+ (MSVC 2022 on Windows) | `-Wall -Wextra` |
| CMake | **3.21+** | Presets v3 (`host/CMakePresets.json`) |
| Ninja | recommended | Used by all Linux & MinGW presets |
| Git | any | Used for `tool_version` tags and `FetchContent` fallback |
| WebKit2GTK & GTK3 | `libwebkit2gtk-4.1-dev libgtk-3-dev pkg-config` (or offline sysroot in `<WKSPC_ROOT>/.cache/psb-deps/webkit2gtk-ubuntu2404`) | Required on Linux only when `BUILD_DESKTOP_GUI=ON` (`xvfb` for headless `psb_desktop_self_test`) |
| Protobuf, gRPC & OpenSSL | `libgrpc++-dev protobuf-compiler-grpc libssl-dev pkg-config` | Required on Linux only when `BUILD_SERVICE=ON` (`linux-service`, `linux-service-only`) |
| MinGW-w64 | `g++-mingw-w64-x86-64-posix zip` | Required only for Linux → Windows cross-builds (`mingw-release`); Windows WebView2 headers & static loader are vendored in `host/desktop/psb_desktop/win32/` |
| Node.js + npm + Python 3 | Node 18+ | Required only when editing `host/web/` (`npm run build && python3 pack_assets.py`) |

CMake pulls these C++ libraries via `FetchContent` (resolved offline in ~1–2 s when `<WKSPC_ROOT>/.cache/psb-deps` is present — see [Offline Dependency Cache](#offline-dependency-cache-psb_deps_cache_dir)):

| Library | Version | Used By |
|---|---|---|
| [ModbusLib](https://github.com/serhmarch/ModbusLib) | v0.4.8 | `Psb::Core` |
| [toml++](https://github.com/marzer/tomlplusplus) | v3.4.0 | `Psb::Core`, `psb-svc`, `psb-gateway` |
| [CLI11](https://github.com/CLIUtils/CLI11) | v2.4.2 | `psb-factory`, `psb-tui`, `psb-desktop`, `psb-svc`, `psb-gateway`, `psbctl` |
| [jsoncpp](https://github.com/open-source-parsers/jsoncpp) | 1.9.6 | `Psb::UiApi`, `psb-gateway`, `psbctl` |
| [zlib](https://github.com/madler/zlib) | v1.3.1 (fallback if system `ZLIB` absent / MinGW) | `Psb::UiApi`, `Drogon` |
| [SQLite3](https://www.sqlite.org/) | system `libsqlite3-dev` or amalgamation `3.47.2` (MinGW) | `Psb::Store`, `Psb::UiApi` |
| [Catch2](https://github.com/catchorg/Catch2) | v3.7.1 | All CTest suites |
| [FTXUI](https://github.com/ArthurSonzogni/FTXUI) | v5.0.0 | `psb-tui`, `psb-calib` (`BUILD_DESKTOP_TUI=ON` or `BUILD_FACTORY_TUI=ON`) |
| [PDF-Writer (PDFHummus)](https://github.com/galkahana/PDF-Writer) | v4.9.2 (bundled FreeType/Zlib) | `psb-calib` (`BUILD_FACTORY_TUI=ON`) |
| [daniele77/cli](https://github.com/daniele77/cli) | v2.2.0 | `psb-factory` (`BUILD_FACTORY=ON`) |
| [Drogon](https://github.com/drogonframework/drogon) | v1.9.11 | `psb-gateway` (`BUILD_SERVICE=ON`) |

## Build Presets

All presets are defined in `host/CMakePresets.json`. Build trees live under
`host/build/<preset>` (`host/build/windows-release` for `win-release`), and
executables are emitted into `host/bin/`.

| Preset | Binary Dir | Type | Factory | Desktop GUI | Desktop TUI | Service | SDK Install | Notes |
|---|---|---|---|---|---|---|---|---|
| `linux-service` | `host/build/linux-service` | Release | ON | ON | ON | **ON** | ON | Full Linux build: all Tier 0–3 targets (`BUILD_FACTORY_TUI=ON`) and all 13 CTest suites |
| `linux-service-only` | `host/build/linux-service-only` | Release | ON | OFF | OFF | **ON** | ON | Headless edge SBC/server build (`psb-svc`, `psb-gateway`, `psbctl`, `psb-factory`; `BUILD_FACTORY_TUI=OFF`, 10 CTest suites, skips WebKit2GTK, FTXUI & PDF-Writer) |
| `linux-desktop` | `host/build/linux-desktop` | Release | ON | **ON** | **ON** | OFF | ON | Desktop + factory build (`psb-desktop`, `psb-tui`, `psb-calib`, `psb-factory`; 9 CTest suites, no gRPC/Drogon) |
| `linux-release` | `host/build/linux-release` | Release | ON | ON | ON | OFF | ON | Release desktop + factory build (same options as `linux-desktop`) |
| `linux-debug` | `host/build/linux-debug` | Debug | ON | ON | ON | OFF | ON | Debug symbols for desktop + factory development |
| `mingw-release` | `host/build/mingw-release` | Release | ON | **ON** | **ON** | OFF | OFF | Linux → Windows x86_64 `.exe` cross-compile (`toolchain-mingw64.cmake`, stock Win32 DLLs only) |
| `win-release` | `host/build/windows-release` | Release | ON | **ON** | **ON** | OFF | OFF | Native Windows Visual Studio 17 2022 build |

## Common Build Commands

### Full Linux Build & All 13 CTest Suites (`linux-service`)

```sh
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j"$(nproc)"
ctest --test-dir host/build/linux-service --output-on-failure
```

### Desktop & Factory Only (`linux-desktop`, no gRPC/Drogon)

```sh
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop -j"$(nproc)"
ctest --test-dir host/build/linux-desktop --output-on-failure
```

Output binaries in `host/bin/`: `psb-desktop`, `psb-tui`, `psb-calib` (with `fonts/NotoSansSC-*.otf`), `psb-factory`.

### Headless Edge SBC / Server (`linux-service-only`, no WebKit2GTK/FTXUI)

```sh
cmake --preset linux-service-only -S host
cmake --build host/build/linux-service-only -j"$(nproc)"
ctest --test-dir host/build/linux-service-only --output-on-failure
```

> **Ubuntu 24.04 target runtime note:** `psb-svc`, `psbctl`, and `psb-gateway`
> dynamically link the host system's Protobuf/gRPC/OpenSSL shared libraries. On
> clean Ubuntu 24.04 deployment hosts (where `libgrpc++-dev` is not installed),
> install `sudo apt-get install -y libgrpc++1.51t64` before starting
> `psb-svc.service` or `psb-gateway.service`.

See [`../../host/services/psb_svc/README.md`](../../host/services/psb_svc/README.md),
[`../../host/services/psb_gateway/README.md`](../../host/services/psb_gateway/README.md),
and [`psb-monitor-guide.md`](psb-monitor-guide.md) for deployment and systemd
configuration.

### Rebuilding the Embedded Web Frontend (`host/web/`)

Whenever you modify `host/web/src/`, rebuild and repack `embedded_assets.h`
before compiling `psb-desktop` or `psb-gateway`:

```sh
cd host/web
npm run build
python3 pack_assets.py dist ../libs/psb_ui_api/embedded_assets.h
```

### Installing & Consuming the Tier 0 SDK (`find_package(Psb)`)

```sh
cmake --install host/build/linux-desktop --component PsbSdk --prefix /opt/psb-sdk
```

Downstream CMake projects (e.g., `muon_wkspc`) link against `Psb::Core` and/or
`Psb::Store`:

```cmake
find_package(Psb 1.0 REQUIRED)
target_link_libraries(my_app PRIVATE Psb::Core Psb::Store)
```

## Windows Builds (MinGW Cross-Compile & Native MSVC)

### Cross-compiling from Linux (recommended for standalone `.exe` releases)

```sh
cmake --preset mingw-release -S host
cmake --build host/build/mingw-release -j"$(nproc)"
```

Produces self-contained `psb-desktop.exe`, `psb-tui.exe`, `psb-calib.exe` (with `fonts/NotoSansSC-*.otf`), and `psb-factory.exe`
in `host/bin/` linking only stock
Win32 OS DLLs (verified by `host/package_release.sh`).

### Native Windows (Visual Studio 2022)

```bat
cd host
cmake --preset win-release
cmake --build build/windows-release --config Release
```

## Unified Release Packaging (`host/package_release.sh`)

All distributable archives are built and verified by one unified script into
`host/deploy/`:

```sh
# Defaults to per-component ADR 005 git tags (psb-desktop-v*, psb-svc-v*) and host uname -m:
./host/package_release.sh --platform all
# Or override version / select bundle / reuse already-built binaries:
./host/package_release.sh --platform linux --bundle service --no-build
./host/package_release.sh --platform windows --version v2.1.0 --no-build
```

| Archive in `host/deploy/` | Contents (all inside single top-level `<pkg>/` dir) |
|---|---|
| `psb-desktop-<desktop-ver>-linux-<arch>.tar.gz` | `bin/{psb-desktop,psb-tui,psb-calib,psb-factory}`, `bin/fonts/*`, `config/topology.example.toml`, `docs/USER_GUIDE.md` |
| `psb-desktop-<desktop-ver>-windows-x86_64.zip` | `{psb-desktop,psb-tui,psb-calib,psb-factory}.exe`, `fonts/*`, `config/topology.example.toml`, `USER_GUIDE.md` |
| `psb-service-<service-ver>-linux-<arch>.tar.gz` | `bin/{psb-svc,psb-gateway,psbctl,psb-factory}`, `config/{psb-svc,psb-gateway,topology}.example.toml`, `systemd/*.service`, `docs/USER_GUIDE.md` |

## Running

- **Desktop GUI**: `host/bin/psb-desktop` (or `--port /dev/ttyUSB0 --slave 1`, `--portable`, `--ephemeral`, `--self-test`) — see [`psb-monitor-guide.md`](psb-monitor-guide.md).
- **Terminal TUI**: `host/bin/psb-tui` — see [`psb-tui-guide.md`](psb-tui-guide.md).
- **Guided Production Calibration (`psb-calib`)**: `host/bin/psb-calib` — see [`psb-calib-guide.md`](psb-calib-guide.md).
- **Factory CLI & Calibration REPL (`psb-factory`)**: `host/bin/psb-factory` (`psb-factory cli` / `psb-factory repl`) — see [`psb-factory-reference.md`](psb-factory-reference.md), [`calibration-theory.md`](calibration-theory.md), and [`../USER_GUIDE.md`](../USER_GUIDE.md).
- **Tests & Local Gate**:
  ```sh
  ctest --test-dir host/build/linux-service --output-on-failure
  ./check.sh --quick   # architecture boundary guard + host CTest
  ```

## CMake Options

| Option | Default | Description |
|---|---|---|
| `BUILD_FACTORY` | `ON` | Build Tier 1 `psb-factory` (`cli` / `repl`) and `psb_factory_tests` |
| `BUILD_FACTORY_TUI` | `ON` (`OFF` in `linux-service-only`) | Build Tier 1 `psb-calib` FTXUI wizard + `PDF-Writer` certificate exporter and `psb_calib_tests` |
| `BUILD_DESKTOP_GUI` | `ON` | Build Tier 2 `psb-desktop` native WebView shell and `psb_desktop_self_test` |
| `BUILD_DESKTOP_TUI` | `ON` | Build Tier 2 `psb-tui` FTXUI dashboard and `psb_tui_tests` |
| `BUILD_SERVICE` | `ON` | Build Tier 3 Linux services (`psb-svc`, `psb-gateway`, `psbctl`) and `Psb::ServiceGrpc` (ignored on Windows) |
| `BUILD_SDK_INSTALL` | `ON` | Enable `PsbSdk` install rules, `PsbConfig.cmake`, and `psb_sdk_consumer_test` (native builds only) |
| `BUILD_SHARED_LIBS` | `OFF` | Static library linking (`OFF` recommended) |
| `PSB_DEPS_CACHE_DIR` | auto-detected | Path to offline `FetchContent` source cache (defaults to `<WKSPC_ROOT>/.cache/psb-deps` if present) |

## Directory Layout

```text
host/
├── bin/                            # Built executables & staged fonts/
├── deploy/                         # Packaged release tarballs & ZIPs
├── build/<preset>/                 # Preset build trees (gitignored)
├── cmake/
│   ├── PsbConfig.cmake.in          # find_package(Psb) package template
│   ├── deps_cache.cmake            # Offline FetchContent cache resolver
│   ├── tool_version.cmake          # Per-tool git-tag version header generator
│   └── toolchain-mingw64.cmake     # Dynamic MinGW-w64 cross-compile toolchain
├── libs/
│   ├── psb_core/                   # Tier 0 SDK: Modbus, ServiceRuntime, BusScheduler, RBAC, topology (+ tests/)
│   ├── psb_store/                  # Tier 0 SDK: SQLite WAL, InfluxDB v2 sink, OpenMetrics (+ tests/)
│   ├── psb_calibration/            # Tier 1 only: OLS calibration math, SCPI DMM, workflows, HV ramp-down (+ tests/)
│   ├── psb_ui_api/                 # Transport-free IPsbUiBackend, PsbUiDispatcher, embedded_assets.h (+ tests/)
│   └── psb_service_grpc/           # Tier 3: UDS/TCP gRPC proto, server & client (+ tests/)
├── factory/                        # Tier 1: psb-factory CLI+REPL & psb_calib/ (`psb-calib` wizard + PDF exporter) (+ tests/)
├── desktop/
│   ├── psb_desktop/                # Tier 2: zero-port WebKit2GTK-4.1 / Win32 WebView2 shell
│   └── psb_tui/                    # Tier 2: FTXUI terminal dashboard (+ tests/)
├── services/
│   ├── psb_svc/                    # Tier 3: HTTP-free gRPC daemon & systemd units
│   ├── psb_gateway/                # Tier 3: stateless Drogon HTTP/SSE gateway (+ tests/)
│   └── psbctl/                     # Tier 3: gRPC operator CLI (+ tests/)
├── tests/sdk_consumer/             # External find_package(Psb) consumer verification test
├── web/                            # Shared Preact + @preact/signals + uPlot SPA + pack_assets.py
└── package_release.sh              # Unified Linux & Windows release packager
```

## Troubleshooting

### Offline Dependency Cache (`PSB_DEPS_CACHE_DIR`)

`host/cmake/deps_cache.cmake` automatically checks for
`<WKSPC_ROOT>/.cache/psb-deps` (resolved via `git rev-parse --git-common-dir`,
so isolated git worktrees share it automatically) or `$PSB_DEPS_CACHE_DIR`.
When populated with `<dep>-src/` checkouts (`modbuslib-src`, `cli11-src`,
`tomlplusplus-src`, `ftxui-src`, `pdf-writer-src`, `fonts/noto-sans-sc/`, `catch2-src`, `jsoncpp-src`, `drogon-src`,
`daniele77cli-src`, `zlib-src`, `sqlite3_amalgamation-src`) and the optional
`webkit2gtk-ubuntu2404/` sysroot, CMake configures in ~1–2 s with zero network
access:

```sh
cmake --preset linux-service -S host -DPSB_DEPS_CACHE_DIR=/path/to/psb-deps
```

### Clear and rebuild

```sh
rm -rf host/build/linux-service
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j"$(nproc)"
```
