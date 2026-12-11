# Jianwei Power Supply System

Firmware, host tools, and service-layer workspace for Jianwei power supply
systems built from the voltage-control board family.

This repository started as the Zephyr west manifest/application repository for
Jianwei voltage-control boards. It now covers the larger power supply system:
embedded firmware, board definitions, host-side Modbus tools, factory tooling,
and the Four-Tier C++17 host stack (`Psb::*` SDK, `psb-factory`, `psb-desktop`,
`psb-tui`, and the `psb-svc`/`psb-gateway`/`psbctl` service layer). Zephyr
and imported firmware modules are managed by `west.yml`; C++17 host libraries,
factory/desktop apps, services, and shared web UI live under `host/`, while the
7-stage factory scripts live under `tools/`.

## Layout

```text
applications/   Product-level Zephyr firmware applications
demos/          Temporary firmware bring-up and development applications
boards/         Shared out-of-tree Zephyr board definitions
dts/bindings/   Shared custom devicetree bindings
drivers/        Shared Zephyr drivers
include/        Public headers for shared firmware code
lib/            Shared firmware libraries
host/           Four-Tier C++17 host stack: SDK libs (libs/), factory (factory/), desktop (desktop/), services (services/), and shared web UI (web/)
tools/          7-stage factory bring-up, stress, sweep, and calibration scripts (factory/)
scripts/        Development and flashing helpers
docs/           Guides, specs, plans, and generated design documents
ref/            Human-maintained design references and interface notes
zephyr/         Zephyr module metadata for this repository
```

## Workspace Setup

From the west workspace root, initialize and update this manifest repository in the usual Zephyr workflow:

```sh
west init -l hvb_firmware.git
west update
```

## Builds

### Firmware

Build the product firmware skeleton (board-agnostic — works for any
`jianwei,vc-controller`-based board, e.g. `jw_hvb` or `jw_lvb`):

```sh
west build -b jw_hvb applications/psb_controller
west build -b jw_lvb applications/psb_controller
```

Build the current Modbus RTU smoke demo:

```sh
west build -b jw_hvb demos/modbus_smoke
```

Build the Modbus RTU simulator used for host-tool and new-board bring-up:

```sh
west build -b jw_hvb demos/modbus_sim
```

Use a separate build directory when switching between applications:

```sh
west build -b jw_hvb -d build/psb_controller applications/psb_controller
west build -b jw_hvb -d build/modbus_smoke demos/modbus_smoke
```

### Board SKU / channel-count overlays

Some boards ship in multiple channel-count SKUs from the same DTS base —
e.g. jw_hvb's 2-channel config is the default; a 1-channel BOM population
uses an explicit overlay:

```sh
west build -b jw_hvb applications/psb_controller \
    -- -DEXTRA_DTC_OVERLAY_FILE=boards/jianwei/jw_hvb/jw_hvb_1ch.overlay
```

Channel count is a devicetree build parameter, not a board variant or
hardware revision — see
`docs/adr/005-version-management-and-board-identity.md`
§5 for the full rationale and the mechanical test for when a hardware
change needs a new overlay vs. a new board name vs. a new
`board.yml` revision.

## Flashing and Debugging

See [`docs/guide/flashing-and-debug-guide.md`](docs/guide/flashing-and-debug-guide.md)
for `west flash`/`west debug` with either a J-Link (default) or a
CMSIS-DAP probe such as the Raspberry Pi Debug Probe (`-r openocd`).

### Host Tools, Desktop, and Service

Build desktop & factory deliverables from the `host/` CMake project (binaries emit to `host/bin/`):

```sh
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop -j
ctest --test-dir host/build/linux-desktop --output-on-failure
```

Build the full stack including the central Power Supply Service (`psb-svc`),
stateless HTTP/SSE gateway (`psb-gateway`), and gRPC CLI (`psbctl`) — or use
`--preset linux-service-only` for a lean headless edge SBC build without
WebKit2GTK or FTXUI:

```sh
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j
ctest --test-dir host/build/linux-service --output-on-failure
```

Package distributable Linux and Windows release archives under `host/deploy/`:

```sh
./host/package_release.sh --platform all
```

See [`docs/guide/README.md`](docs/guide/README.md) for the complete documentation
index organized by role (operators, factory technicians, client integrators, and
firmware engineers), and [`docs/guide/build-tools.md`](docs/guide/build-tools.md)
plus [`host/services/psb_svc/README.md`](host/services/psb_svc/README.md) for packaging and
service deployment details.
