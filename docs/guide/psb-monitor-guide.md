# PSB Monitor User Guide

A complete operator and deployment guide for `psb-monitor`, the standalone HTTP/SSE telemetry server, burn-in recorder, and embedded web UI for Jianwei Power Supply System boards (`jw_hvb` and `jw_lvb`) over Modbus RTU / RS-485.

> **Scope:** `psb-monitor` is built for live laboratory operation, multi-board monitoring, and long-running burn-in data collection. For factory ADC/DAC calibration, see [`calibration-guide.md`](calibration-guide.md). For firmware operating modes and protection/recovery semantics, see [`operating-mode-guide.md`](operating-mode-guide.md).

---

## 1. Overview & Key Features

`psb-monitor` compiles into a **single self-contained native binary** with zero runtime dependencies — no external web server, no database server, no Python/Node runtime, and no gRPC/Protobuf daemon required.

- **Embedded Web UI & Live SSE Telemetry**: Serves a scientific-instrument web interface directly from the binary and streams live 1 Hz updates over Server-Sent Events (SSE) with automatic reconnection.
- **Full `jw_hvb` & `jw_lvb` Support**: Automatically adapts to board capabilities — high-voltage DAC channels (`V_set`, ramp rates, nA current readout), low-voltage switchable or fixed-output channels (mA current readout), on-board `SHT31` temperature/humidity sensors, and external `BME280` environmental sensors.
- **Local SQLite WAL History**: Persists 1 Hz raw samples (`channel_samples`, `board_samples`) alongside 1-minute downsampled rollups (`channel_rollup_1m`) and audit/fault events (`service_events`) in SQLite WAL mode, with configurable automatic retention and pruning.
- **Optional InfluxDB v2 Store-and-Forward Sink**: Continuously pushes recorded samples to a remote InfluxDB v2 server (`POST /api/v2/write?precision=ms`) tracked by a durable `sample_id` cursor, plus an OpenMetrics `/metrics` endpoint for Prometheus scraping.
- **Zero-Config Multi-Board Topology**: Launch with no serial flags and discover ports, scan shared RS-485 buses, rename boards, and organize cross-board operator channel groups directly in the browser.

---

## 2. Quick Start — Linux

### 2.1 Unpack the release archive

```bash
tar -xzf psb-monitor-<version>-linux-x86_64.tar.gz
cd psb-monitor-<version>-linux-x86_64
```

### 2.2 Grant serial port permissions

On Debian/Ubuntu and most Linux distributions, USB-to-RS485 adapters (`/dev/ttyUSB*`) and USB CDC-ACM ports (`/dev/ttyACM*`) belong to the `dialout` group:

```bash
sudo usermod -aG dialout "$USER"
```

Log out and log back in (or start a new login shell) for the group membership to take effect.

### 2.3 Launch `psb-monitor`

**Zero-config launch (recommended for first run):**

```bash
./bin/psb-monitor --listen 0.0.0.0:8080
```

Open `http://127.0.0.1:8080` (or `http://<host-ip>:8080` from another machine on the LAN) in a modern browser, then switch to the **Topology** tab (§4) to scan ports and add boards.

**Config-file launch (recommended for permanent benches / burn-in rigs):**

Copy the sample configuration [`psb-monitor.toml.example`](../../host/services/psb_monitor/psb-monitor.toml.example), edit it to match your setup, and launch with `--config`:

```bash
cp psb-monitor.toml.example psb-monitor.toml
./bin/psb-monitor --config psb-monitor.toml
```

**Single-board CLI quick start (no config file needed):**

```bash
./bin/psb-monitor --port /dev/ttyUSB0 --slave 1 --board jw_hvb --listen 0.0.0.0:8080
```

### 2.4 Remote LAN & SSH tunnel access

- **Direct LAN access**: Start with `--listen 0.0.0.0:8080` and browse to `http://<bench-host-ip>:8080`. Ensure your host firewall permits inbound TCP `8080` if needed.
- **Encrypted SSH tunnel (recommended when binding to loopback only)**:
  1. On the bench host, bind strictly to localhost:
     ```bash
     ./bin/psb-monitor --listen 127.0.0.1:8080
     ```
  2. From your laptop or workstation, forward port `8080`:
     ```bash
     ssh -N -L 8080:127.0.0.1:8080 user@<bench-host>
     ```
  3. Open `http://127.0.0.1:8080` locally.

---

## 3. Quick Start — Windows

### 3.1 Unpack the release archive

Extract `psb-monitor-<version>-win-x86_64.zip` to a writable folder (for example, `C:\Tools\psb-monitor\`), so `psb-monitor.exe` can create its SQLite database (`psb_monitor.sqlite`) and topology file (`topology.toml`) alongside it.

### 3.2 Launch `psb-monitor`

- **Double-click launcher**: Double-click `start_psb_monitor.bat` in the extracted folder. A console window opens showing the active HTTP URL and SQLite database path; leave this window open while monitoring.
- **PowerShell / Command Prompt**:
  ```powershell
  .\psb-monitor.exe --listen 127.0.0.1:8080
  ```
  Or with a configuration file:
  ```powershell
  .\psb-monitor.exe --config .\psb-monitor.toml
  ```

Open `http://127.0.0.1:8080` in Chrome, Edge, or Firefox.

### 3.3 Identify `COM` ports

You can discover connected USB-to-RS485 / USB-Serial adapters in either of two ways:

1. **In the Web UI (fastest)**: Open the **Topology** tab and click **Refresh Ports** to list all detected `COM*` ports directly.
2. **In Windows Device Manager**: Open **Device Manager → Ports (COM & LPT)** and note the assigned `COMn` number (for example, `COM3` or `COM12`).

### 3.4 Windows Defender Firewall (LAN access)

When binding to `--listen 0.0.0.0:8080` so other computers on your lab network can view the dashboard, Windows Defender Firewall will prompt the first time `psb-monitor.exe` opens the socket. Allow access on **Private networks** (or add an inbound TCP rule for port `8080` scoped to your lab subnet). If you only access the UI from the same PC, keep `--listen 127.0.0.1:8080` so no firewall exception is required.

---

## 4. Multi-Board Topology & Channel Grouping (`Topology` tab)

Click **Topology** in the top navigation bar to manage serial buses, Modbus boards, channel aliases, and cross-board operator groups without restarting `psb-monitor`.

### 4.1 Port discovery & live shared-bus RS-485 scanning

- **Port discovery**: Enumerates active serial devices (`/dev/ttyACM*`, `/dev/ttyUSB*` on Linux; `COM*` on Windows).
- **Live RS-485 bus scanning**: Select a serial port and baud rate (default `115200`) to probe Modbus slave IDs **`1..16`**. Scanning is serialized through the active bus worker so **live 1 Hz telemetry recording on already-online boards is not interrupted** while new slaves are discovered.

### 4.2 Adding, editing, renaming, and staging boards

- **Add discovered boards**: Click any discovered slave from the scan results to add it to the topology immediately.
- **Manual offline staging**: You can pre-configure a bus and board (port, baud rate, slave ID, nickname) even when hardware is disconnected; `psb-monitor` keeps the board in the topology and brings it online automatically once powered and connected.
- **Renaming boards safely**: Renaming a board's nickname updates the live topology, all group references, and the underlying SQLite telemetry rows — **historical samples and rollups are preserved across board renames**.
- **Per-channel aliases**: Assign human-readable labels (such as `Cathode`, `Anode`, `Guard`) to individual channels (`CH0`, `CH1`, …). Aliases propagate across the left rack, charts, compare views, and control drawer.

### 4.3 Operator Channel Groups & persistent topology TOML

- **Operator Channel Groups**: Create logical groups that combine channels from one or more physical boards (for example, grouping `hvb-left/CH0` and `hvb-right/CH1` into a `Detector A` group). A group is a view over existing hardware channels and does not duplicate polling.
- **Automatic persistence**: Every topology and group edit is saved automatically to the resolved topology file:
  - Explicit `--topology <path>` / `topology_path` when configured.
  - Otherwise auto-saved beside the SQLite database: `topology.toml` when using the default `psb_monitor.sqlite`, or `<db_stem>.topology.toml` for custom database filenames.
- **TOML Export & Import**: Use the **Export TOML** and **Import TOML** actions in the **Topology** tab to back up, share, or migrate topologies across benches (compatible with `psb_demo_tui`, `psb_demo_cli`, and `psb-svc`).

---

## 5. Operation Mode

**Operation** is the default view for live monitoring, historical inspection, and safe output control.

```
┌──────────────────────────────────────────────────────────────────────────────┐
│ Top Bar: Mode [Operation | Expert | Topology] · Time [5m 1h 6h 24h 7d | Live]│
├──────────────┬──────────────────────────────────────────────────┬────────────┤
│ Left Rack    │ Main Telemetry Canvas                            │ [CONTROLS] │
│ (Groups /    │  • 1-CH Detail  OR  Compare (N)                  │ Collapsible│
│  Buses)      │  • Synchronized V / I / Env charts               │ Right      │
│              │  • 7-Day Overview + drag/resize brush            │ Drawer     │
├──────────────┴──────────────────────────────────────────────────┴────────────┤
│ Bottom Status Bar: SQLite · InfluxDB · Env · Distributions · Anomalies · Debug│
└──────────────────────────────────────────────────────────────────────────────┘
```

### 5.1 Left Group & Board Rack

- **Groups vs. Buses view**: Switch between operator **Groups** and physical **Buses / Boards**. Clicking a group or board scopes the workspace (including `ALL-ON / ALL-OFF` bulk actions) to that selection.
- **Semantic left status rail**: Each channel row displays a color-coded vertical status rail on its left edge for at-a-glance state recognition:
  - **Emerald (green)**: Output **ON** and settled.
  - **Violet**: **Ramping** toward target voltage.
  - **Red**: **Fault** active (e.g., over-current trip, hardware/interlock fault, stale comms).
  - **Slate (gray)**: Output **OFF** / idle.
- **Inline sparklines**:
  - Use the global rack sparkline selector to switch all rows between **`I`** (current), **`V`** (voltage), or **`V+I`** (dual overlay).
  - **Click any individual sparkline** to cycle that specific channel's sparkline mode independently.
- **Pinning channels for comparison**:
  - Click the **Pin (`👁`)** icon on any channel row to add or remove it from the pinned comparison set.
  - Use the two-way **`Pin All` / `Unpin`** toggle on a board or group header to pin every channel in that scope at once, or clear all pins in one click.

### 5.2 `1-CH Detail` & `Compare (N)` Modes

Switch between single-channel deep inspection and multi-channel comparison using the mode tabs above the plot canvas:

#### `1-CH Detail`
- **Synchronized plots**: Displays time-aligned **Voltage** and **Current** plots for the active channel, plus capability-gated **On-Board SHT31** (temperature & humidity) and **External BME280** (temperature, humidity, pressure) plots when toggled from the bottom status bar.
- **Y-Axis scaling**: Toggle between **Auto** (tight fit to the visible window) and **Fixed** (stable full-scale/manual bounds) per pane.
- **On-canvas crosshair readouts**: Hover anywhere on a chart to inspect exact synchronized timestamps and values directly on the canvas across all panes.
- **7-Day Overview timeline**: Located beneath the main charts, showing a 7-day trend strip with:
  - **Drag / resize brush**: Drag the selection window or pull its left/right handles to zoom into any historical interval (pauses live follow; click **Live** in the top bar to resume).
  - **`Skip Ramps` spike markers**: Highlights anomalous current spikes while optionally suppressing normal ramp-up/ramp-down transients so real discharge or leakage events stand out.

#### `Compare (N)`
Available whenever one or more channels are pinned (`👁`):

- **By Channel**: Renders a synchronized **V + I** chart deck for each pinned channel stacked vertically, ideal for side-by-side tracking of individual channels.
- **By Metric**: Overlays all pinned channels onto configurable metric panes:
  - **`Voltage`** and **`Current`** panes, with **automatic HV / LV dual-axis scaling** when high-voltage (`jw_hvb`, V / nA) and low-voltage (`jw_lvb`, V / mA) channels are pinned together.
  - Capability-gated **`Temp`**, **`Humidity`**, and **`Pressure`** overlay panes when any pinned board reports environmental telemetry.
- **7-Day Overview channel selector**: Choose which pinned channel drives the 7-Day Overview strip and spike markers while scrubbing all comparison panes together.

### 5.3 Right Collapsible Control Drawer

- **Collapsed by default** to maximize chart area; click the **`CONTROLS`** edge tab on the right side of the canvas to expand or collapse it at any time.
- **Context-aware cards**:
  - In **`1-CH Detail`**, shows controls for the currently selected channel.
  - In **`Compare (N)`**, shows controls for **all pinned channels** together.
- **Safety-gated channel controls**:
  - **`V_set`**: Target output voltage (DAC channels).
  - **`I-Limit`**: Over-current protection threshold in the board's native current unit (`nA` on `jw_hvb`, `mA` on `jw_lvb`).
  - **`Enable` / `Disable` / `Kill`**: Graceful enable, graceful ramp-down disable, and immediate hard shutoff (`Kill`), with confirmation prompts for hazardous HV actions.
- **Scoped `GLOBAL ALL-ON / ALL-OFF`**: Bulk output controls strictly scoped to the currently active **Board** or **Group**, displaying a pre-flight summary of target voltages and current limits before executing.

---

## 6. Expert Mode

Switch to the **Expert** tab in the top navigation bar to configure persistent board and channel firmware policies.

- **Board Startup & System Policy**:
  - **Working Mode** (`Normal` vs. `Automatic`) and **Startup Policy** (`Load NVS Config` vs. `Factory Default`).
  - System-level NVS `Save` / `Load` and Modbus next-boot settings (slave address, baud rate).
  - *Caution*: Board-level factory reset erases all NVS keys including factory calibration coefficients (`vc/chN/cal`). Use per-channel reset when you only want to reset operational channel settings.
- **Per-Channel Ramp Settings**: Configure **Ramp-Up** and **Ramp-Down** rates (V/s) for DAC channels, or startup enable state for switchable fixed-voltage channels.
- **Over-Current Protection Policy**: Configure current **Limit**, **Protection Mode** (`Apply-Action`, `FlagOnly`, `Disabled`), **Protection Action** (graceful disable vs. immediate kill), and explicit **Clear Active Fault** / **Clear Fault History** controls.
- **Fault Recovery Policy**: Configure **Recovery Policy** (`ManualLatch`, `AutoRetry`, `AutoDerate`, `NeverRetry`), retry window, max retries, cooldown delay, derate step, and recovery band, plus per-channel NVS **Save / Load / Factory**.

See [`operating-mode-guide.md`](operating-mode-guide.md) for the full firmware state machine behind each setting.

---

## 7. Analysis Drawers & Data Management (Bottom Status Bar)

The bottom status bar provides continuous health telemetry on the left and expandable analysis/diagnostic drawers on the right, plus a Dark/Light theme toggle.

### 7.1 SQLite Retention & Pruning

Click the bottom-left **`SQLite · <size> · <samples> · 7d/90d`** button (or open **`Debug → Databases & Sync`**) to inspect database size, sample counts, and retention policy:

| Setting | Default | Scope |
|---|---|---|
| `raw_retention_days` | `7` | 1 Hz raw telemetry (`channel_samples` & `board_samples`). Set `0` for unlimited. |
| `rollup_retention_days` | `90` | 1-minute rollups (`channel_rollup_1m`) and audit/fault events (`service_events`). Set `0` for unlimited. |

- `psb-monitor` runs periodic pruning automatically (10 s after startup, then hourly) and never deletes raw rows that have not yet been pushed to a configured InfluxDB sink.
- Click **`Prune & Compact Now`** to immediately enforce updated retention windows and reclaim disk space.

### 7.2 Distributions Drawer

Click **`Distributions`** in the bottom-right status bar to inspect statistical histograms over the currently visible time window:

- **Tabbed views**:
  - **`Voltage & Current`** (always available)
  - **`On-Board SHT31`** (shown when the active board reports on-board temperature/humidity)
  - **`External BME280`** (shown when the active board reports external environmental telemetry)
- **Summary statistics**: Displays mean (**`μ`**), standard deviation (**`σ`**), 99th percentile (**`P99`**), and peak-to-peak (**`Pk-Pk`**) / maximum (**`Max`**) for each series in the selected window.

### 7.3 Anomalies Drawer

Click **`Anomalies (N)`** to list automatically detected episodes across the active scope:

- **Current spikes** (with ramp-transient awareness)
- **Fault trips** (over-current, hardware, interlock, stale comms)
- **Voltage tracking errors** (measured voltage diverging from operational target)

Click any row to **jump the main telemetry charts directly to that timestamp** with context padding around the event.

### 7.4 Debug & Export Drawer

Click **`Debug`** to access four diagnostic tabs plus one-click export links in the drawer header:

- **Tabs**:
  - **Connections**: Live transport health, serial bus status, polling latency, and board connectivity states.
  - **Databases & Sync**: SQLite WAL stats, retention controls, `Prune & Compact Now`, and InfluxDB v2 sync lag/cursor status.
  - **Registers**: Live firmware registers, raw ADC/DAC readouts, and channel capability flags for the selected board/channel.
  - **Events**: Chronological audit log of control commands, faults, and service events.
- **Direct export & observability endpoints**:
  - **CSV** (`/api/export/csv`): Downloads the active board/channel's visible time window as CSV.
  - **SQLite** (`/api/export/sqlite`): Streams a consistent online snapshot (`VACUUM INTO`) of the live SQLite database without interrupting 1 Hz recording.
  - **OpenMetrics** (`/metrics`): Exposes Prometheus-compatible gauges and counters for external monitoring stacks.

---

## 8. Configuration Reference (`psb-monitor.toml` & CLI Flags)

`psb-monitor` loads defaults first, applies `--config <file>` if provided, and then applies any explicit CLI flags on top (**CLI flags always take precedence over TOML values**).

### 8.1 CLI Flags

| Flag | Default | Description |
|---|---|---|
| `--config <path>` | *(none)* | Path to a TOML configuration file. |
| `--listen <host:port>` | `0.0.0.0:8080` | HTTP/SSE bind address (`127.0.0.1:8080` for local-only, `0.0.0.0:8080` for LAN). |
| `--db <path>` | `./psb_monitor.sqlite` | Local SQLite WAL database file path. |
| `--topology <path>` | *(auto beside `--db`)* | Multi-board topology TOML path. Takes precedence over `--port` when set. |
| `--poll-ms <ms>` | `1000` | Board polling interval in milliseconds (`1000` = 1 Hz). |
| `--raw-retention-days <days>` | `7` | Retention for 1 Hz raw samples (`0` = unlimited). |
| `--rollup-retention-days <days>` | `90` | Retention for 1-minute rollups and events (`0` = unlimited). |
| `--port <dev>` | *(empty)* | Single-board quick-start serial port (e.g., `/dev/ttyUSB0` or `COM3`). |
| `--baud <bps>` | `115200` | Serial baud rate in single-board mode. |
| `--slave <id>` | `1` | Modbus slave ID in single-board mode. |
| `--board <name>` | `jw_hvb` | Board nickname in single-board mode. |
| `--static-dir <dir>` | *(embedded)* | Serve web UI assets from a local directory instead of the embedded bundle. |
| `--influx-url <url>` | *(disabled)* | InfluxDB v2 base URL (e.g., `http://192.168.101.200:8086`). |
| `--influx-org <org>` | `jianwei` | InfluxDB v2 organization name. |
| `--influx-bucket <bucket>` | `psb_test` | InfluxDB v2 destination bucket. |
| `--influx-token <token>` | *(empty)* | InfluxDB v2 API write token. |
| `--influx-batch <rows>` | `500` | Maximum rows pushed per InfluxDB HTTP batch. |
| `--influx-interval-ms <ms>` | `2000` | Interval between InfluxDB push cycles in milliseconds. |
| `--version` | — | Print `psb-monitor` version and exit. |
| `-h`, `--help` | — | Print CLI help and exit. |

### 8.2 `psb-monitor.toml` Format

Server, polling, topology, and single-board fallback options live at the **top level** of `psb-monitor.toml`, while retention settings live under **`[storage]`** and optional remote push settings live under **`[influx]`**. (See [`host/services/psb_monitor/psb-monitor.toml.example`](../../host/services/psb_monitor/psb-monitor.toml.example) for a ready-to-copy template.)

```toml
# Top-level server, polling, and topology settings
listen = "0.0.0.0:8080"             # or separate listen_host / listen_port
db_path = "./psb_monitor.sqlite"    # alias: db
poll_interval_ms = 1000             # alias: poll_ms
# topology_path = "./topology.toml" # alias: topology (auto-resolved beside db_path if omitted)
# static_dir = "./web/dist"         # optional override for embedded web UI

# Single-board fallback (used only when topology_path is unset and no topology file exists)
# port = "/dev/ttyUSB0"             # Windows: "COM3"
# baud_rate = 115200                # alias: baud
# slave_id = 1                      # alias: slave
# board_id = "jw_hvb"               # alias: board

[storage]
raw_retention_days = 7              # 1 Hz raw samples (0 = unlimited)
rollup_retention_days = 90          # 1-minute rollups & events (0 = unlimited)

# Optional InfluxDB v2 push sink (comment out to disable)
# [influx]
# url = "http://192.168.101.200:8086"
# org = "jianwei"
# bucket = "psb_burnin"
# token = "your-influxdb-v2-api-token"
# batch_size = 500
# interval_ms = 2000
```

#### Topology resolution order

1. If `--topology` or `topology_path` is explicitly set, `psb-monitor` loads and saves that file.
2. Otherwise, `psb-monitor` resolves a default topology file beside `db_path`:
   - `topology.toml` when the database filename stem is `psb_monitor` (e.g., `./psb_monitor.sqlite` → `./topology.toml`).
   - `<db_stem>.topology.toml` for any other database name (e.g., `/var/lib/psb/burnin.sqlite` → `/var/lib/psb/burnin.topology.toml`).
3. If no topology file exists yet and `--port` / `port` is provided, `psb-monitor` synthesizes a single-board topology from `port`, `baud_rate`, `slave_id`, and `board_id`.
4. If neither a topology file nor `--port` is provided, `psb-monitor` starts cleanly in zero-config mode so you can discover ports and add boards in the **Topology** tab.
