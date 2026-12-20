# Test Tools — Jianwei Voltage-Control Boards

An inventory of the verification scripts, test suites, and simulator apps across
the repository whose job is validating firmware or host-tool behavior, rather
than being an operator application itself (`psb-desktop`, `psb-tui`, `psb-calib`,
`psb-factory`, `psb-svc` / `psb-gateway` /
`psbctl` — see [`build-tools.md`](build-tools.md) for those). For the full 4-tier test pyramid
(`L0..L3`), hardware rig topologies, and local `tests/bench.local.md` inventory
setup, see [`../../tests/README.md`](../../tests/README.md).

| Tool | Location | Answers | Needs real hardware? |
|---|---|---|---|
| `./check.sh` | Repo root | Does the whole repository pass architecture guards, all host/service CTest suites, Zephyr Twister unit tests, and `jw_hvb`/`jw_lvb` compile checks? | No |
| Host CTest (`psb_*_tests`) | `host/**/tests/` (`ctest --test-dir host/build/linux-service`) | Do `Psb::Core`, `Psb::Store`, `Psb::Calibration`, `Psb::UiApi`, `psb-factory`, `psb-calib`, `psb-tui`, `psb-desktop`, `Psb::ServiceGrpc`, `psbctl`, `psb-gateway`, and the `find_package(Psb)` SDK behave correctly in isolation? | No (mock virtual boards / UDS sockets / Xvfb) |
| `demos/modbus_sim` | `demos/modbus_sim/` | Can host tools, `psb-desktop`, `psb-svc`, or `psb-gateway` exercise the full Modbus RTU v3.4 register catalog with noisy synthetic V/I telemetry without energizing real HV stages? | MCU dev board only (no HV stage) |
| `board_test.sh` | `tools/factory/03_feature_test/` | Does `psb-factory cli`'s whole command surface and capability-gating logic work against this board, right now? | Yes |
| `factory_bringup.sh` | `tools/factory/02_bringup/` | Does this uncalibrated board come up at its true, clean factory-default state after a firmware change? | Yes (+ SWD: J-Link or CMSIS-DAP) |
| `dac_sweep_test.sh` | `tools/factory/05_sweep_test/` | Is DAC output linear across its range, and what's the raw-ADC-vs-DAC-code fit per channel? | Yes (`jw_hvb`) |
| `stress_test.py` | `tools/factory/04_stress_test/` | Is Modbus communication fast/reliable enough — deadtime, blocking time, throughput? | Yes |

**Quick picks:**
- Iterating on firmware/host code and want a `<2s` sanity gate → `./check.sh --quick`
- Ready to push `main` and want the full offline gate (`~15–25s`) → `./check.sh`
- Changed `host/` C++ code and want all 13 CTest suites directly → `ctest --test-dir host/build/linux-service --output-on-failure`
- Testing host dashboards/services against real UART/RS-485 framing without live high voltage → flash `demos/modbus_sim`
- Just changed firmware or a host tool, want a fast live-board pass/fail sanity check → `board_test.sh`
- Bringing up a brand-new board and need to verify clean Kconfig defaults (wipes NVS!) → `factory_bringup.sh`
- Characterizing or sanity-checking DAC/ADC linearity, or generating a calibration-fit report → `dac_sweep_test.sh`
- Gating CI on Modbus timing, or running a technician-facing QA pass → `stress_test.py`

---

## `./check.sh` — two-speed offline verification gate

Single entry-point script at the repository root combining architecture boundary
checks, host/service CTest suites, Zephyr Twister unit suites, and target board
compile checks:

```bash
./check.sh --quick   # <2s: tests/architecture/controller_split.sh + host/service CTest
./check.sh           # ~15–25s: --quick + Zephyr Twister (native_sim) + jw_hvb & jw_lvb builds
```

Use `./check.sh --quick` during rapid edit-test loops and full `./check.sh`
before pushing to `main`.

## `board_test.sh` — end-to-end CLI/capability test

Drives the compiled `psb-factory` binary (`cli` mode) itself — every subcommand, the
same way an operator would type them — against a live board over Modbus
RTU. Variant-agnostic by construction: channel count and every per-channel
`CH_CAP_*` flag are discovered at runtime, so the same script covers
`jw_hvb`, `jw_lvb`, and any future variant unmodified.

```bash
tools/factory/03_feature_test/board_test.sh --port /dev/ttyUSB0
```

Phase 0 connectivity, Phase 1 system-level commands (`info`, `status`,
`monitor`, ...), Phase 2 per-channel tests (config round trips,
capability-gated rejections, the always-on safety invariant). All
per-channel writes are same-value round trips — read the current value,
write it back, verify unchanged — so it never changes configured behavior.
Full details, flags (`--read-only`, `--exercise-outputs`, `--assert-fresh`,
...), and the safety model: [`../../tools/factory/03_feature_test/README.md`](../../tools/factory/03_feature_test/README.md).

## `factory_bringup.sh` — deterministic clean bring-up

A plain `west flash` only programs the application image — the NVS
partition holding persisted config/calibration is deliberately outside that
region so it survives field updates. During bring-up that means a reflash
can silently leave a channel at whatever an earlier test session left it
at, indistinguishable from a genuine factory-default boot. This wraps
`west flash --erase` (mass-erases the NVS partition too) + a settle delay +
`board_test.sh --assert-fresh` (which checks live values against documented
Kconfig defaults, not just self-consistency) into one command:

```bash
tools/factory/02_bringup/factory_bringup.sh --build-dir build/jw_lvb --port /dev/ttyUSB0
```

> **Warning:** Because `factory_bringup.sh` runs `west flash --erase`, it wipes
> Flash Bank 2 NVS calibration (`vc/chN/cal`). Only run it on uncalibrated boards
> or when intentionally resetting a board to pre-calibration state.

See [`../../tools/factory/03_feature_test/README.md`](../../tools/factory/03_feature_test/README.md#clean-bring-up)
for flags, and
[`../archive/plans/2026-07-16-board-lifecycle-state-management.md`](../archive/plans/2026-07-16-board-lifecycle-state-management.md)
for the broader board-lifecycle-state roadmap this is the first step of.

### Alternative debug probe: CMSIS-DAP / OpenOCD

J-Link is the default flash/debug runner for both `jw_hvb` and `jw_lvb`; a
generic CMSIS-DAP probe (e.g. the Raspberry Pi Debug Probe) is also
available via `-r openocd` when a J-Link isn't on the bench:

```bash
tools/factory/02_bringup/factory_bringup.sh --runner openocd --build-dir build/jw_lvb --port /dev/ttyACM0
```

Full host setup, wiring, flashing, and gdb-debugging instructions:
[`flashing-and-debug-guide.md`](flashing-and-debug-guide.md).

## `dac_sweep_test.sh` — DAC linearity characterization

Sweeps every DAC-capable channel through a fixed set of DAC codes, sampling
raw ADC voltage/current at each point, and fits each supported axis against
DAC code via ordinary least squares (slope, intercept, R²) — an engineering
characterization tool, not a calibration-writing one (it enters Calibration
Mode to sample but never writes coefficients, commits, or saves to NVS).

```bash
tools/factory/05_sweep_test/dac_sweep_test.sh --port /dev/ttyUSB0
```

Requires `gnuplot` (`pngcairo` support) for the report's plots. Has its own
hardware-free self-test (`tools/factory/05_sweep_test/tests/test_dac_sweep_test.sh`,
against a mock `psb-factory`) for changes to the script itself. Full
details: [`../../tools/factory/05_sweep_test/README.md`](../../tools/factory/05_sweep_test/README.md).

## `stress_test.py` — Modbus timing and throughput

Two modes against real hardware: `--mode ci` (fast, single-channel,
exit-code driven, meant for a CI gate on every commit) and `--mode qa`
(broader, technician-facing pass). Measures deadtime, blocking time, and
throughput, not just correctness. Full details, register tables, and report
format: [`stress-test.md`](stress-test.md).

## Host CTest suites (`psb_*_tests` & SDK/desktop self-tests)

Catch2 v3 unit/integration test suites plus SDK consumer and headless WebView
self-tests covering all four host tiers — no hardware or physical serial port needed:

- `psb_sdk_consumer_test` (`host/tests/sdk_consumer/`) — installs `PsbSdk` to a staging prefix and compiles/links an external `find_package(Psb)` consumer
- `psb_core_tests` (`host/libs/psb_core/tests/`) — register map/scale constants, calibration parsing, `PsbSerialBus`/`PsbBoardSession` read/write batching, `BusScheduler`, `ServiceRuntime`, `ServiceWritePolicyGate`, `WriteOwnershipLease`, RBAC, topology TOML rules
- `psb_store_tests` (`host/libs/psb_store/tests/`) — SQLite WAL & `:memory:` ingestion/rollups/retention/pruning, async HTTP/1.1 `InfluxPushSink`, `StoreRuntimeAttachment`, OpenMetrics rendering
- `psb_calibration_tests` (`host/libs/psb_calibration/tests/`) — OLS linear fit math, sweep runner, stepped HV ramp-down safety
- `psb_ui_api_tests` (`host/libs/psb_ui_api/tests/`) — `PsbUiDispatcher`, `InProcessUiBackend`, embedded asset serving, lease-exempt `all-off`
- `psb_factory_tests` (`host/factory/tests/`) — `psb-factory` dispatch and CLI/REPL verification
- `psb_calib_tests` (`host/factory/psb_calib/tests/`) — `CalStationConfig` TOML, `batch_ledger.csv` escaping, single-page A4 `PDF-Writer` certificates (`jw_hvb`/`jw_lvb` PASS/FAIL), and `.json`/`.md` fail-safe
- `psb_tui_tests` (`host/desktop/psb_tui/tests/`) — TUI formatting, capability status policy, Modbus settings helpers, widget & wizard scan logic
- `psb_desktop_self_test` (`host/desktop/psb_desktop/`) — headless WebView bridge (`origin=psb://app`, `window.psbInvoke`, `/api/bootstrap`, `/api/health`) and zero-INET-socket audit
- `psb_service_grpc_tests` (`host/libs/psb_service_grpc/tests/`) — UDS/TCP gRPC server/client round-trips, pre-dispatch auth guard, and `SIGKILL` subchannel recovery
- `psbctl_tests` (`host/services/psbctl/tests/`) — `jsoncpp` JSON output formatting
- `psb_gateway_tests` (`host/services/psb_gateway/tests/`) — gateway config, `GrpcUiBackend`, operator auth, HTTP/SSE handlers, and `/api/calibration/*` `HTTP 501` isolation
- `psb_daemon_lifecycle_tests` (`host/services/psb_gateway/tests/`, Linux) — real `psb-svc` + `psb-gateway` subprocess startup and clean `SIGINT`/`SIGTERM` shutdown

Build with the `linux-service` preset (see [`build-tools.md`](build-tools.md))
and run all 13 suites via `ctest`:

```bash
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j
ctest --test-dir host/build/linux-service --output-on-failure
```

(In non-service builds such as `linux-desktop` or `linux-debug`, `ctest` runs
the 9 Tier 0–2 suites; in `linux-service-only`, `ctest` runs the 10 headless suites.)

## `demos/modbus_sim` — hardware-free HV Modbus RTU simulator

Zephyr demo firmware (`demos/modbus_sim/`, see
[`../adr/001-production-vs-simulator-split.md`](../adr/001-production-vs-simulator-split.md))
that boots the real `vc_runtime` / `reg_store` / `modbus_adapter` stack and
periodically injects synthetic voltage/current samples with randomized noise via
`vc_channel_buffer_publish_voltage()` and `vc_channel_buffer_publish_current()`.
Flash onto an unpopulated MCU board when developing `psb-tui`, `psb-svc`,
or `psb-gateway` over a real RS-485 link without energizing high-voltage power
stages:

```bash
../.venv/bin/west build -b jw_hvb -d build/modbus_sim demos/modbus_sim
../.venv/bin/west flash -d build/modbus_sim
```

---

## Related docs

- [`build-tools.md`](build-tools.md) — building the host applications these tools drive or link against
- [`flashing-and-debug-guide.md`](flashing-and-debug-guide.md) — getting firmware onto the board in the first place (J-Link or CMSIS-DAP/OpenOCD), which every real-hardware tool here assumes has already happened
- [`psb-calib-guide.md`](psb-calib-guide.md) — production factory calibration SOP (`psb-calib`, `JW_HVB_CAL_FIXTURE`, PASS/FAIL A4 PDF certificates)
- [`calibration-theory.md`](calibration-theory.md) — calibration math, `LO → GND1` physics, `HDM3065` specs, and NVS persistence
- [`psb-factory-reference.md`](psb-factory-reference.md) — expert `psb-factory repl/cli` & `tools/factory/*.py` reference
- [`channel-capability-model.md`](channel-capability-model.md) — the `CH_CAP_*` semantics `board_test.sh`'s capability-branch checks verify against
- [`modbus-reference.md`](modbus-reference.md) — the wire protocol every one of these tools ultimately speaks
