# Building Host Tools and Services — Jianwei Power Supply System

This guide covers building the C++17 host-side power supply system software
under `host/`: shared libraries (`host/libs/`), headless services
(`host/services/`: `psb-svc`, `psbctl`, `psb-gateway`), and interactive /
factory apps (`host/apps/`: `psb_demo_app`, `psb_factory_tool`). Factory
scripts (`tools/factory/`) and the lightweight Node.js lab demo
(`tools/psb_web_demo/`) remain under `tools/`.

## Tool Inventory

| Target | Kind | Source Directory | Purpose |
|--------|------|------------------|---------|
| `psb_demo_cli` | CLI | `host/apps/psb_demo_app/cli/` | Direct-Modbus command-line debug & automation tool (`BUILD_APPS=ON`) |
| `psb_demo_tui` | TUI | `host/apps/psb_demo_app/tui/` | Interactive multi-board terminal dashboard & topology authoring tool (`BUILD_APPS=ON`) |
| `psb_demo_gui` | GUI | `host/apps/psb_demo_app/gui/` | Qt6 QML desktop application (`BUILD_APPS=ON`, `BUILD_GUI=ON`) |
| `psb_factory_tui` | TUI | `host/apps/psb_factory_tool/repl/` | Factory calibration Cisco-style REPL (`BUILD_FACTORY=ON`) |
| `psb_factory_gui` | GUI | `host/apps/psb_factory_tool/gui/` | Factory calibration Qt6 QML desktop app (`BUILD_FACTORY=ON`, `BUILD_GUI=ON`, not yet release-ready) |
| `psb-svc` | Service | `host/services/psb_svc/` | Headless Power Supply Service daemon owning RS-485 buses (`BUILD_SERVICE=ON`) |
| `psbctl` | CLI | `host/services/psbctl/` | Local Unix-socket gRPC operator CLI for `psb-svc` (`BUILD_SERVICE=ON`) |
| `psb-gateway` | Service | `host/services/psb_gateway/` | Drogon HTTP/SSE web gateway & operator UI talking to `psb-svc` (`BUILD_SERVICE=ON`) |
| `psb_modbus_core` | Static lib | `host/libs/psb_modbus_core/` | Shared Modbus RTU bus/session, register metadata, and TOML topology library |
| `psb_service_core` | Static lib | `host/libs/psb_service_core/` | Transport-independent service runtime, policy gate, write lease, and audit library (`BUILD_SERVICE=ON`) |
| `psb_service_grpc` | Static lib | `host/libs/psb_service_grpc/` | Protobuf/gRPC Unix-domain server & client adapter (`BUILD_SERVICE=ON`) |
| `psb_gateway_core` | Static lib | `host/services/psb_gateway/` | Gateway HTTP/SSE handlers, auth, and JSON mapping library (`BUILD_SERVICE=ON`) |

### Catch2 CTest Suites (`ctest`)

| Suite | Source Directory | Built When |
|-------|------------------|------------|
| `psb_tests` | `host/libs/psb_modbus_core/tests/` | Always |
| `psb_demo_tui_tests` | `host/apps/psb_demo_app/tui/tests/` | `BUILD_APPS=ON` |
| `psb_service_core_tests` | `host/libs/psb_service_core/tests/` | `BUILD_SERVICE=ON` |
| `psb_service_grpc_tests` | `host/libs/psb_service_grpc/tests/` | `BUILD_SERVICE=ON` |
| `psbctl_tests` | `host/services/psbctl/tests/` | `BUILD_SERVICE=ON` |
| `psb_gateway_tests` | `host/services/psb_gateway/tests/` | `BUILD_SERVICE=ON` |
| `psb_daemon_lifecycle_tests` | `host/services/psb_gateway/tests/` | `BUILD_SERVICE=ON` (Linux/Unix) |

## Prerequisites

| Requirement | Version / Package | Notes |
|-------------|-------------------|-------|
| C++17 compiler | GCC 11+ or Clang 14+ (MSVC 2022 on Windows) | `-Wall -Wextra` |
| CMake | **3.21+** | Presets v3 (`host/CMakePresets.json`) |
| Ninja | recommended | Used by all Linux & MinGW presets |
| Git | any | Used for `tool_version` tags and `FetchContent` fallback |
| Protobuf, gRPC & OpenSSL | `libgrpc++-dev protobuf-compiler-grpc libssl-dev pkg-config` | Required only when `BUILD_SERVICE=ON` (`linux-service`, `linux-service-only`) |
| MinGW-w64 | `g++-mingw-w64-x86-64 zip` | Required only for Linux → Windows cross-builds (`mingw-release`); sysroot is discovered dynamically from the compiler |
| Qt 6.5+ | [Qt Online Installer](https://www.qt.io/download) or distro `qt6-*` | Required only when `BUILD_GUI=ON` (`Core`, `SerialPort`, `Quick`, `QuickControls2`, `Charts`, `PrintSupport`) |

CMake pulls these C++ libraries via `FetchContent` (resolved offline in ~1–2 s when `<WKSPC_ROOT>/.cache/psb-deps` is present — see [Offline Dependency Cache](#offline-dependency-cache-psb_deps_cache_dir)):

| Library | Version | Used By |
|---------|---------|---------|
| [ModbusLib](https://github.com/serhmarch/ModbusLib) | v0.4.8 | `psb_modbus_core` (all Modbus RTU tools & `psb-svc`) |
| [CLI11](https://github.com/CLIUtils/CLI11) | v2.4.2 | `psb_demo_cli`, `psb_demo_tui`, `psb-svc`, `psbctl`, `psb-gateway` |
| [toml++](https://github.com/marzer/tomlplusplus) | v3.4.0 | `psb_modbus_core`, `psb_service_core`, `psb_gateway_core` |
| [FTXUI](https://github.com/ArthurSonzogni/FTXUI) | v5.0.0 | `psb_demo_tui` / `psb_demo_tui_tests` (`BUILD_APPS=ON`) |
| [daniele77/cli](https://github.com/daniele77/cli) | v2.2.0 | `psb_factory_tui` (`BUILD_FACTORY=ON`) |
| [Catch2](https://github.com/catchorg/Catch2) | v3.7.1 | All `*_tests` suites |
| [jsoncpp](https://github.com/open-source-parsers/jsoncpp) | 1.9.6 | `psb-gateway` / Drogon (`BUILD_SERVICE=ON`) |
| [Drogon](https://github.com/drogonframework/drogon) | v1.9.11 | `psb-gateway` (`BUILD_SERVICE=ON`) |

## Build Presets

All presets are defined in `host/CMakePresets.json`. Build trees live under
`host/build/<preset>` (`host/build/windows-release` for `win-release`), and
executables are emitted into `host/bin/`.

| Preset | Binary Dir | Type | Apps | GUI | Factory | Service | Notes |
|--------|------------|------|------|-----|---------|---------|-------|
| `linux-release` | `host/build/linux-release` | Release | ON | OFF | ON | OFF | Standard CLI/TUI/Factory Linux build |
| `linux-debug` | `host/build/linux-debug` | Debug | ON | OFF | ON | OFF | Debug symbols for CLI/TUI/Factory |
| `linux-service` | `host/build/linux-service` | Release | ON | OFF | ON | **ON** | Full host build: services, CLI/TUI/Factory, and all 7 CTest suites |
| `linux-service-only` | `host/build/linux-service-only` | Release | OFF | OFF | OFF | **ON** | Lean headless edge SBC build (`psb-svc`, `psbctl`, `psb-gateway`; skips FTXUI, `daniele77/cli`, and Qt6) |
| `linux-gui` | `host/build/linux-gui` | Release | ON | **ON** | ON | OFF | Adds Qt6 QML `psb_demo_gui` & `psb_factory_gui` |
| `win-release` | `host/build/windows-release` | Release | ON | OFF | ON | OFF | Native Windows Visual Studio 17 2022 build |
| `mingw-release` | `host/build/mingw-release` | Release | ON | OFF | ON | OFF | Linux → Windows static `.exe` cross-compile (`toolchain-mingw64.cmake`) |

## Quick Build: CLI + TUI + Factory TUI (no Qt / gRPC)

From the repository root:

```sh
cmake --preset linux-release -S host
cmake --build host/build/linux-release -j
```

Output binaries in `host/bin/`:
- `psb_demo_cli`
- `psb_demo_tui`
- `psb_factory_tui`

To build a single target:

```sh
cmake --build host/build/linux-release --target psb_demo_cli -j
cmake --build host/build/linux-release --target psb_demo_tui -j
cmake --build host/build/linux-release --target psb_factory_tui -j
```

## Build: `psb-svc`, `psbctl`, and `psb-gateway` (`linux-service` / `linux-service-only`)

For development and running all 7 Catch2 suites, use `linux-service`:

```sh
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j
ctest --test-dir host/build/linux-service --output-on-failure
```

For lean headless edge SBC deployments (skipping FTXUI and `daniele77/cli`), use
`linux-service-only`:

```sh
cmake --preset linux-service-only -S host
cmake --build host/build/linux-service-only -j
ctest --test-dir host/build/linux-service-only --output-on-failure
```

To package `psb-svc`, `psbctl`, `psb-gateway`, example configs, static web UI,
and systemd units into `host/deploy/psb-svc-<ver>-linux-<arch>.tar.gz` (uses
`linux-service-only`):

```sh
./host/deploy_psb_svc_linux.sh
```

> **Ubuntu 24.04 target runtime note:** `psb-svc`, `psbctl`, and `psb-gateway`
> dynamically link the host system's Protobuf/gRPC/OpenSSL shared libraries. On
> clean Ubuntu 24.04 deployment hosts (where `libgrpc++-dev` is not installed),
> install the runtime shared library package (`sudo apt install libgrpc++1.51t64`,
> which pulls matching `libprotobuf` and `libssl3t64` dependencies) before
> starting `psb-svc.service` or `psb-gateway.service`.

See [`../../host/services/psb_svc/README.md`](../../host/services/psb_svc/README.md) and
[`../../host/services/psb_gateway/README.md`](../../host/services/psb_gateway/README.md) for
systemd installation, multi-instance (`psb-svc@.service`), and operator auth
configuration.

## Build: GUI (requires Qt6)

Point `CMAKE_PREFIX_PATH` to your Qt6 `gcc_64` directory:

```sh
cmake --preset linux-gui -S host -DCMAKE_PREFIX_PATH=/path/to/Qt/6.x/gcc_64
cmake --build host/build/linux-gui -j
```

### Finding Qt6

```sh
# If installed via Qt Online Installer
ls ~/Qt/*/gcc_64/lib/cmake/Qt6/Qt6Config.cmake

# Or via system package manager
dpkg -l | grep qt6-base-dev
```

## Windows Builds (MinGW Cross-Compile & Native MSVC)

### Cross-compiling from Linux (recommended for standalone `.exe` releases)

`host/deploy_windows.sh` uses `mingw-release` to produce self-contained,
statically linked Windows x86_64 `.exe` ZIP packages (`psb_demo_tui.exe`,
`psb_demo_cli.exe`, `psb_factory_tui.exe`) in `host/deploy/`:

```sh
./host/deploy_windows.sh
```

Or run the preset directly:

```sh
cmake --preset mingw-release -S host
cmake --build host/build/mingw-release -j
```

### Native Windows (Visual Studio 2022)

Note that the `win-release` preset outputs to `host/build/windows-release`:

```bat
cd host
cmake --preset win-release
cmake --build build/windows-release --config Release

:: With Qt6 GUI
cmake -B build/windows-gui -G "Visual Studio 17 2022" ^
    -DBUILD_GUI=ON -DCMAKE_PREFIX_PATH=C:/Qt/6.x/msvc2022_64
cmake --build build/windows-gui --config Release
```

## Deployment Scripts

All release tarballs/ZIPs are written to `host/deploy/` with per-tool Git-tag
versioning (`<tool>-vX.Y.Z` — see [`version-management-guide.md`](version-management-guide.md)):

| Script | Preset Used | Output in `host/deploy/` |
|--------|-------------|--------------------------|
| `./host/deploy_linux.sh` (`--install` optional) | `linux-release` | `psb_demo_tui-*.tar.gz`, `psb_demo_cli-*.tar.gz`, `psb_factory_tui-*.tar.gz` |
| `./host/deploy_windows.sh` | `mingw-release` | `psb_demo_tui-*-win-x86_64.zip`, `psb_demo_cli-*-win-x86_64.zip`, `psb_factory_tui-*-win-x86_64.zip` |
| `./host/deploy_psb_svc_linux.sh` | `linux-service-only` | `psb-svc-*-linux-<arch>.tar.gz` (`psb-svc`, `psbctl`, `psb-gateway`, web UI, configs, systemd units) |

## Running

### CLI (`psb_demo_cli`)

```sh
host/bin/psb_demo_cli --help
host/bin/psb_demo_cli -p /dev/ttyUSB0 info
host/bin/psb_demo_cli -p /dev/ttyUSB0 status
host/bin/psb_demo_cli -p /dev/ttyUSB0 monitor 2
```

### TUI (`psb_demo_tui`)

```sh
host/bin/psb_demo_tui
```

Full-screen terminal dashboard with launch-time Single-Board / Multi-Board mode
selector, `[Topology]` / `[Group]` / `[Preferences]` wizards, Groups/Boards
sidebar, `Monitor` + `CH0..CHn` tabs, and `[Setting]` (`System Config`) modal —
see [`demo-tui-guide.md`](demo-tui-guide.md).

### Factory Calibration REPL (`psb_factory_tui`)

```sh
host/bin/psb_factory_tui -p /dev/ttyUSB0
```

Cisco-style REPL for guided calibration — see [`calibration-guide.md`](calibration-guide.md).

### Tests (`ctest` & `./check.sh`)

```sh
ctest --test-dir host/build/linux-service --output-on-failure
# Or run the repo-wide quick gate (<2s: architecture check + host CTest):
./check.sh --quick
```

## CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `BUILD_APPS` | `ON` | Build interactive operator apps (`psb_demo_cli`, `psb_demo_tui`, `psb_demo_tui_tests`, and `psb_demo_gui` if `BUILD_GUI=ON`) |
| `BUILD_GUI` | `OFF` | Build Qt6 QML GUI targets (`psb_demo_gui`, `psb_factory_gui`) |
| `BUILD_FACTORY` | `ON` | Build factory calibration tools (`psb_factory_tui`, and `psb_factory_gui` if `BUILD_GUI=ON`) |
| `BUILD_SERVICE` | `OFF` | Build `psb-svc`, `psbctl`, `psb-gateway`, `psb_service_core`, `psb_service_grpc`, and service/gateway test suites |
| `BUILD_SHARED_LIBS` | `OFF` | Static library linking (`OFF` recommended) |
| `PSB_DEPS_CACHE_DIR` | auto-detected | Path to offline `FetchContent` source cache (defaults to `<WKSPC_ROOT>/.cache/psb-deps` if present) |

## Build Layout

```
host/
├── bin/                                        # Built executables across presets
├── deploy/                                     # Packaged release tarballs & ZIPs
├── build/
│   ├── linux-release/
│   ├── linux-debug/
│   ├── linux-service/
│   ├── linux-service-only/
│   ├── linux-gui/
│   ├── mingw-release/
│   └── windows-release/
├── cmake/
│   ├── deps_cache.cmake                        # Offline FetchContent cache resolver
│   ├── tool_version.cmake                      # Per-tool git-tag version header generator
│   └── toolchain-mingw64.cmake                 # Dynamic MinGW-w64 cross-compile toolchain
├── libs/
│   ├── psb_modbus_core/                        # Shared Modbus bus/session & topology lib (+ tests/)
│   ├── psb_service_core/                       # Transport-independent service runtime (+ tests/)
│   └── psb_service_grpc/                       # Unix-domain gRPC adapter & proto (+ tests/)
├── services/
│   ├── psb_svc/                                # psb-svc daemon & systemd units
│   ├── psbctl/                                 # psbctl operator CLI (+ tests/)
│   └── psb_gateway/                            # psb-gateway HTTP/SSE server & web UI (+ tests/)
└── apps/
    ├── psb_demo_app/
    │   ├── cli/                                # psb_demo_cli
    │   ├── tui/                                # psb_demo_tui (+ tests/)
    │   └── gui/                                # psb_demo_gui (Qt6)
    ├── psb_factory_tool/
    │   ├── repl/                               # psb_factory_tui
    │   └── gui/                                # psb_factory_gui (Qt6)
    └── shared_qml/                             # Shared Qt Quick QML assets
```

## Troubleshooting

### Offline Dependency Cache (`PSB_DEPS_CACHE_DIR`)

`host/cmake/deps_cache.cmake` automatically checks for `<WKSPC_ROOT>/.cache/psb-deps`
(resolved via `git rev-parse --git-common-dir`, so isolated git worktrees share
it automatically) or `$PSB_DEPS_CACHE_DIR`. When populated with `<dep>-src/`
checkouts (`modbuslib-src`, `cli11-src`, `tomlplusplus-src`, `ftxui-src`,
`catch2-src`, `jsoncpp-src`, `drogon-src`, `daniele77cli-src`), CMake binds
`FETCHCONTENT_SOURCE_DIR_<NAME>` locally and configures in ~1–2 s with zero
network access.

If `FetchContent` fails on an air-gapped or rate-limited host, point
`PSB_DEPS_CACHE_DIR` at a pre-populated cache directory:

```sh
cmake --preset linux-service -S host -DPSB_DEPS_CACHE_DIR=/path/to/psb-deps
```

### Qt6 not found

```sh
ls /path/to/Qt/6.x/gcc_64/lib/cmake/Qt6/Qt6Config.cmake
cmake --preset linux-gui -S host -DCMAKE_PREFIX_PATH=/correct/path/to/Qt/6.x/gcc_64
```

### Clear and rebuild

```sh
rm -rf host/build/linux-release
cmake --preset linux-release -S host
cmake --build host/build/linux-release -j
```
