# AGENTS.md

Jianwei Power Supply System repository: Zephyr RTOS firmware for the voltage-control board family (`jw_hvb`, `jw_lvb`), Four-Tier C++17 host libraries/factory/desktop/services under `host/` (see `host/AGENTS.md`), and 7-stage factory scripts under `tools/`.

## Firmware Architecture Rules
- Target is a resource-constrained embedded MCU — choose static, bounded-memory Zephyr primitives.
- Except for `host/` and `tools/`, follow Zephyr RTOS conventions: devicetree, Kconfig, device model, static kernel objects, iterable linker sections, settings, and shell.
- Use devicetree and Kconfig for board variants, hardware revisions (`board.yml`), channel count overlays, and build-time feature composition instead of hard-coded product assumptions or runtime wiring.
- For cross-layer seams, use statically declared descriptors, queues, and iterable sections (`reg_store`) rather than dynamic registration or runtime pointer patch-up.
- Keep low-level chip drivers (`drivers/dac/`, `drivers/sensor/`) hardware-shaped and policy-free; put product policy in `lib/voltage_control/`; keep protocol frontends (`lib/modbus_adapter/`, `lib/rs485_simple_adapter/`, shells) strictly separate from product policy.
- Never run a full-chip erase (`west flash --erase`, `mass_erase`) on calibrated boards unless explicitly requested — Flash Bank 2 (`0x08100000` on `jw_hvb`) holds NVS calibration coefficients.

## Two-Speed Development & Planning Workflow (`agy`)

Match process ceremony to task scope:

1. **Fast Track** *(bugfixes, `< 50 LOC` tweaks, hardware bring-up, throwaway prototypes)*:
   - Edit directly → verify with targeted build or `./check.sh --quick` (`< 2s`) → commit. **Do not create spec or plan files.**
2. **Spec Track** *(wire protocol changes, HV safety/protection behavior, multi-module features)*:
   - **Clarify**: Resolve ambiguities against `ref/` and `docs/guide/` (use `/grill-me` when requirements or register semantics have open branches) and sync domain terms in `UBIQUITOUS_LANGUAGE.md` + `CONTEXT.md`.
   - **Plan (`/plan` vs. `docs/plans/*.md`)**:
     - **Default to `/plan`** (ephemeral session artifact with UI Proceed gate, zero git clutter) for single-session work (`15 min – 2 hr`).
     - **Use `docs/plans/YYYY-MM-DD-<topic>.md`** only when work crosses sessions, days, or machines. To pause or defer a `/plan` mid-stream, export it to `docs/plans/` with `[x]`/`[ ]` checkboxes.
   - **Implement & Test Public Seams**: Write tests against stable public boundaries (`reg_store`, protocol adapters, `Psb::Core`, `Psb::UiApi`), reusing `tests/voltage_control/common/vc_channel_stub.c` rather than adding overlapping internal `vc_controller_*` suites. Delegate noisy builds/hardware suites via `invoke_subagent`.
   - **Close the Loop (Living Specs & Roadmap)**: Update the relevant living reference in `docs/guide/*.md` *in place* (never append duplicate `YYYY-MM-DD` spec files for existing modules), update `docs/ENGINEERING_ROADMAP.md` (check off completed items, record newly discovered structural debt, refresh Scorecard at milestones), move any finished `docs/plans/<topic>.md` to `docs/archive/plans/`, and run `./check.sh` before pushing `main`.

## Documentation & Design Sources

- `UBIQUITOUS_LANGUAGE.md` & `CONTEXT.md` — canonical domain vocabulary (keep in sync).
- `ref/<board>/` — authoritative schematics, pin maps, and hardware design notes (`datasheets/*.pdf` gitignored, `datasheets/README.md` tracked).
- `docs/ENGINEERING_ROADMAP.md` — **living engineering control tower** (current health scorecard + prioritized cross-cutting backlog answering "what's next?"; links out to `docs/plans/` for active tactical execution rather than duplicating plan steps).
- `docs/guide/` — **living behavioral & protocol specifications** (updated in place).
- `docs/plans/` — **active/paused multi-session implementation plans only** (archived to `docs/archive/plans/` upon completion).
- `docs/adr/` — **numbered Architecture Decision Records** (enduring module boundaries, ownership contracts, and rationale).
- `docs/architecture/` — **as-built architectural diagrams** (`*.puml` + rendered `*.png`).

## Code Conventions

- Zephyr includes use `<zephyr/...>` paths.
- Header: `Copyright (c) 2026 Jianwei` + `SPDX-License-Identifier: Apache-2.0`.
- App-level Kconfig in `applications/<app>/prj.conf`; board defaults in `boards/jianwei/<board>/`; custom bindings in `dts/bindings/` (`zephyr/module.yml` sets `board_root: .` and `dts_root: .`).

## Build & Test Environment

- **Two-speed local gate**:
  - `./check.sh --quick` (`< 2s`: architecture guard + host CTest) during iteration.
  - `./check.sh` (`~15s`: adds Zephyr Twister + `jw_hvb`/`jw_lvb` compile checks) before pushing `main`.
- **Zephyr `west` virtualenv**: Always invoke `../.venv/bin/west` (with `PATH="$(cd ../.venv/bin && pwd):$PATH"` and `VIRTUAL_ENV="$(cd ../.venv && pwd)"`), never a bare global `west` on `PATH` (which lacks `pyelftools`).
  - Build: `../.venv/bin/west build -b jw_hvb -d build/jw_hvb applications/psb_controller` (or `-b jw_lvb`)
  - Unit tests: `../.venv/bin/west twister -p native_sim -T tests/voltage_control -T tests/drivers/ads1232 -O build/twister`

## Module Layout

```text
applications/     Product Zephyr firmware apps (psb_controller)
demos/            Hardware bring-up and Modbus simulation apps
boards/jianwei/   Out-of-tree Zephyr board definitions (jw_hvb, jw_lvb)
dts/bindings/     Custom devicetree bindings
drivers/          Policy-free chip drivers & board channel providers
lib/              Shared firmware libraries (reg_store, voltage_control, modbus_adapter, sys_status, env_monitor)
include/          Public firmware & shared wire headers (reg_store/reg_map.h)
ref/              Board schematics, pin maps, BOMs, and datasheet indexes
tests/            Zephyr unit/seam suites + architecture boundary checks
docs/             guide/ (living specs), adr/ (contracts), architecture/, plans/ (active), archive/
host/             Four-Tier C++17 host stack: SDK libs (libs/), factory (factory/), desktop (desktop/), services (services/), and web UI (web/) (see host/AGENTS.md)
tools/            7-stage factory bring-up, stress, sweep, and calibration pipeline (factory/)
```

## Shared Lab / Bench Infrastructure (`~/.config/xlab-bench/`)

- **Non-secret service inventory:** `../.bench/bench.yml` (under parent `hvb_wkspc/`, symlinked to `~/.config/xlab-bench/bench.yml`) — safe to read for URLs, host aliases, Grafana folder UIDs, and RBAC/read-only constraints.
- **Secrets (NEVER read or print):** `../.bench/credentials.env` (under parent `hvb_wkspc/`, symlinked to `~/.config/xlab-bench/credentials.env`, mode `0600` in a `0700` dir).
  - **Hard rule:** Never read, cat, echo, log, copy, commit, or push `credentials.env` or any secret env var value.
  - **Available env var names** (loaded only at runtime by scripts):
    - Grafana: `MUON_BENCH_GRAFANA_URL`, `MUON_BENCH_GRAFANA_TOKEN`
    - InfluxDB: `MUON_BENCH_INFLUXDB_URL`, `MUON_BENCH_INFLUXDB_ORG`, `MUON_BENCH_INFLUXDB_BUCKET`, `MUON_BENCH_INFLUXDB_USER`, `MUON_BENCH_INFLUXDB_PASSWORD`, `MUON_BENCH_INFLUXDB_TOKEN`
    - MySQL: `MUON_BENCH_MYSQL_HOST`, `MUON_BENCH_MYSQL_PORT`, `MUON_BENCH_MYSQL_USER`, `MUON_BENCH_MYSQL_PASSWORD`
    - MongoDB: `MUON_BENCH_MONGO_URI`, `MUON_BENCH_MONGO_HOST`, `MUON_BENCH_MONGO_PORT`, `MUON_BENCH_MONGO_USER`, `MUON_BENCH_MONGO_PASSWORD`
- **Operational constraints:**
  - Treat MySQL, MongoDB, and production Grafana folders as **strictly read-only** unless explicitly authorized.
  - Grafana token (`muon_demo`) has `Org Viewer` globally and `Edit` only inside folder `muon-platform-demo` (`uid: ag6fhuc3jmayoa`).
- **How scripts should load credentials:**
  - In shell: verify `stat -L` permissions (`0700` dir / `0600` file), then `set -a; source ../.bench/credentials.env; set +a` without echoing values.
  - In Python: check `stat.S_IMODE(Path("../.bench/credentials.env").stat().st_mode) & 0o077 == 0` and parse `KEY=VALUE` into `os.environ` or a local dict without logging values.
