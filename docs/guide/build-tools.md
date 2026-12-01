# Building Host Tools and Services — Jianwei Power Supply System

This guide covers building the host-side power supply system software: Modbus
tools, demo dashboards, factory calibration tools, Qt6 QML GUI variants, and
the `psb-svc` headless service layer.

## Tool Inventory

| Tool | UI | Source Directory | Purpose |
|------|----|------------------|---------|
| `psb_demo_cli` | CLI | `tools/psb_demo_app/cli/` | Command-line debug tool (CLI11-based) |
| `psb_demo_tui` | TUI | `tools/psb_demo_app/tui/` | Terminal UI dashboard (FTXUI-based) |
| `psb_demo_gui` | GUI | `tools/psb_demo_app/gui/` | Qt6 QML desktop application |
| `psb_factory_tui` | TUI | `tools/psb_factory_tool/repl/` | Factory calibration REPL (daniele77/cli-based) |
| `psb_factory_gui` | GUI | `tools/psb_factory_tool/gui/` | Factory calibration Qt6 QML desktop app |
| `psb-svc` | Service | `tools/psb_svc/` | Headless Power Supply Service daemon |
| `psbctl` | CLI | `tools/psbctl/` | Local client for `psb-svc` |
| `psb_tests` | — | `tools/psb_modbus_core/tests/` | Catch2 unit test suite |
| `psb_modbus_core` | — | `tools/psb_modbus_core/` | Shared static library (linked by all tools) |
| `psb_service_core` | — | `tools/psb_service_core/` | Transport-independent service runtime library |

## Prerequisites

| Tool | Linux | Notes |
|------|-------|-------|
| C++17 compiler | GCC 11+ or Clang 14+ | |
| CMake | 3.20+ | |
| Ninja | optional, recommended | |
| Git | any | for FetchContent dependency download |
| Qt 6.5+ | see [Qt Online Installer](https://www.qt.io/download) | GUI targets only |

CMake auto-downloads these dependencies at configure time via `FetchContent`:

| Library | Version | Used By |
|---------|---------|---------|
| [ModbusLib](https://github.com/serhmarch/ModbusLib) | v0.4.8 | All (Modbus RTU client) |
| [CLI11](https://github.com/CLIUtils/CLI11) | v2.4.2 | CLI tool |
| [toml++](https://github.com/marzer/tomlplusplus) | v3.4.0 | All (config persistence) |
| [FTXUI](https://github.com/ArthurSonzogni/FTXUI) | v5.0.0 | TUI dashboard |
| [daniele77/cli](https://github.com/daniele77/cli) | v2.2.0 | Factory REPL |
| [Catch2](https://github.com/catchorg/Catch2) | v3.7.1 | Tests |
| Protobuf/gRPC | system packages | `psb-svc`, `psbctl` when `BUILD_SERVICE=ON` |

## Build Presets

All presets defined in `tools/CMakePresets.json`. Output binaries go to `tools/bin/`.

| Preset | Type | GUI | Factory | Static |
|--------|------|-----|---------|--------|
| `linux-release` | Release | OFF | ON | ON |
| `linux-debug` | Debug | OFF | ON | ON |
| `linux-gui` | Release | ON | ON | ON (custom) |

## Quick Build: CLI + TUI + Factory TUI (no Qt)

No GUI dependencies needed. Builds 3 tools + tests in one command:

```sh
cd tools
cmake --preset linux-release
cmake --build build/linux-release
```

Output:

```
tools/bin/
├── psb_demo_cli         # CLI debug tool
├── psb_demo_tui         # TUI dashboard
└── psb_factory_tui       # Factory calibration REPL

tools/build/linux-release/psb_modbus_core/tests/
└── psb_tests              # Catch2 test runner
```

## Build: Individual Target

```sh
cd tools
cmake --preset linux-release
cmake --build build/linux-release --target psb_demo_cli     # CLI only
cmake --build build/linux-release --target psb_demo_tui     # TUI only
cmake --build build/linux-release --target psb_factory_tui  # Factory tool only
cmake --build build/linux-release --target psb_tests        # Tests only
```

## Build: psb-svc Service

The service layer is opt-in because it needs gRPC/protobuf development
packages:

```sh
cd tools
cmake -S . -B build-service -DBUILD_SERVICE=ON
cmake --build build-service --target psb-svc psbctl psb_service_core_tests -j
```

The Linux deployment package is generated from the repository root:

```sh
./tools/deploy_psb_svc_linux.sh
```

See [`../../tools/psb_svc/README.md`](../../tools/psb_svc/README.md) for the
systemd install outline and topology workflow.

## Build: GUI (requires Qt6)

Point `CMAKE_PREFIX_PATH` to your Qt6 gcc_64 directory:

```sh
cd tools
cmake -B build/linux-gui -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_GUI=ON \
    -DCMAKE_PREFIX_PATH=/home/yong/backup/Qt/6.8.5/gcc_64

cmake --build build/linux-gui
```

Output:

```
tools/bin/
├── psb_demo_cli
├── psb_demo_tui
├── psb_demo_gui          # Qt6 QML demo app
├── psb_factory_tui
└── psb_factory_gui        # Qt6 QML factory app
```

### Finding Qt6

```sh
# If installed via Qt Online Installer
ls ~/Qt/*/gcc_64/lib/cmake/Qt6/Qt6Config.cmake

# Or via system package manager
dpkg -l | grep qt6-base-dev
```

### Qt6 Debug Build

```sh
cmake -B build/linux-gui-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DBUILD_GUI=ON \
    -DCMAKE_PREFIX_PATH=/home/yong/backup/Qt/6.8.5/gcc_64

cmake --build build/linux-gui-debug
```

## Running

### CLI (`psb_demo_cli`)

```sh
tools/bin/psb_demo_cli --help
tools/bin/psb_demo_cli -p /dev/ttyUSB0 info
tools/bin/psb_demo_cli -p /dev/ttyUSB0 status
tools/bin/psb_demo_cli -p /dev/ttyUSB0 monitor 2
```

### TUI (`psb_demo_tui`)

```sh
tools/bin/psb_demo_tui
```

Full-screen terminal dashboard with tabs: System Info, System Config, per-channel monitoring.

### Factory Calibration REPL (`psb_factory_tui`)

```sh
tools/bin/psb_factory_tui -p /dev/ttyUSB0
```

Cisco-style REPL for guided calibration workflow.

### GUI Apps

```sh
tools/bin/psb_demo_gui     # Qt6 QML demo application
tools/bin/psb_factory_gui  # Qt6 QML calibration application
```

### Tests

```sh
./tools/build/linux-release/psb_modbus_core/tests/psb_tests
```

## Windows Build

```bat
:: Preset-based (VS 2022)
cmake --preset win-release
cmake --build build/win-release --config Release

:: GUI
cmake -B build/win-gui -G "Visual Studio 17 2022" ^
    -DBUILD_GUI=ON -DCMAKE_PREFIX_PATH=C:/Qt/6.8.5/msvc2022_64
cmake --build build/win-gui --config Release
```

## Deployment Script

The `tools/deploy_linux.sh` script builds CLI + TUI as static binaries and creates a deployable tarball:

```sh
cd tools
./deploy_linux.sh
```

## CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `BUILD_GUI` | OFF | Build Qt6 QML GUI targets |
| `BUILD_FACTORY` | ON | Build factory calibration tools |
| `BUILD_SHARED_LIBS` | OFF | Build shared libraries (OFF = static linking) |

Set via `-D` flag: `cmake -DBUILD_GUI=ON -DBUILD_FACTORY=OFF ...`

## Build Layout

```
tools/
├── bin/                            # Built binaries (all targets)
│   ├── psb_demo_cli
│   ├── psb_demo_tui
│   ├── psb_demo_gui
│   ├── psb_factory_tui
│   └── psb_factory_gui
├── build/
│   ├── linux-release/              # Release build artifacts
│   ├── linux-debug/                # Debug build artifacts
│   └── linux-gui/                  # GUI build artifacts
├── psb_modbus_core/                # Shared static library
│   └── tests/                      # Catch2 unit tests
├── psb_demo_app/
│   ├── cli/                        # CLI frontend (CLI11)
│   ├── tui/                        # TUI frontend (FTXUI)
│   └── gui/                        # QML GUI frontend (Qt6)
├── psb_factory_tool/
│   ├── repl/                       # Factory REPL (daniele77/cli)
│   └── gui/                        # Factory GUI (Qt6)
└── shared_qml/                     # Shared QML theme
```

## Troubleshooting

**Qt6 not found:**
```sh
# Verify path
ls /path/to/Qt/6.x/gcc_64/lib/cmake/Qt6/Qt6Config.cmake
# Re-run cmake with correct path
cmake -B build/linux-gui -G Ninja \
    -DBUILD_GUI=ON \
    -DCMAKE_PREFIX_PATH=/correct/path/to/Qt/6.x/gcc_64
```

**FetchContent download fails (GitHub rate limit / network):**
```sh
# Pre-clone dependencies manually or retry with a mirror
cmake --preset linux-release
```

**Clear and rebuild:**
```sh
rm -rf tools/build/linux-release
cmake --preset linux-release
cmake --build build/linux-release
```
