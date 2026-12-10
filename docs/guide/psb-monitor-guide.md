# PSB Web/Desktop Monitor & Central Service Guide

> **Scope:** Operational and deployment guide for the **Tier 2 standalone desktop monitor (`psb-desktop`)** and **Tier 3 distributed service stack (`psb-svc` + `psb-gateway` + `psbctl`)**. These supersede the retired standalone `psb-monitor` binary and `tools/psb_web_demo` prototype (see [ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md)). For a short quick-start summary, see [`docs/USER_GUIDE.md`](../USER_GUIDE.md); for terminal operation without persistence, use `psb-tui`.

---

## 1. Choosing Between Standalone Desktop & Central Service

| Feature | Tier 2: `psb-desktop` (Standalone) | Tier 3: `psb-svc` + `psb-gateway` (Central Service) |
| --- | --- | --- |
| **Target use case** | Single operator, bench/portable workstation (Linux & Windows) | Unattended rack/DAQ server, headless systemd, multi-client browser + CLI |
| **Network exposure** | **Zero listening HTTP/TCP ports** (`psb://app` on Linux WebKit2GTK-4.1, `https://psb.local` on Windows WebView2) | `psb-svc` listens on Unix socket (and optional TLS/mTLS TCP gRPC); `psb-gateway` serves HTTP/REST/SSE + embedded React SPA |
| **Serial bus & runtime** | In-process `Psb::Core` + `Psb::UiApi` (`InProcessUiBackend`) | `psb-svc` owns hardware exclusively; `psb-gateway` is stateless via `GrpcUiBackend` |
| **Persistence** | Local SQLite WAL + rollups (`Psb::Store`), `--portable` or `--ephemeral` modes | SQLite WAL + retention pruning + optional **InfluxDB v2** async push + `/metrics` (OpenMetrics) + JSONL audit log |
| **Multi-user / RBAC / Lease** | Local single-user desktop window | Operator RBAC (`[[operator]]` `sha256:` API keys), role gates, single-writer Write Ownership Lease |
| **HV Close Safety** | Dual-stage HV close guard (`HvCloseBlockedDialog` + native GTK/Win32 double-click override) | Headless `psb-svc` stays up 24/7; browser/CLI disconnects never kill running channels silently |

---

## 2. Web Monitor Interface (`host/web/`)

Both `psb-desktop` (via embedded WebView bridge) and `psb-gateway` (via HTTP/REST + SSE) serve the same React 19 UI from `host/web/`:

1. **Top Bar & Global Safety (`TopBar.tsx`)**:
   - Displays fleet connection state, active operator/write-lease controls (when connected to `psb-gateway`), and global emergency buttons: **`GLOBAL HV ALL-ON`**, **`GLOBAL HV ALL-OFF`**, and **`EMERGENCY KILL (IMMEDIATE)`** confirmation popover.
   - Emergency all-off endpoints (`/api/safety/all-off` and `/api/hv/all-off`) bypass the Write Ownership Lease so any authorized operator can drop HV immediately during an interlock or incident.
2. **Primary Workspace Tabs (`App.tsx`)**:
   - **`Operation`**: Per-channel telemetry readout, setpoint targets, ON/OFF controls, mode/protection visibility, and live polling status.
   - **`Expert`**: Engineering controls for ramp limits, startup policy, aliases, fault recovery/clear, per-board external environment polling interval (`ext-env`), and protection thresholds (`OVP`, `OCP`, `UVP`, `OTP`, watchdog).
   - **`Connections`** (`ConnectionsPortal`): Board, group, and channel topology management, serial port discovery/association, and live connect/reconnect/disconnect actions persisted to `topology.toml`.
3. **Bottom Status Bar & Slide-Out Drawers (`StatusBar.tsx`)**:
   - **`SQLite`** status indicator (opens **`Debug`** drawer on database/sync diagnostics and retention/export controls).
   - **`InfluxDB`** status pill (reflects `Psb::Store` InfluxDB v2 push sink status in service deployments).
   - **`SHT31` / `BME280`** environmental telemetry toggle for boards exposing onboard/external environment sensors.
   - **`Distributions`** (`HistogramRail`): statistical distributions for active channel telemetry.
   - **`Anomalies`** (`AnomaliesDrawer`): live trip/fault/communication anomaly stream and event history.
   - **`Debug`** (`DebugDrawer`): SQLite retention/prune controls, CSV/SQLite/topology exports, and live transport/service diagnostics.
   - Light/dark theme switcher.

> **Calibration isolation:** By architecture invariant ([ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md)), neither `psb-desktop` nor `psb-svc`/`psb-gateway` embeds `Psb::Calibration` (factory-only); `psb-gateway` returns `HTTP 501` on `/api/calibration/*`. Use Tier 1 `psb-factory` (`host/factory/`) for Stage 7 instrumental calibration.

---

## 3. Tier 2: Standalone Desktop (`psb-desktop`)

### 3.1 Build & Packaging

Build from source on Linux (requires WebKit2GTK-4.1 dev headers and Node/Vite toolchain if rebuilding `host/web/`):

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop -j"$(nproc)"
./host/build/linux-desktop/desktop/psb_desktop/psb-desktop --self-test
```

Or generate distributable archives (`psb-desktop-<ver>-linux-x86_64.tar.gz`, `psb-desktop-<ver>-windows-x86_64.zip`, `psb-service-<ver>-linux-x86_64.tar.gz`) under `host/deploy/`:

```bash
./host/package_release.sh
```

### 3.2 CLI Flags & Storage Paths

```bash
psb-desktop [options]
```

| Flag | Default / Behavior | Description |
| --- | --- | --- |
| `--config <path>` | Platform `defaultTopologyPath()` | Path to `topology.toml` (Linux default checks `~/.config/psb/topology.toml`, falling back to `~/.psb_demo_app/topology.toml`; Windows uses `%APPDATA%\Jianwei\PSB\topology.toml`) |
| `--db <path>` | Platform `defaultTelemetryDbPath()` | Path to SQLite WAL database (Linux `~/.local/share/psb/telemetry.sqlite`; Windows `%LOCALAPPDATA%\Jianwei\PSB\telemetry.sqlite`), or `:memory:` |
| `--port <dev>` | None (loads from topology) | Auto-attach/poll a single serial port (`--port /dev/ttyACM0`, `COM3`, etc.) |
| `--baud <bps>` | `115200` | Serial baud rate used with `--port` |
| `--slave <id>` | `1` | Modbus slave ID used with `--port` |
| `--board <name>` | `jw_hvb` | Board profile (`jw_hvb` or `jw_lvb`) used with `--port` |
| `--poll-ms <ms>` | `1000` | Poll interval in milliseconds |
| `--portable` | Disabled | Stores `topology.toml`, `telemetry.sqlite`, and Windows WebView2 user data under `<exeDir>/data/` |
| `--ephemeral` | Disabled | Uses `:memory:` SQLite, temporary auto-cleaned `topology.toml`, and an ephemeral WebView session |
| `--static-dir <dir>` | Built-in embedded assets | Serve custom web assets from disk instead of the compiled bundle |
| `--devtools` | Disabled | Enable WebView inspector/DevTools |
| `--self-test` | Disabled | Run headless WebView bridge & zero-INET-port self-verification and exit |
| `--version` | — | Print tool version and exit |

> **Note:** `psb-desktop` intentionally does **not** accept `--listen` or `--influx-*` flags and binds **zero** loopback TCP sockets. Attempting to close the window while any HV channel is still active opens `HvCloseBlockedDialog` with **Turn All HV Off & Close** and **Cancel** actions (plus a native OS dialog if clicked again immediately).

---

## 4. Tier 3: Central Service Stack (`psb-svc` + `psb-gateway` + `psbctl`)

### 4.1 Build, Install & Dependencies

```bash
cmake --preset linux-service -S host
cmake --build host/build/linux-service -j"$(nproc)"
ctest --test-dir host/build/linux-service --output-on-failure
```

- For lightweight Linux hosts without Qt/WebKit/desktop dependencies, use `cmake --preset linux-service-only -S host` (`BUILD_SERVICE=ON`, `BUILD_DESKTOP_GUI=OFF`).
- On Ubuntu 24.04 hosts running the packaged `psb-service-<ver>-linux-x86_64.tar.gz` bundle, ensure the runtime gRPC library is installed:
  ```bash
  sudo apt-get install -y libgrpc++1.51t64
  ```
- Reference systemd units and example TOML configs live in:
  - [`host/services/psb_svc/psb-svc.service`](../../host/services/psb_svc/psb-svc.service) & [`psb-svc@.service`](../../host/services/psb_svc/psb-svc@.service)
  - [`host/services/psb_svc/psb-svc.example.toml`](../../host/services/psb_svc/psb-svc.example.toml) & [`topology.example.toml`](../../host/services/psb_svc/topology.example.toml)
  - [`host/services/psb_gateway/psb-gateway.service`](../../host/services/psb_gateway/psb-gateway.service) & [`psb-gateway.example.toml`](../../host/services/psb_gateway/psb-gateway.example.toml)

### 4.2 `psb-svc` (HTTP-Free Hardware & Storage Daemon)

`psb-svc` exposes gRPC (`psb.service.v1.PsbService`) exclusively — it embeds no HTTP server.

Common CLI overrides (otherwise configured via `--config /etc/psb/psb-svc.toml`):
- `--config <path>` (default `/etc/psb/psb-svc.toml`)
- `--topology <path>`, `--db <path>`, `--audit-log <path>`
- `--socket <path>` (Unix domain socket), `--tcp-listen <host:port>`, `--allow-insecure-tcp`
- `--port <dev>`, `--baud <bps>`, `--slave-id <id>`, `--board <name>`, `--version`

Key `psb-svc.toml` sections:
- **Top-level runtime:** `instance_id`, `topology_path`, `poll_interval_ms`, `poll_failure_offline_threshold`, `connect_timeout_ms`, `reconnect_initial_backoff_ms`, `reconnect_max_backoff_ms`, `event_ring_capacity`, `allow_local_mutating_operations`, `allow_remote_mutating_operations`.
- **`[listen]`:** `unix_socket`, `socket_permissions`, `tcp_listen`, `tls_cert`, `tls_key`, `tls_root_certs`, `allow_insecure_tcp`, `require_local_auth`.
- **`[storage]`:** `sqlite_path`, `raw_retention_days`, `rollup_retention_days`, `prune_interval_sec`.
- **`[influx]`:** `enabled`, `url`, `org`, `bucket`, `token`, `batch_size`, `interval_ms`, `request_timeout_sec`.
- **`[auth]` / `[[operators]]`:** gRPC operator credentials & roles enforced pre-dispatch for TCP/local clients.

### 4.3 `psb-gateway` (Stateless HTTP/REST + SSE + `/metrics` Edge)

`psb-gateway` bridges HTTP/JSON clients and the `host/web/` browser UI to `psb-svc` over persistent gRPC (`Psb::ServiceGrpc::GrpcClient` subchannel pool).

Common CLI flags:
- `--config <path>` (default `/etc/psb/psb-gateway.toml`)
- `--socket <path>` or `--target <uri>`, `--api-key <key>`
- `--listen <host>`, `--port <port>`, `--static-dir <dir>`, `--version`

Key `psb-gateway.toml` fields:
- Top-level: `listen_host`, `listen_port`, `require_api_key`, `allow_writes`, `allow_shared_write_lease`, `static_dir`.
- `[upstream]`: `target`, `api_key`, `use_tls`, `tls_root_certs`, `tls_cert`, `tls_key`.
- `[[operator]]`: `id`, `display_name`, `api_key_hash = "sha256:..."`, `credential_type`, `roles`.

Key HTTP/SSE endpoints:
- `GET /api/live/stream` — multiplexed live SSE stream (`event: snapshot`, `event: service_event`, `event: hv_close_blocked`).
- `GET /api/events/stream` — raw event stream (`event: psb`).
- `GET /metrics` — OpenMetrics Prometheus scrape endpoint.
- `POST /api/safety/all-off` and `POST /api/hv/all-off` — lease-exempt emergency HV shutdown.
- `/api/calibration/*` — explicitly returns `HTTP 501` (factory-isolated).

### 4.4 `psbctl` (Scriptable gRPC CLI)

`psbctl` communicates directly with `psb-svc` over `--socket` (default `/run/psb/psb-svc.sock`) or `--target <host:port>` (`--tls`, `--tls-ca`, `--api-key` or `PSB_TARGET` / `PSB_API_KEY` env vars, `--json` for machine output):

```bash
# Inspect health, live status, or stream service events
psbctl health
psbctl status --json
psbctl watch

# Emergency shutdown (lease-exempt)
psbctl all-off --immediate

# Topology & channel control examples
psbctl serial scan
psbctl topology add-board --id hv1 --port /dev/ttyACM0 --board jw_hvb
psbctl target --board hv1 --channel 0 --voltage 1200.0
psbctl output --board hv1 --channel 0 --enable
psbctl storage status
psbctl export sqlite --out /tmp/backup.sqlite
```

Full `psbctl` subcommands: `health`, `topology` (`replace`, `save`, `add-board`, `remove-board`, `rename-board`, `add-group`, `remove-group`, `rename-group`, `add-channel`, `remove-channel`, `rename-channel`), `status`, `events`, `watch`, `connect`, `reconnect`, `disconnect`, `mode`, `startup-policy`, `aliases`, `ext-env-interval`, `target`, `output`, `all-off` (`--immediate`, `--board`, `--group`), `ramp`, `protection`, `recovery`, `fault`, `config`, `serial` (`ports`, `scan`), `storage` (`status`, `retention`, `prune`), and `export` (`csv`, `sqlite`, `topology`).

---

## 5. Migrating from Retired `psb-monitor`

If you previously ran the standalone `psb-monitor` daemon:

| Legacy `psb-monitor` Usage | Replacement in Four-Tier Stack |
| --- | --- |
| Local single-user GUI + browser (`psb-monitor --port /dev/ttyACM0` without LAN sharing) | Run **`psb-desktop --port /dev/ttyACM0`** (opens native window, zero TCP ports, SQLite WAL preserved) |
| Shared LAN/remote web dashboard, systemd service, or `--influx-*` push (`psb-monitor --listen ... --influx-url ...`) | Run **`psb-svc`** (`[influx]` + `[storage]` in `psb-svc.toml`) + **`psb-gateway`** (`listen_host`/`listen_port` + `[[operator]]` in `psb-gateway.toml`) |
| Reusing existing SQLite telemetry & topology | Pass existing files to `--config <topology.toml> --db <telemetry.sqlite>` on `psb-desktop`, or set `topology_path` / `[storage].sqlite_path` in `psb-svc.toml` |
| Automated shell scripts calling HTTP REST | Migrate scripts to **`psbctl --json`** (gRPC Unix socket/TLS) or keep HTTP calls pointed at **`psb-gateway`** with `X-Api-Key` + Write Lease headers ([ADR 009](../adr/009-gateway-auth-and-write-ownership-lease.md)) |
