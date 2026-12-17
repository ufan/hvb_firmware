# `psb-cal` Production Calibration TUI, Unified `psb-*` Naming & Three-Doc Calibration Suite Plan

**Status:** Completed (2026-12-17)  
**Created:** 2026-12-17  
**Scope:** Tier 0 (`Psb::Calibration`), Tier 1 (`host/factory/` → `psb-cal` + `psb-factory`), Tier 2 (`psb-tui` alias cleanup), `tools/factory/`, `ref/jw_hvb/cal_fixture_design.md`, and `docs/guide/` (EN + ZH)

---

## 1. Confirmed Design Decisions (`/grill-me` Summary)

1. **Unified `psb-*` Tool Naming & Alias Retirement:**
   - **`psb-cal`** (`psb-cal.exe` on Windows): **New** full-screen FTXUI guided calibration & QC TUI for batch factory operators (placed in Tier 1 `host/factory/psb_cal/`).
   - **`psb-factory`** (`psb-factory.exe`): Expert engineering tool (`psb-factory repl` interactive Cisco-style REPL, `psb-factory cli` one-shot script CLI).
   - **`psb-tui` / `psb-desktop`**: Tier 2 daily monitoring TUI / WebView GUI.
   - **`psb-svc` / `psb-gateway` / `psbctl`**: Tier 3 headless service stack.
   - **`tools/factory/*.py`**: Retained as expert/CI automation scripts (`jw_hvb_cal.py`, `jw_hvb_selfcal.py`, `jw_lvb_calibrate.py`).
   - **Retire legacy underscore aliases outright:** Remove `psb_factory_tui`, `psb_demo_cli`, and `psb_demo_tui` symlinks/copies everywhere (`CMakeLists.txt`, `package_release.sh`, `tools/factory/*.sh`, docs), and rename `docs/guide/demo-tui-guide.md` (+ `zh/`) → `docs/guide/psb-tui-guide.md` (+ `zh/`).
2. **Implementation Stack & Architecture Boundaries ([ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md)):**
   - **C++17 + `FTXUI` + `Psb::Core` + `Psb::Calibration` + `CLI11`** inside Tier 1 (`host/factory/`), preserving the invariant that `Psb::Calibration` is linked **exclusively** by Tier 1 (`controller_split.sh`).
   - Compiles statically to standalone Linux `psb-cal` and zero-dependency MinGW Windows `psb-cal.exe` (no Python required on factory stations). Keep `linux-service-only` edge SBC preset lean (`BUILD_FACTORY_TUI=OFF` when `BUILD_DESKTOP_TUI=OFF`, while keeping `psb-factory` CLI/REPL enabled).
   - SCPI DMM communication implemented via native POSIX/Winsock TCP sockets (`scpi://<ip>:5025`), cross-platform USB (`usb` / `usbtmc://auto`: Linux `/dev/usbtmc*` raw character device + Windows runtime `LoadLibraryA("visa64.dll")` & direct inbox `WinUSB` IVI-6.2 12-byte USBTMC framing), `serial://<port>` USB-RS232/CDC, and manual operator fallback.
3. **Dedicated Calibration Fixture (`JW_HVB_CAL_FIXTURE`) & Per-Channel Flow:**
   - Hardware specification recorded in [`ref/jw_hvb/cal_fixture_design.md`](../../ref/jw_hvb/cal_fixture_design.md) (4 mm shrouded HV jacks `J_HI0/J_GND0`, `J_HI1/J_GND1` routed to isolated `GND1`, plus HV load switches/shorting plugs `SW_LOAD0` `1 GΩ` / `SW_LOAD1` `2 GΩ`).
   - **`jw_hvb` Per-Channel Guided Flow (逐通道完成流):**
     1. `CH0`: Confirm `SW_LOAD0`/`SW_LOAD1` OPEN, plug HDM3065 into `J_HI0` & `J_GND0` → automated `CH0 Step 1 (meas-v)` sweep + reverse ramp-down to `0 V OFF` + commit `v_cal_*`.
     2. `CH0`: Unplug HDM3065 (software verifies DMM reads `< 5 V`) → automated `CH0 Step 2` unloaded `out` + `i_cal_b` sweep (preserving `0.1%` `R26` `i_cal_k = 14901 × 10⁻⁶`) + reverse ramp-down + commit.
     3. `CH1`: Plug HDM3065 into `J_HI1` & `J_GND1` → automated `CH1 Step 1 (meas-v)` + reverse ramp-down + commit.
     4. `CH1`: Unplug HDM3065 (verify `< 5 V`) → automated `CH1 Step 2` unloaded `out` + `i_cal_b` + commit.
     5. **Automated Closed-Loop Self-Test (完整闭环自检)** — see §1.5 below.
4. **Dual Board & Dual Mode Coverage:**
   - Auto-detects `jw_hvb` (`VARIANT_ID=1`, Rev A/B) and `jw_lvb` (`VARIANT_ID=2`, 10 channels).
   - Supports both **仪器校准 (Instrumental Calibration)** and **自校准 (Self-Calibration)** modes (`jw_lvb` auto-selects official 10-ch unloaded relay-ON Hall zero-offset self-cal; `jw_hvb` offers both modes).
   - Both modes share **one unified PDF report format**, distinguishing `"仪器校准"` vs. `"自校准"` cleanly in the `"校准方式"` metadata field (no extra warning watermarks).
5. **Closed-Loop Self-Test & `合格 (PASS)` / `不合格 (FAIL)` Verdict:**
   - After NVS commit, `psb-cal` automatically runs:
     1. **Soft Reboot + NVS Persistence Readback:** resets board, verifies uptime reset, and asserts all committed calibration registers match Flash Bank 2 NVS bit-for-bit and `MEASUREMENT_STALE == 0`.
     2. **Normal-Mode Functional Verification:** for `jw_hvb` instrumental cal, prompts operator to engage `SW_LOAD0` (`1 GΩ`) & `SW_LOAD1` (`2 GΩ`) and verifies Normal-mode target voltage tracking + load current linearity (`±7%`); for `jw_hvb` self-cal / `jw_lvb` self-cal, verifies Normal-mode channel voltages & zero-load currents within tolerance.
     3. **Safe Zero Discharge Verification:** confirms all outputs disabled (`Output Enable == No`) and discharged near `0 V`.
   - Displays a high-contrast full-width green **`合格 (PASS)`** or red **`不合格 (FAIL)`** banner with per-check breakdown, supports **single-channel re-test**, and allows exporting `FAIL` PDF reports with failure details for rework routing.
6. **Batch Station Loop & Single-Page A4 Stamping PDF:**
   - Persists station settings (serial port, baud, slave ID, DMM URI, operator ID, fixture ID, silkscreen labels, output directory) to `cal_station.toml` (`platform_paths`).
   - Supports barcode-scanner input / manual input / auto-incrementing Board SN, one-key **"下一块板 (Next Board)"** continuous loop without restarting `psb-cal`, and appends every run to `batch_ledger.csv` for QC yield tracking.
   - Exports a **strict single-page A4 portrait PDF** (Chinese primary with concise English abbreviations, zero stapling/骑缝章 required) + companion `.json` raw record:
     1. Title header + prominent `合格 / PASS` or `不合格 / FAIL` stamp badge
     2. Board SN, variant/rev/FW/protocol, onboard `SHT31` / `BME280` ambient `T/RH`, calibration method (`仪器校准` / `自校准`), fixture ID, and reference DMM `*IDN?` model/SN
     3. Before/After coefficient & closed-loop self-test summary table
     4. Vector residual & load-linearity plots
     5. Bottom physical signature & stamp block (`校准员签字 / 复核签字 / 质检专用章 / 日期`)
7. **Three-Way Calibration Documentation Split (EN + ZH):**
   - `docs/guide/psb-cal-guide.md` (+ `zh/psb-cal-guide.zh.md`): Zero-formula production operator SOP (fixture diagram, wizard steps, PASS/FAIL handling, printing & stamping).
   - `docs/guide/calibration-theory.md` (+ `zh/calibration-theory.zh.md`): Three-axis linear math (`k × 10^exp + b`), `jw_hvb` `LO → GND1` (`R26`/`D1` TVS) & `25.12 MΩ` droop physics, `i_cal_k` 4-method analysis, `jw_lvb` relay-ON ACS712 zero-offset physics, and `HDM3065-2000V-50A` specifications.
   - `docs/guide/psb-factory-reference.md` (+ `zh/psb-factory-reference.zh.md`): Expert `psb-factory repl` / `psb-factory cli` reference and `tools/factory/*.py` automation scripts.

---

## 2. Phased Implementation Checklist

### Phase 0 — Architecture-to-Code Gate: C++17 PDF Library Evaluation (`tech-stack-evaluation`)
- [x] **Stage 1 (`search_web`)**: Survey actively maintained C/C++17 PDF generation libraries supporting UTF-8 CJK TrueType fonts, vector line/rect/curve drawing, permissive license (MIT/Apache-2.0/Zlib/BSD), and zero-DLL static MinGW `x86_64-w64-mingw32` cross-compilation (`PDF-Writer`/`PDFHummus`, `libharu`/`libhpdf`, `nanopdf`, `PoDoFo`).
- [x] **Stage 2 (Scratch Prototype & MinGW Verification)**: Verified CMake build, CJK `.ttf`/`.otf`/`.ttc` subsetting on Ubuntu Linux & Windows fonts, vector residual plot rendering, single-page A4 layout fidelity, `pdffonts`/`pdftotext`, and `x86_64-w64-mingw32-objdump` zero non-stock DLL dependency check.
- [x] **Stage 3 (`P1 > P2 > P3` Confirmation)**: User confirmed Layer 1 **`P1` = `galkahana/PDF-Writer` (`v4.9.2`, commit `d62cb5c`)** behind `ICalReportExporter`, Layer 2 **Option B** (`NotoSansSC-{Regular,Bold}.otf` + `OFL-LICENSE.txt` bundled under `fonts/` alongside OS CJK font discovery with FreeType glyph pre-flight + `.json`/`.md` fail-safe), and cross-platform **`HDM3065` USB port connection support**; offline assets staged in `.cache/psb-deps`.

### Phase 1 — Unified `psb-*` Naming & Legacy Alias Retirement
- [x] Remove `psb_demo_cli` and `psb_factory_tui` post-build symlinks/copies and custom targets from `host/factory/CMakeLists.txt` (update `factory_dispatch.cpp` / help text to clean `psb-factory repl` & `psb-factory cli`, plus unit tests in `host/factory/tests/`).
- [x] Remove `psb_demo_tui` post-build symlink/copy from `host/desktop/psb_tui/CMakeLists.txt`.
- [x] Update `tools/factory/` scripts (`02_bringup/factory_bringup.sh`, `03_feature_test/board_test.sh`, `05_sweep_test/dac_sweep_test.sh`) and `host/package_release.sh` to invoke `psb-factory cli`, `psb-factory`, and `psb-tui` directly (and package `psb-cal` / `psb-cal.exe` once Phase 3 lands).
- [x] Rename `docs/guide/demo-tui-guide.md` → `docs/guide/psb-tui-guide.md` and `docs/guide/zh/demo-tui-guide.zh.md` → `docs/guide/zh/psb-tui-guide.zh.md`, updating all internal links, `UBIQUITOUS_LANGUAGE.md`, `CONTEXT.md`, `AGENTS.md`, and `host/AGENTS.md`.
- [x] Verify `./check.sh --quick` passes cleanly.

### Phase 2 — `Psb::Calibration` Workflow, SCPI (LAN + USB + Serial) & Self-Test Engine (`host/libs/psb_calibration/`)
- [x] Add DMM backend interface (`IDmmClient`: `ScpiTcpDmmClient` POSIX/Winsock `:5025` with `SENS:VOLT:DC:RANG?` `2000 V` verification + `< 5 V` disconnect guard, cross-platform `UsbtmcDmmClient` for Linux `/dev/usbtmc*` auto-discovery & Windows runtime `visa64.dll` + inbox `WinUSB` IVI-6.2 USBTMC, `ScpiSerialDmmClient` `serial://` USB-RS232/CDC, and `ManualDmmClient`, plus `tools/factory/07_instrumental_cal/jw_hvb_cal.py` Linux/Windows `usb` / `usbtmc://auto` & `serial://` upgrade).
- [x] Add structured calibration & closed-loop self-test workflows in `Psb::Calibration`:
  - [x] `jw_hvb` 2-step instrumental workflow (`meas-v` → disconnect check → unloaded `out` + `i_cal_b` with real-load guard & sanity bounds on `k`/`b`, keeping `i_cal_k = 14901`).
  - [x] `jw_hvb` fallback self-cal workflow (`meas-v` + unloaded `i_cal_b`).
  - [x] `jw_lvb` official 10-channel relay-ON unloaded `i_cal_b` workflow.
  - [x] Closed-loop self-test runner: soft reboot (`SYS_PARAM_ACTION = 255`) + NVS register readback + `jw_hvb` Normal-mode `1 GΩ`/`2 GΩ` voltage/current verification (or `jw_lvb` 10-channel voltage/zero-current check) + safe `0 V OFF` discharge gate.
- [x] Add Catch2 unit tests (`host/libs/psb_calibration/tests/`) with mock `PsbBoardSession`, USBTMC framing vector tests, and mock SCPI socket covering happy paths, `-1.57%` / `-3.85%` droop cancellation, probe-disconnect / wrong-wiring sanity rejection, stepped reverse ramp-down on abort, and FAIL report data capture.

### Phase 3 — `psb-cal` FTXUI Production Wizard, Batch Ledger & Single-Page A4 PDF (`host/factory/psb_cal/`)
- [x] Add `BUILD_FACTORY_TUI` CMake option (ON on `linux-service`, `linux-desktop`, `mingw-release`; OFF on `linux-service-only`) building `host/bin/psb-cal` (`psb-cal.exe`) and staging Option B SIL OFL fonts (`fonts/NotoSansSC-{Regular,Bold}.otf`, `fonts/OFL-LICENSE.txt`) alongside executables and release archives.
- [x] Implement `CalStationConfig` (`cal_station.toml` persistence for port/baud/slave, DMM URI incl. `usb`/`usbtmc://auto`/`scpi://`/`serial://`/`manual`, operator, fixture ID, silkscreen labels `J_HI0/J_GND0/SW_LOAD0/...`, report output dir, font path override, last SN prefix/counter).
- [x] Build FTXUI full-screen wizard screens:
  - [x] **Screen 1 — Station & Board Entry:** Auto-probe connected board (`jw_hvb` Rev A/B vs `jw_lvb`, FW, SHT31/BME280 ambient T/RH) & DMM (`*IDN?`, supporting LAN SCPI, USBTMC auto-discovery, USB-RS232 serial, or manual), mode selector (`仪器校准` / `自校准`), barcode/manual/auto-increment Board SN input.
  - [x] **Screen 2 — Guided Fixture Steps & Live Progress:** ASCII/box diagram highlighting exact fixture jacks/switches (`J_HI0`, `J_GND0`, `SW_LOAD0`), HV active warning banner, live progress bar, real-time DAC/ADC/DMM table, and `Esc` emergency safe ramp-down abort.
  - [x] **Screen 3 — Closed-Loop Self-Test & `合格` / `不合格` Verdict:** Big green `合格 (PASS)` / red `不合格 (FAIL)` banner, check-by-check breakdown, **"重测单通道 (Retry Channel)"**, **"导出/重印 PDF (Export PDF)"**, and **"下一块板 (Next Board)"** one-key loop.
- [x] Implement single-page A4 PDF certificate renderer (`PDF-Writer` behind `ICalReportExporter` with OS + bundled `NotoSansSC` FreeType glyph pre-flight & width-measured wrapping) + `.json`/`.md` fail-safe + `batch_ledger.csv` append writer.
- [x] Verify native Linux build, Catch2 tests, MinGW static `psb-cal.exe` build (`verify_windows_dlls`), `package_release.sh`, and live bench smoke test on `jw_hvb@B` + `HDM3065` (LAN + USB) (`/dev/ttyACM2` + `192.168.101.9:5025`) and `jw_lvb`.

### Phase 4 — Three-Way Calibration Documentation Split (EN + ZH) & Final Gate
- [x] Create `docs/guide/psb-cal-guide.md` + `docs/guide/zh/psb-cal-guide.zh.md` (operator SOP, including Linux `udev` rule and Windows VISA/Zadig `HDM3065` USB setup notes).
- [x] Create `docs/guide/calibration-theory.md` + `docs/guide/zh/calibration-theory.zh.md` (principles, circuit caveats, `HDM3065` specs).
- [x] Create `docs/guide/psb-factory-reference.md` + `docs/guide/zh/psb-factory-reference.zh.md` (`psb-factory repl/cli` & `tools/factory/*.py`), removing the retired `calibration-guide.md` (+ `zh/`) and updating all cross-references (`docs/guide/README.md`, `docs/guide/factory-procedures.md` + `zh/`, `docs/USER_GUIDE.md`, `tools/factory/*/README.md`).
- [x] Update `docs/ENGINEERING_ROADMAP.md`, archive completed plan to `docs/archive/plans/`, and pass full `./check.sh`.
