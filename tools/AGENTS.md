# tools/AGENTS.md — Host Tools, Factory Pipeline & Service Layer

Scoped rules for C++17 / Python host-side software under `tools/` (inherits repo-wide workflow and terminology from root `../AGENTS.md`).

## Architecture Boundaries
- **`psb_modbus_core/`**: Shared Modbus RTU client, serial-bus session, register metadata (consumes firmware's `../include/reg_store/reg_map.h` and `modbus_view.def` directly — never duplicate register offsets), and shared TOML topology/group configuration rules.
- **`psb_service_core/`**: Transport-independent service runtime owning RS-485 serial buses, board polling, `ServiceWritePolicyGate`, `WriteOwnershipLease`, and command audit records. Must remain free of gRPC or HTTP framework dependencies.
- **`psb_service_grpc/` & `psb_svc/`**: Unix-domain gRPC transport adapter and headless systemd daemon (`psb-svc`).
- **`psb_gateway/`**: Drogon-based HTTP/SSE gateway (`psb-gateway`). Connects to `psb-svc` only through the local gRPC client; never accesses serial ports or Modbus directly, and must call `app.disableSigtermHandling()` so `SIGINT`/`SIGTERM` shut down cleanly.
- **`psb_demo_app/` & `psbctl/`**: Direct-Modbus engineering CLI/TUI/Qt6-GUI (`Topology Authoring Mode`) and local `psb-svc` operator CLI (`Service Runtime Mode`).
- **`factory/`**: Numbered 7-stage manufacturing & calibration sequence (`01_flash` → `07_instrumental_cal`). Never add full-chip erase to post-calibration steps.

## Build & Test Conventions
- **Standard C++17**, `-Wall -Wextra`, static linking (`BUILD_SHARED_LIBS=OFF`), Catch2 v3 for unit tests.
- Keep all CMake build trees inside `tools/build/<preset>` (defined in `tools/CMakePresets.json`); output binaries land in `tools/bin/` and release archives in `tools/deploy/`.
- **Commands** (from repo root):
  - Configure: `cmake --preset linux-service -S tools` (or `linux-release`, `linux-debug`, `linux-gui`, `mingw-release`)
  - Build: `cmake --build tools/build/linux-service -j`
  - Test all 6 Catch2 suites (`~0.5s`): `ctest --test-dir tools/build/linux-service --output-on-failure` (or `../check.sh --quick`)
- When adding a new Catch2 test executable, register it with `add_test(NAME <target> COMMAND <target>)` (avoid `catch_discover_tests`, which breaks MinGW cross-builds) and use `psb::test::tempPath(...)` from `psb_modbus_core/test_temp_dir.h` instead of fixed `/tmp/` paths so concurrent worktree `ctest` runs stay isolated.
- `cmake/deps_cache.cmake` auto-discovers `<WKSPC_ROOT>/.cache/psb-deps` (via `PSB_DEPS_CACHE_DIR` or `git rev-parse --git-common-dir`) so new presets and git worktrees configure offline in ~1–2s without re-cloning GitHub dependencies.
