# AGENTS.md

Jianwei Power Supply System repository: Zephyr RTOS firmware for the voltage
board family plus host-side tools, factory tooling, and the `psb-svc` service
layer. This repo is also a west manifest/application repository in a T2-style
workspace for the embedded firmware portion.

## Guide
- The firmware is to be deployed to resource constraint embedded system, keep this in mind when choosing implementation technology.
- Except for `tools/`, treat this repository as Zephyr-based firmware: code, build structure, board integration, and project composition should follow Zephyr conventions.
- Treat `tools/` as host-side system software: Modbus client core, demo
  CLI/TUI/GUI, factory tooling, packaging, and `psb-svc` service adapters.
  Keep service-core logic transport-independent where specs require it.
- Prefer Zephyr-standard APIs, services, data structures, devicetree, Kconfig, device model, kernel primitives, settings, shell, and protocol facilities where they fit.
- Use devicetree and Kconfig for board variants, feature selection, and build-time composition instead of hard-coded product assumptions.
- Prefer Zephyr static build-time composition over runtime wiring. Move runtime coordination problems into devicetree, Kconfig, static kernel objects, device instances, iterable sections, and linker-defined collections when that keeps the solution simpler and safer.
- For cross-layer seams, prefer statically declared buses, queues, slots, descriptors, and iterable-section records over runtime pointer assignment or dynamic registration, unless runtime lifetime or hot-plug behavior is explicitly required.
- Domain and runtime channel topology must be collected from static build-time sources such as devicetree, Kconfig, device instances, and iterable-section records. Avoid runtime channel wiring, runtime pointer patch-up, and magic macro numbers when topology can be declared statically.
- Keep low-level chip drivers hardware-shaped and policy-free.
- Put product behavior above low-level drivers.
- Keep frontend/protocol translation separate from product behavior.
- Use PRDs and design specs to define observable behavior, not private implementation details.
- Use tests to verify public behavior and stable seams (`reg_store`, protocol adapters, `psb_service_core`), not private helper functions. Reuse `tests/voltage_control/common/vc_channel_stub.c` in firmware tests instead of duplicating stubs or adding overlapping internal `vc_controller_*` suites.
- Match testing ceremony to task scope: for small tweaks, hardware bring-up, and exploratory prototypes, iterate fast with targeted builds/tests (`./check.sh --quick` or a single suite) rather than full spec/TDD ceremony; run the full `./check.sh` gate once before merging/pushing to `main`.

## Spec-Driven Development Workflow

This project follows a spec-driven process. Do not jump from ref docs straight into implementation. Use this sequence:

1. Clarify behavior against `ref/` docs and resolve ambiguities
2. Define domain vocabulary and sync it with `UBIQUITOUS_LANGUAGE.md`
3. Design interfaces and compare alternatives
4. Write design spec / PRD, get approval
5. Split into vertical slices
6. Write implementation plan
7. Implement test-first with Zephyr test targets where hardware is not needed
8. Verify before claiming completion

## Design Sources

- `UBIQUITOUS_LANGUAGE.md` defines canonical terminology.
- `CONTEXT.md` captures current project context and domain notes.
- `docs/superpowers/specs/` contains approved design direction.
- `docs/superpowers/plans/` contains implementation plans derived from specs.
- `ref/` contains authoritative reference behavior and external design inputs.

## Code Conventions

- Zephyr includes use `<zephyr/...>` paths
- SPDX header: `SPDX-License-Identifier: Apache-2.0` (no extra commentary)
- Copyright: `Copyright (c) 2026 Jianwei`
- `CONFIG_*` symbols go in `prj.conf` per application
- Board-level defaults in `boards/jianwei/jw_hvb/jw_hvb_defconfig` and `Kconfig.defconfig`
- Custom devicetree bindings go in `dts/bindings/`
- `zephyr/module.yml` sets `board_root: .` and `dts_root: .` — boards and bindings are discovered from repo root

## Build & Test Environment

- **Two-speed local gate**: `./check.sh --quick` (<2s: architecture guard + host CTest) during iteration; `./check.sh` (~25s: adds Zephyr Twister + `jw_hvb`/`jw_lvb` compile checks) before pushing `main`.
- **Zephyr west virtualenv**: Always invoke `west` from the parent workspace virtualenv (`../.venv/bin/west` with `PATH="$(cd ../.venv/bin && pwd):$PATH"` and `VIRTUAL_ENV="$(cd ../.venv && pwd)"`). Do not rely on a bare global `west` on `PATH`, which may lack `pyelftools` and Zephyr Python packages.
- **Firmware build & unit tests**:
  - `../.venv/bin/west build -b jw_hvb applications/psb_controller` (or `-b jw_lvb`)
  - `../.venv/bin/west twister -p native_posix -T tests/voltage_control`
  - `./tests/architecture/controller_split.sh`
- **Host & service build + unit tests (`tools/`)**:
  - `cmake --preset linux-service -S tools` (writes to `tools/build/linux-service`)
  - `cmake --build tools/build/linux-service -j`
  - `ctest --test-dir tools/build/linux-service --output-on-failure`

## Module Layout

```
applications/     Product firmware apps (each has CMakeLists.txt, prj.conf, src/)
demos/            Bring-up demos (same structure)
boards/jianwei/   Out-of-tree board definitions
dts/bindings/     Custom devicetree bindings
drivers/          Custom Zephyr drivers (add CMakeLists.txt + Kconfig when populated)
lib/              Shared firmware libraries (add CMakeLists.txt + Kconfig when populated)
include/          Public headers for shared code
ref/              Authoritative reference behavior and external design inputs
tests/
docs/
tools/            Host tools, factory tools, Modbus core, service layer, deploy packaging
```
