---
name: psb-instrument-ui
description: >-
  Scientific-instrument UI/UX design system, HV safety ergonomics, and frontend
  stack rules for Jianwei Power Supply System web interfaces (psb-desktop,
  psb-gateway). Activate before designing, building, or reviewing any web UI,
  telemetry chart, histogram, or control surface in this repository.
---

# PSB Scientific Instrument UI Skill

Governs the shared web-based monitoring, control, and burn-in analysis interface in `host/web/`, embedded into both `psb-desktop` (Tier 2 standalone WebView) and `psb-gateway` (Tier 3 service Web UI).

## 1. How UI Skills Compose in This Workspace

Execute in this order when building or modifying web UI:
1. **`psb-instrument-ui` (this skill)**: Domain safety invariants, `Normal` vs `Debug & Export` mode split, telemetry typography, and [references/tokens.md](references/tokens.md) color/trace palette.
2. **`modern-web-guidance`**: Query Baseline HTML/CSS/JS APIs (`<dialog>`, Popover API, CSS Grid/`subgrid`, Container Queries, `light-dark()`) before inventing custom widgets.
3. **`impeccable`** (`~/.gemini/config/skills/impeccable/SKILL.md`): Treat `host/web/` (`psb-desktop` / `psb-gateway`) strictly as an **`Operate` / `Read` surface** — ambition shows as **precision, clarity, and restraint**, never marketing/landing-page theatrics. Read its `reference/craft-floor.md` before UI edits and run `detect` / `audit` / `polish` before shipping.
4. **`web-design-guidelines`** (`~/.gemini/config/skills/web-design-guidelines/SKILL.md`): Final `file:line` compliance pass (`tabular-nums`, `:focus-visible`, semantic landmarks, accessible labels).

## 2. Mode Hierarchy: Normal Operation vs. Debug & Export

Keep the default operator surface calm, uncluttered, and legible across a lab bench:

- **Normal Operation Mode (Default)**:
  - **Physical units only**: Voltage in `V` (Protocol v4.0 dynamic `voltageUnitExp`: `0.001 V` = `1 mV` on v4 boards, `0.1 V` on legacy v3); current auto-scaled from firmware `Current Unit Exp` (`1 pA/LSB` → `nA` `3` dec / `µA` / `mA` on `jw_hvb` v4, `0.1 nA/LSB` on v3; `1 µA/LSB` → `µA` / `mA` `3` dec / `A` on `jw_lvb` v4, `1 mA/LSB` on v3); environment in `°C`, `%RH`, `hPa`.
  - **Safe primary controls only**: Configured target voltage setter, `Enable` (ramp up), `Graceful Disable` (ramp down), board/group selector, time-window presets (`5m`, `1h`, `6h`, `24h`, `7d`, `Live`), `Ctrl+K` Search & Locate anomaly bar, and top-bar `GLOBAL HV ALL-OFF`.
  - **Synchronized visual core**: Stacked `uPlot` `V(t)`, `I(t)`, and collapsible `Env(t)` panels (`[min, max]` spark envelope + average line + overview minimap brush) paired with active-window `V` ripple and `I` leakage histograms ($\mu, \sigma, \text{min}, \text{max}, P_{99}$).
- **Debug & Export Mode (Explicit Toggle / Drawer)**:
  - Houses raw register integers/hex, DAC codes, `k / k_exp / b` calibration coefficients, decoded `CH_STATUS` / `FAULT_CAUSE` / `EXT_ENV_STATUS` bitmasks, ramp-rate & current-protection (`OCP`) configuration, `EXT_ENV_POLL_INTERVAL`, bus latency/error counters, command audit log, remote InfluxDB push lag/cursor health, and 1-click `CSV / JSONL / SQLite` exports.
  - Switching modes **must not unmount or reset** the live `uPlot` canvas or active zoom window.

## 3. Non-Negotiable HV & Hardware Safety Ergonomics

1. **Never rely on color alone for state**: Every channel/board state (`OFF`, `RAMPING`, `ARMED / HV ON`, `FAULT`, `MEAS STALE`, `OFFLINE`) must combine a distinct **icon/shape + uppercase text pill + semantic border/fill**.
2. **Modal confirmation for HV energization & large steps**:
   - Enabling an HV output (`jw_hvb` `0–2000 V`) or stepping target voltage by `|ΔV| >= 50 V` must open a native modal `<dialog>` (`dialog.showModal()`).
   - Display board/channel alias, `V_current → V_target (ΔV)`, and active current-protection state.
   - **Place `autofocus` strictly on `Cancel`** so an accidental `Enter` keystroke can never energize high voltage; reset `dialog.returnValue = ''` on close.
3. **Always-reachable `GLOBAL HV ALL-OFF`**:
   - Pinned in the top-right instrument bar on every view.
   - Single click immediately dispatches graceful ramp-down (`DISABLE_GRACEFUL`) across all active channels without modal friction; a secondary explicit `[popover]` menu exposes immediate `EMERGENCY KILL` (`DISABLE_IMMEDIATE`) cutoff.
4. **Truthful staleness & offline rendering**:
   - When `CH_STATUS & 0x0040` (`MEASUREMENT_STALE`) is set or a board goes `OFFLINE`, dim stale numeric readouts, badge `STALE` / `OFFLINE` prominently, and break (`null`-gap) `uPlot` series across disconnected intervals rather than drawing misleading straight lines across outages.

## 4. Precision Telemetry Typography & Visual Craft

- **Zero layout jitter at 1–10 Hz**: Apply `font-variant-numeric: tabular-nums lining-nums` and fixed decimal places (`+1400.0 V`, `-0.10 nA`, `1013.2 hPa`) on every live readout, table cell, tooltip, and axis label. Reserve fixed `min-width` (`ch` units) so sign changes (`+`/`-`) never shift adjacent controls.
- **Whisper-quiet chrome, high-contrast data**:
  - Use 1px hairline borders and subtle surface lightness steps (oscilloscope dark `#080c14` / `#0f1623` and daylight lab light `#f3f5f9` / `#ffffff` via `light-dark()` — see [references/tokens.md](references/tokens.md)) instead of heavy drop shadows, glass-blur overload, or decorative gradients.
  - Keep animations strictly functional (`<= 150 ms` `ease-out` opacity/transform on drawers/dialogs; **zero** spring/bounce transitions; `animation: false` on live chart ticks).
- **Micro-spark envelope fidelity**: When rendering downsampled historical data (`> 1` sample/pixel), always render the `[min, max]` shaded band behind the `avg` trace so 1-second HV micro-sparks (`450 nA` spikes) remain visually unmistakable even on a 7-day or 30-day overview.

## 5. Stack & Air-Gapped Single-Binary Discipline

- **Frontend stack**: `Preact` + `@preact/signals` + TypeScript/JSX + `uPlot` + native modular CSS custom properties (no Tailwind, no runtime CSS-in-JS, no heavy widget libraries).
- **100% air-gapped**: Zero external CDN URLs (no Google Fonts CDN, unpkg, or remote icons — use crisp inline SVG icons and system UI/monospace font stacks with optional local WOFF2).
- **Deterministic C++ embedding**: Pack `host/web/dist/` via `host/web/pack_assets.py` (`gzip -9`, `mtime=0`, SHA-256 `ETag`) into `host/libs/psb_ui_api/embedded_assets.h` so `psb-desktop` and `psb-gateway` deploy as self-contained binaries while supporting `--static-dir` on `psb-gateway` during UI iteration.
