# Jianwei Power Supply System — System Diagnosis & Living Engineering Roadmap

**Last Updated:** 2026-12-01  
**Baseline:** `hvb_firmware.git` `main` @ `63ee715` | `raw_uart` @ `f060cbf` (`firmware-v0.92.1-raw-uart`)  
**Workspace Root:** `hvb_wkspc/` (Zephyr v3.7.2 T2 west workspace)

This document serves as both the **systematic codebase/workspace diagnosis** and the **living engineering roadmap** across five dimensions:
1. Workspace & Repository Directory Layout (`hvb_wkspc/` & `hvb_firmware.git/`)
2. Codebase Organization & Build Reproducibility
3. Architecture Design (Embedded Firmware & Host/Service Stack)
4. Test & CI Infrastructure
5. AI Agent & Spec-Driven Workflow

---

## 1. Executive Scorecard

| Dimension | Health | Core Strength | Top Weakpoint |
| --- | --- | --- | --- |
| **Workspace & Repo Hygiene** | **C** | Clean Zephyr T2 separation (`zephyr/`, `modules/`, `.venv/`, `hvb_firmware.git/`) | **~5.8 GB of stale build/twister/deploy clutter** (vs. 19 MB `.git`); unanchored `.gitignore` rules (`build-*`, `*.html`) silently ignore real docs/UI files |
| **Codebase Organization** | **B−** | Clean Zephyr board/driver/lib layout; shared `reg_map.h` wire dictionary | Host/service stack outgrew `tools/`; 7 live `FetchContent` GitHub clones; 103 flat specs/plans without status index |
| **Firmware Architecture** | **A−** | Static build-time composition, single-writer `vc_runtime`, `reg_store` linker catalog | `reg_catalog.h` leaks Zephyr headers to host; $O(N)$ `reg_id_t` scan; capability gates triplicated |
| **Host & Service Architecture** | **B** | Transport-independent `psb_service_core`, write leases, audit trail | `psb-gateway` creates a blocking `GrpcClient` per HTTP request on 2 Drogon I/O threads; regex JSON parser alongside `jsoncpp`; 1,401-LOC `service_runtime.cpp` |
| **Test & CI Infrastructure** | **C+** | Fast unit suites (267 ztest + 302 Catch2) & solid factory HW scripts | **No CI workflow**; `ctest` finds 0 tests; legacy `tests/integration/modbus/` & `tests/README.md` stuck on Protocol v2 / deleted `hvbctrl` |
| **Agent & Spec Workflow** | **B−** | Strong `AGENTS.md` architectural rules & spec-first discipline | **`codebase-memory-mcp` skips 100% of `tools/` C++ code**; `CONTEXT.md` drifted behind `UBIQUITOUS_LANGUAGE.md`; 12+ irrelevant TypeScript/writing skills |

```mermaid
flowchart LR
    subgraph FW["Embedded Firmware (Zephyr v3.7.2)"]
        DRV["Chip Drivers & Channel Providers"] --> VCRT["Domain Runtime (vc_runtime / vc_controller)"]
        VCRT <--> RCAT["Register Catalog (Linker Section)"]
        RCAT <--> MBAD["Modbus / Shell / RS485-Simple Adapters"]
    end

    subgraph HOST["Host & Service Stack (hvb_firmware.git/tools/)"]
        MBCORE["psb_modbus_core (Shared reg_map.h)"]
        SVCCORE["psb_service_core (Bus Owner & Write Leases)"]
        GRPC["psb-svc + psb_service_grpc (Unix Socket)"]
        GW["psb-gateway (Drogon HTTP/SSE)"]
        TUI["psb_demo_cli / tui / factory"]
    end

    MBAD <==>|"RS-485 RTU"| MBCORE
    MBCORE --> TUI
    MBCORE --> SVCCORE
    SVCCORE --> GRPC
    GRPC <-->|"Per-request sync gRPC (!)"| GW
```

---

## 2. Workspace & Repository Directory Audit

### 2.1 Disk & Clutter Breakdown (`7.8 GB` Total Workspace)

- **Parent workspace (`hvb_wkspc/`) — `2.7 GB` outside `hvb_firmware.git`**:
  - **Essential (`~2.28 GB`)**: `zephyr/` (1.2 GB), `modules/` (764 MB), `.venv/` (295 MB), `bootloader/` (17 MB), `.west/` (4 KB).
  - **Stale clutter (`~650 MB` across 31 directories)**:
    - **24 ad-hoc `build*` directories** (`build`, `build_domain`, `build_domain_np`, `build_domain_wt`, `build_hvb_controller`, `build_hvb_controller_new`, `build_jw_lvb`, `build_mb_shell`, `build_modbus`, `build_modbus_adapter_test*`, `build_psb_hvb*`, `build_psb_lvb`, `build_reg_store*`, `build_ss_shell*`, `build_vc_shell*`, `build_vc_state`) — mostly June/July one-off or old worktree (`_wt`) builds.
    - **6 `twister-out*` directories** (`twister-out` .. `twister-out.5`, ~210 MB total) from July 17.
    - **1 empty `worktrees/` directory**.
- **Repository root (`hvb_firmware.git/`) — `5.1 GB` total vs. `19 MB` `.git` + `<30 MB` source/docs**:
  - **Over 98% (`~5.0 GB`) is local build, test, and packaging output**:
    - Host builds: `tools/build/` (**2.0 GB**), `tools/build-service/` (**562 MB**), legacy nested `tools/psb_demo_app/build/` (**470 MB** — explicitly discouraged by `tools/psb_demo_app/README.md`), `tools/build-gui/` (**244 MB**), root `build-tools/` (**304 MB** from July 2).
    - Firmware builds & Twister logs inside repo: `build/` (**839 MB**), `twister-out` .. `twister-out.4` (**435 MB**).
    - Old deploy tarballs: `tools/deploy/` (**127 MB**, including 15+ historical `psb-svc-*-dirty-linux-x86_64` snapshots).
  - **Orphaned / anomalous directories & files in repo root**:
    - `nonexistent/` — empty directory sitting in repo root.
    - `uploads/tmp/` — **258 empty temp subdirectories** (1.1 MB metadata) inside repo root.
    - `tools/ui_scheam.yml` — untracked/stale misspelled YAML file from June 30.
    - **5 overlapping AI/IDE dot-folders** in repo root: `.agents/` (416 KB), `.claude/` (21 MB, holding stale worktree `.claude/worktrees/lvb-board-port`), `.codex/`, `.superpowers/` (816 KB), `.worktrees/`, plus `ai/`.

### 2.2 Critical `.gitignore` Bugs Discovered

1. **Unanchored `build-*` silently hides real documentation (`docs/guide/build-tools.md`)**:
   - [`.gitignore`](../.gitignore) line 4 has `build-*` (without a leading `/`).
   - `git check-ignore -v docs/guide/build-tools.md` confirms `.gitignore:4:build-*` **silently blocks `docs/guide/build-tools.md` from git**, even though [`README.md`](../README.md) line 110 links directly to it! Every GitHub reader or fresh clone gets a broken link.
2. **Unanchored `*.html` silently hides web UI assets**:
   - Line 1 of `.gitignore` has `*.html` (intended for generated Twister/coverage HTML reports), which blocks any new HTML files under `tools/psb_gateway/static/` or `tools/psb_web_demo/` unless `git add -f` is used.

### 2.3 Hardware Documentation & Datasheet Split (`datasheets/` vs. `ref/`)

- Hardware inputs are currently split across **three inconsistent locations**:
  1. `hvb_firmware.git/datasheets/` (gitignored, 7.5 MB — includes original `jw_hvb` PDFs plus new `HV_2CH_MODULE_1V1_REV_B.pdf`, `JW_BME280_BREAKOUT_V2.pdf`, and `bme280.pdf`).
  2. `hvb_firmware.git/ref/jw_hvb/` (tracked Markdown notes + untracked `expansion_port_design.pdf`).
  3. `hvb_firmware.git/ref/jw_lvb/` (tracked `schematic.pdf`, `bom.csv`, `pin-map.csv`, `board-design.md`, plus gitignored `ref/jw_lvb/datasheets/`).
- **Suggested convention**: Organize all board/hardware inputs by **board variant or module** under `ref/<variant_or_module>/`:
  - Keep human/agent-readable Markdown design notes, pin maps, and BOMs **tracked** in `hvb_firmware.git/ref/<board>/` (`jw_hvb/`, `jw_lvb/`, `jw_hvb_rev_b/` or `expansion_bme280/`).
  - Keep large vendor IC datasheet PDFs either in a single workspace-level `hvb_wkspc/datasheets/<board>/` folder (outside git) or gitignored uniformly via `/ref/**/datasheets/` while small, authoritative Jianwei-authored schematics (`HV_2CH_MODULE_1V1_REV_B.pdf`, `JW_BME280_BREAKOUT_V2.pdf`) follow one explicit rule (either tracked via Git LFS / release storage or uniformly gitignored with extracted `.md` design notes committed alongside).
- **Standardize build directory location**: Pick **one** convention — e.g., all Zephyr builds under `hvb_wkspc/build/<target>` (or `hvb_firmware.git/build/<target>`) and all host CMake builds under `hvb_firmware.git/tools/build-<preset>` — and delete the 30+ legacy `build_*`, `build-tools`, `tools/psb_demo_app/build`, and `twister-out.*` folders to reclaim **>4 GB** immediately.

---

## 3. Codebase Organization & Build Reproducibility

1. **Production Services Living Under `tools/`**
   - `tools/` now contains core libraries (`psb_modbus_core`, `psb_service_core`, `psb_service_grpc`), production daemons (`psb-svc`, `psb-gateway`), operator CLI/TUI/GUI apps, and factory scripts. Long-term, grouping deployable host software under `host/` (or `service/` + `tools/`) clarifies architectural status and avoids default indexer exclusions.
2. **Offline-Hostile `FetchContent` & In-Place Source Mutation in `tools/CMakeLists.txt`**
   - [`tools/CMakeLists.txt`](../tools/CMakeLists.txt) clones 7 external GitHub repos (`ModbusLib`, `CLI11`, `toml++`, `FTXUI`, `Catch2`, `jsoncpp`, `Drogon`) at configure time and mutates `ModbusLib` source files in place + symlinks `/usr/x86_64-w64-mingw32` system libraries for MinGW builds.
   - Supporting a local dependency cache (`PSB_DEPS_CACHE_DIR` / vendor archive) avoids manual `_deps` seeding on air-gapped or ARM64 edge SBC targets.
3. **103 Flat Specs & Plans Without Lifecycle Metadata**
   - `docs/superpowers/specs/` (43 files) and `docs/superpowers/plans/` (60 files) mix unstarted plans (such as the two untracked `2026-07-26-cobs-nanopb-*.md` plans), completed plans, and outdated spec headers (`Status: not yet implemented` on shipped features). Moving shipped plans to `docs/superpowers/archive/` and maintaining a short `docs/superpowers/INDEX.md` makes active work obvious.

---

## 4. Architecture Design (Firmware & Host/Service)

1. **`psb-gateway` Thread-Pool Starvation & Per-Request `GrpcClient` Churn**
   - [`gateway_server.cpp`](../tools/psb_gateway/gateway_server.cpp) runs Drogon with **2 I/O threads** (`app.setThreadNum(2)`), constructs a new `psb::svc::GrpcClient` (fresh gRPC channel) on **every HTTP request**, and blocks the Drogon event-loop thread synchronously.
   - `/api/events/stream` blocks a Drogon I/O thread for up to **1,000 ms** (`client.events(after, 50, 1000ms)`) before returning a single batch response. **Two concurrent browser tabs** can stall 100% of `psb-gateway`'s HTTP worker threads for up to 1 second at a time.
2. **Regex JSON Parser (`gateway_request_json.cpp`) Alongside Linked `jsoncpp`**
   - [`gateway_request_json.cpp`](../tools/psb_gateway/gateway_request_json.cpp) enforces a custom regex (`isNarrowJsonObject`) left over from `cpp-httplib`, rejecting valid JSON shapes even though `jsoncpp` is now built and linked for Drogon.
3. **Firmware `reg_catalog.h` Coupling & $O(N)$ Lookup**
   - [`reg_catalog.h`](../include/reg_store/reg_catalog.h) pulls `<zephyr/kernel.h>` and `<zephyr/sys/iterable_sections.h>` into the same header as `reg_id_t`, preventing host C++ tools from sharing `reg_schema.h` directly.
   - [`reg_catalog.c`](../lib/reg_store/reg_catalog.c) `reg_describe(id)` linearly scans all descriptors — fine for Modbus static handles, but $O(N)$ per access (~600+ descriptors on 16-ch boards) for `reg_id_t`-dispatched protocols (shell, COBS+nanopb). Sorting descriptors for `bsearch` ($O(\log N)$) keeps lookup cost negligible.
4. **Triplicated Channel Capability Gates**
   - [`vc_runtime.c`](../lib/voltage_control/vc_runtime.c) documents that per-register `CH_CAP_*` rules are manually duplicated across `vc_runtime.c`, `tools/psb_modbus_core/channel_policy.h`, and `docs/guide/channel-capability-model.md`. Encoding capability masks in `vc_regs.def` collapses this to a single source of truth.
5. **Monolithic `service_runtime.cpp` (1,401 LOC)**
   - [`service_runtime.cpp`](../tools/psb_service_core/service_runtime.cpp) merges topology validation/CRUD, serial bus lifecycle, command dispatch, write-lease checks, and audit logging in one file.

---

## 5. Test & CI Infrastructure

1. **No GitHub Actions / CI Pipeline (`.github/workflows/` Absent)**
   - Non-hardware checks take **<30s total** (`controller_split.sh` <1s, Catch2 <2s, `pytest` <1s, Twister ~22s), yet none run automatically on push/PR.
2. **`ctest` Discovers 0 Tests**
   - [`tools/CMakeLists.txt`](../tools/CMakeLists.txt) builds 5 Catch2 test suites (302 cases / 1,729 assertions) without `enable_testing()` or `catch_discover_tests(...)`.
3. **Bit-Rotted Protocol-v2 Integration Suite & `tests/README.md`**
   - `tests/integration/modbus/smoke.sh` (retired) asserted `Protocol Major = 2` and pre-v3 register offsets (guaranteed failure on v3.3 firmware).
   - [`tests/README.md`](../tests/README.md) previously referenced deleted `hvbctrl` and `tools/modbus_debug_tool/tests`, omitting `west twister`, Catch2, and the working factory hardware suites (`board_test.sh`, `stress_test.py`).
4. **Zephyr `native_posix` Deprecation & Missing Subprocess Lifecycle Tests**
   - `native_posix` is deprecated in Zephyr 3.7 (replaced by `native_sim` in Zephyr 4.x).
   - Adding one end-to-end process test that spawns `psb-svc` + `psb-gateway` and verifies HTTP + `SIGTERM` exit prevents daemon lifecycle regressions.

---

## 6. AI Agent & Spec-Driven Workflow

1. **`codebase-memory-mcp` Skips 100% of `tools/` (0 C++ Files Indexed)**
   - Default filtered graph indexing ignores directories named `tools/`, leaving all C++ host/service code invisible to `search_graph`/`trace_path`. Re-indexing with `mode="full"` immediately fixes this.
2. **Design Source Drift (`CONTEXT.md` vs. `UBIQUITOUS_LANGUAGE.md` vs. `ai/`)**
   - `UBIQUITOUS_LANGUAGE.md` reflects the current `Register Catalog` / `Semantic Register` model (12 occurrences), while `CONTEXT.md` still describes the removed `Domain Snapshot` model (0 occurrences), and `ai/hvb-firmware-spec-driven-development-workflow.md` points to moved `ref/` paths.
3. **Skill Context Bloat in `.agents/skills/`**
   - `.agents/skills/` carries 29 generic skills, including ~12 TypeScript/blogging/Obsidian skills (`migrate-to-shoehorn`, `setup-pre-commit` for Husky/Prettier, `scaffold-exercises`, `writing-*`, `edit-article`, `obsidian-vault`) that waste system-prompt tokens on every turn.
4. **Undocumented `west` Venv Trap**
   - `~/.local/bin/west` lacks `pyelftools` and shadows `hvb_wkspc/.venv/bin/west`. Documenting `../.venv/bin/west` (or adding a root `Makefile`/`justfile`) in `AGENTS.md` saves repeated build failures in new agent sessions.

---

## 7. Living Action Checklist (Prioritized Roadmap)

### Phase 0 — Immediate Workspace, `.gitignore` & Agent Quick Wins (Zero Runtime Risk)
- [x] **Fix `.gitignore` anchoring** in `hvb_firmware.git/.gitignore`: anchored `/build/`, `/build-*`, `/twister-out*`, `/uploads/`, removed unanchored `*.html`, and tracked `docs/guide/build-tools.md`.
- [x] **Clean workspace & repo clutter (~1.8 GB reclaimed while preserving active builds & releases)**:
  - [x] Removed orphaned `hvb_firmware.git/nonexistent/`, `hvb_firmware.git/uploads/`, and stale `tools/ui_scheam.yml`.
  - [x] Pruned merged `.claude/worktrees/lvb-board-port` worktree (`feat/lvb-board-port`) and empty `.worktrees/` / `../worktrees/`.
  - [x] Deleted stale June/July `../build*` (24 dirs), `../twister-out*` (6 dirs), `hvb_firmware.git/twister-out*` (5 dirs), `hvb_firmware.git/build-tools/`, `tools/psb_demo_app/build/` (470 MB), and `-dirty` tarballs in `tools/deploy/`.
- [x] **Unify hardware datasheet & schematic layout**: moved first-party Jianwei schematics (`schematic_rev_a.pdf`, `schematic_1v1_rev_b.pdf`, `bme280_breakout_v2_schematic.pdf`) into tracked `ref/jw_hvb/` alongside updated `board_design.md`, `pin_map.md`, and `bme280_breakout_design.md`; moved third-party IC datasheets into gitignored `ref/jw_hvb/datasheets/*.pdf` with tracked `README.md` (matching `ref/jw_lvb/`); removed root `datasheets/`; standardized in-repo `build/` + `tools/build/<preset>` (`linux-service` preset added).
- [x] **Re-index `codebase-memory-mcp` with `mode="full"`** so all `tools/` C++ targets are searchable in the knowledge graph.
- [x] **Wire `CTest`** (`enable_testing()` + `add_test`) across `tools/CMakeLists.txt` and all 6 Catch2 test suites (`6/6` passing in 0.52s).
- [x] **Sync agent docs & skills**: aligned `CONTEXT.md` with `UBIQUITOUS_LANGUAGE.md`, updated paths in `ai/`, documented `../.venv/bin/west` & `ctest` in `AGENTS.md`, and pruned 10 non-C/C++ TypeScript/writing skills from `.agents/skills/`.

### Phase 1 — Production Hardening & Local Gate Guardrails (Completed)
- [x] **Fix `psb-gateway` concurrency & JSON**: shared one persistent `GrpcClient`, added condition-variable wakeup in `EventRing` + non-blocking unary `GetEvents` RPC + `GatewayEventRelay` (`Drogon::HttpResponse::newAsyncStreamResponse`) so persistent SSE streams block zero Drogon I/O threads, and replaced `gateway_request_json.cpp` regex parsing with strict `jsoncpp`.
- [x] **Two-speed local verification gate (`./check.sh`) & firmware test consolidation** *(chosen over heavy cloud GitHub Actions for solo/small-lab agility)*:
  - [x] Added `./check.sh --quick` (<2s) and `./check.sh` (`--full`, ~25s: `controller_split.sh` + `ctest` + Twister + `jw_hvb`/`jw_lvb` builds).
  - [x] Consolidated 5 identical copies of `vc_channel_stub.c` into `tests/voltage_control/common/vc_channel_stub.c` and merged `vc_shell` + `mb_shell` + `ss_shell` into one `tests/voltage_control/shell/` Zephyr build.
  - [x] Retired dead Protocol-v2 `tests/integration/modbus/`, rewrote `tests/README.md`, and updated `AGENTS.md` with lightweight prototyping & public-seam test rules.
- [x] **Add daemon subprocess lifecycle test**: added `psb_daemon_lifecycle_tests` in CTest spawning real `psb-svc` + `psb-gateway` processes, verifying `/api/health`, auth (`401`/`200`), non-starvation + real-time push across 6 concurrent open SSE streams, and clean `SIGTERM` exit (`0`), plus verified `L3` on `x86_64` IPC and `aarch64` edge SBC with live RS-485 `jw_lvb` + `jw_hvb` hardware.
- [x] **Retire `Superpowers` & clean up spec/plan/ADR discoverability**: replaced `docs/superpowers/` with `docs/guide/` (living specs, with surviving design invariants merged and 3 NVS/Modbus doc bugs fixed), `docs/adr/` (9 numbered Architecture Decision Records `001..009`), `docs/architecture/` (12 as-built PlantUML diagrams with freshly rendered `reg_store` PNGs), `docs/plans/` (self-contained active multi-session plans only — currently the 2 COBS+nanopb plans), `docs/archive/specs/` (34 superseded specs + historical diagrams), and `docs/archive/plans/` (59 completed historical plans); added `tools/AGENTS.md`, `.agents/hooks.json` (`PreToolUse` NVS/west/git guardrails), and `.agents/skills/hw-bench-verify`.

### Phase 2 — Scalability & Next-Gen Architecture Enablers
- [x] **Split `include/reg_store/reg_ids.h`** (Zephyr-free) from `reg_catalog.h` and upgrade `reg_describe()` from $O(N)$ linear scan to $O(\log N)$ sorted `bsearch` (unblocks COBS+nanopb host/firmware sharing and 16-channel scaling).
- [x] **Single-source `CH_CAP_*` register gates** in `include/reg_store/vc_regs.def` so firmware (`vc_runtime.c`) and host (`channel_policy.h`) never drift.
- [x] **Decompose `service_runtime.cpp`** (1,401 LOC → 592 LOC) into focused `service_topology`, `service_audit`, `service_commands`, and `service_runtime` orchestration modules.
- [x] **Offline CMake dependency cache** for `tools/` (`tools/cmake/deps_cache.cmake` + `<WKSPC_ROOT>/.cache/psb-deps` 29 MB source cache, auto-discovered across presets and git worktrees in ~1.5s with zero GitHub clones).
- [x] **Unlock parallel multi-agent `Workspace: "share"` worktrees & hardware port guardrails**:
  - [x] Made `check.sh` resolve `hvb_wkspc/.venv/bin/west` + `ZEPHYR_BASE` via `git rev-parse --git-common-dir`, export `ZEPHYR_EXTRA_MODULES`/`BOARD_ROOT`/`DTS_ROOT`, and added missing `ZEPHYR_EXTRA_MODULES` to `tests/drivers/ads1232/CMakeLists.txt` + `demos/*/CMakeLists.txt`.
  - [x] Scoped all CTest temporary sockets & TOMLs under per-process `mkdtemp("/tmp/psb_t_XXXXXX")` (`tools/psb_modbus_core/test_temp_dir.h`) so concurrent `ctest` runs never collide.
  - [x] Added `/proc/*/fd` serial-port occupancy guard to `.agents/hooks/pre_command_guard.py` and tracked `docs/ENGINEERING_ROADMAP.md` in git (with `hvb_wkspc/ENGINEERING_ROADMAP.md` symlink).
- [x] **Migrate Zephyr unit tests from `native_posix` → `native_sim`** ahead of future Zephyr LTS upgrades.
