# Changelog

Every tagged release point across this repo's independently-versioned
components — firmware (`firmware-vX.Y.Z`) and each host tool
(`<tool-name>-vX.Y.Z`) — plus the legacy whole-repo tags that predate that
scheme. See
[`docs/guide/version-management-guide.md`](docs/guide/version-management-guide.md)
for what these tags mean and how to cut a new one.

**Keep this file current**: add a row every time a new tag is cut, in the
same commit/PR as the tag itself. Newest first.

| Tag | Date | Component | Highlights |
|---|---|---|---|
| `psb-cal-v1.0.0`, `psb-desktop-v2.0.0`, `psb-tui-v2.0.0`, `psb-factory-v2.0.0`, `psb-svc-v2.0.0`, `psb-gateway-v2.0.0`, `psbctl-v2.0.0` | 2026-12-19 | Host stack (Protocol v4.0) | Breaking Protocol v3→v4 migration: native 32-bit `1 mV` / `1 pA` (`jw_hvb`) & `1 µA` (`jw_lvb`) wire precision, 9-digit `uint32_t` calibration triples, normal-mode 24-bit `RAW_ADC_*` telemetry & `tools/analysis/` drift suite, InfluxDB config UI, web UI multi-curve toggles / aligned datetime axes / `%RH ↔ VP (hPa)` mode. First release of Tier 1 `psb-cal` production calibration wizard (`FTXUI` + `PDF-Writer` single-page A4 certificates + cross-platform `HDM3065` LAN/USBTMC/VISA/WinUSB/Serial DMM support) and unified `psb-*` naming (retired legacy aliases). |
| `firmware-v0.94.0` | 2026-12-19 | Firmware | Protocol v4.0 release: native 32-bit `HI/LO` precision (`CH_BLOCK_SIZE` `40→64`, `SYS_VOLTAGE_UNIT_EXP = -3`, `SYS_CURRENT_UNIT_EXP = -12` on `jw_hvb` / `-6` on `jw_lvb`, `FC16` 9-digit calibration triples, `'VC'` NVS envelope header), normal-mode 24-bit `RAW_ADC_*` exposure, `SHT31` single-shot + 3-strike fault hysteresis & `BME280` dry-gas `h < 0` underflow clamp, and HV safety hardening (`5 s` STM32 `IWDG`, boot/fatal/reset shutoff, `CONFIG_ARM_MPU` + stack protection, atomic 32-bit `word_latch` mutex/expiry, `VC_FAULT_STALE`, `apply_gain` overflow guard, `ads1232` sync MUX `DRDY` flush, deferred logging + board-scoped `sys_status` stack bump). |
| `psb-desktop-v1.0.0`, `psb-tui-v1.0.0`, `psb-factory-v1.0.0`, `psb-svc-v1.0.0`, `psb-gateway-v1.0.0`, `psbctl-v1.0.0` | 2026-12-10 | Host stack (Four-Tier SDK & apps) | Four-Tier C++17 architecture ([ADR 010](docs/adr/010-four-tier-host-architecture-and-sdk.md)): installable Tier 0 SDK (`Psb::Core`, Drogon-free `Psb::Store`, `Psb::Calibration`, `Psb::UiApi` via `find_package(Psb)`), consolidated Tier 1 `psb-factory` (`psb_demo_cli`/`psb_factory_tui` compat aliases), zero-port Tier 2 `psb-desktop` (`WebKit2GTK-4.1` / `ICoreWebView2` + HV close guard) & SQLite-free `psb-tui`, and Tier 3 HTTP-free `psb-svc` + stateless `psb-gateway` (gRPC subchannel pool, dual UDS/TCP auth, lease-exempt `AllOutputsOff`) + `psbctl` sharing `host/web/` UI. Retired `psb-monitor`, `tools/psb_web_demo`, and Qt6 GUIs (`host/apps/`). |
| `firmware-v0.93.0` | 2026-12-10 | Firmware | Protocol v3.4 release: portable `reg_ids.h` + ROM-sorted $O(\log N)$ `reg_describe()`, single-source `CH_CAP_*` gates, standalone `lib/env_monitor/` (`BME280` `I2C3`, deferred-init, NVS poll interval), sensor-agnostic `lib/sys_status/`, `jw_hvb@A`/`@B` board revisions, dedicated `ads1232_wq` + per-bit `irq_lock`, UART IRQ preemption & timer phase staggering, and `MEASUREMENT_STALE` reporting. |
| `psb_monitor-v1.0.0` | 2026-12-10 | Host tool (retired) | Initial standalone `psb-monitor` web server with multi-board topology, rack/metric-overlay UI, SQLite WAL retention, and InfluxDB v2 push (superseded by `psb-desktop` and `psb-svc` + `psb-gateway`). |
| `psb_demo_tui-v1.3.0` | 2026-07-24 | Host tool | Core-backed message center for action-scoped status/log policy; TUI board and group status bars now clear stale warning/error messages on new actions while preserving message history, with GUI status adapter wired through the same core mechanism. |
| `psb_modbus_core-v1.0.0` | 2026-07-24 | Host library | First explicit core-library tag, covering topology/group configuration services and the new action-scoped `MessageCenter` used by TUI/GUI status handling. |
| `psb_demo_tui-v1.2.0` | 2026-07-24 | Host tool | Core-backed topology/group rules and CLI endpoint resolution, TUI test split from core tests, architecture diagrams, board menu cleanup: nickname identity, connected channel/variant summary, and duplicate mode/save controls removed from the board menu. |
| `psb_demo_tui-v1.1.0` | 2026-07-23 | Host tool | Topology/group workflow release: dedicated app menu bar and sidebar polish, topology switching fixes, group-channel naming rules, alias sync between board and group views, group wizard channel picker, readable uptime, minimum-width guard, updated TUI guide. |
| `firmware-v0.92.0` | 2026-07-19 | Firmware | First release under the new scheme. Version management contract implemented: `FW_VERSION` now real SemVer (sourced from this tag family at build time), new `BOARD_HW_REVISION` register, protocol 3.2→3.3, `jw_hvb_1ch.overlay` for 1-channel BOM populations. |
| `psb_demo_tui-v1.0.0` | 2026-07-19 | Host tool | First independently-tagged release. Variant/family/revision display, real SemVer firmware-version display, protocol compat-check (refuses to connect on mismatch, via the shared `PsbModbusClient`). |
| `psb_demo_cli-v1.0.0` | 2026-07-19 | Host tool | Same as `psb_demo_tui-v1.0.0` (shared `psb_modbus_core` changes). |
| `psb_factory_tui-v1.0.0` | 2026-07-19 | Host tool | Same as `psb_demo_tui-v1.0.0`. |
| `v0.91` | 2026-07-18 | Legacy whole-repo | jw_lvb board bring-up (hardware fixes, current calibration, ch5 default-off policy, zero-offset tool); `hvb_*`→`psb_*` host-tool rename; protocol v3.1 (calibration gain as decimal mantissa×10^exp); `jw_hvb_selfcal` no-instrument calibration tool. Predates the new tag scheme — left as a historical marker, never retagged. |
| `v0.90` | 2026-07-03 | Legacy whole-repo | Pre-release baseline. FW version `0x00000001`, protocol `3.0`. Software/repo release point only, not itself a firmware or protocol bump. Predates the new tag scheme. |

For anything not in this table (e.g. exactly which commit first shipped
protocol 3.2), `git log -S <symbol> -- <file>` against the real source is
authoritative — this file only promises to track tagged release points,
not to reconstruct untagged history.
