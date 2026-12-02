# host/AGENTS.md — Host Libraries, Services & Interactive Apps

Scoped rules for C++17 host-side software under `host/` (inherits repo-wide workflow and terminology from root `../AGENTS.md`; factory scripts and `psb_web_demo/` live in `../tools/`).

## Architecture Boundaries
- **`libs/psb_modbus_core/`**: Shared Modbus RTU client, serial-bus session, register metadata (consumes firmware's `../include/reg_store/reg_map.h` and `modbus_view.def` directly — never duplicate register offsets), and shared TOML topology/group configuration rules.
- **`libs/psb_service_core/`**: Transport-independent service runtime owning RS-485 serial buses, board polling, `ServiceWritePolicyGate`, `WriteOwnershipLease`, and command audit records. Must remain free of gRPC or HTTP framework dependencies.
- **`libs/psb_service_grpc/` & `services/psb_svc/`**: Unix-domain gRPC transport adapter and headless systemd daemon (`psb-svc`).
- **`services/psb_gateway/`**: Drogon-based HTTP/SSE gateway (`psb-gateway`). Connects to `psb-svc` only through the local gRPC client; never accesses serial ports or Modbus directly, and must call `app.disableSigtermHandling()` so `SIGINT`/`SIGTERM` shut down cleanly.
- **`services/psbctl/`**: Local `psb-svc` operator CLI (`Service Runtime Mode`).
- **`apps/psb_demo_app/`**: Direct-Modbus engineering CLI/TUI/Qt6-GUI (`Topology Authoring Mode`, gated by `BUILD_APPS`).
- **`apps/psb_factory_tool/`**: Instrumental calibration REPL/GUI (`psb_factory_tui` / `psb_factory_gui`, gated by `BUILD_FACTORY`), paired with the 7-stage factory script pipeline in `../tools/factory/` (`01_flash` → `07_instrumental_cal`). Never add full-chip erase to post-calibration steps.
- **`apps/shared_qml/`**: Shared QML assets for Qt6 GUIs (`PSB_SHARED_QML_DIR`).

## Build & Test Conventions
- **Standard C++17**, `-Wall -Wextra`, static linking (`BUILD_SHARED_LIBS=OFF`), Catch2 v3 for unit tests.
- Keep all CMake build trees inside `host/build/<preset>` (defined in `host/CMakePresets.json`); output binaries land in `host/bin/` and release archives in `host/deploy/`.
- **Commands** (from repo root):
  - Configure: `cmake --preset linux-service -S host` (full suite) or `cmake --preset linux-service-only -S host` (lean headless edge SBC build: `BUILD_SERVICE=ON`, `BUILD_APPS=OFF`, `BUILD_FACTORY=OFF`, `BUILD_GUI=OFF` — skips `FTXUI`, `daniele77cli`, and Qt6). Other presets: `linux-release`, `linux-debug`, `linux-gui`, `win-release`, `mingw-release`.
  - Build: `cmake --build host/build/linux-service -j`
  - Test all 7 Catch2 suites (`~0.5s`): `ctest --test-dir host/build/linux-service --output-on-failure` (or `./check.sh --quick`)
- When adding a new Catch2 test executable, register it with `add_test(NAME <target> COMMAND <target>)` (avoid `catch_discover_tests`, which breaks MinGW cross-builds) and use `psb::test::tempPath(...)` from `libs/psb_modbus_core/test_temp_dir.h` instead of fixed `/tmp/` paths so concurrent worktree `ctest` runs stay isolated.
- `cmake/deps_cache.cmake` auto-discovers `<WKSPC_ROOT>/.cache/psb-deps` (via `PSB_DEPS_CACHE_DIR` or `git rev-parse --git-common-dir`) so new presets and git worktrees configure offline in ~1–2s without re-cloning GitHub dependencies.
