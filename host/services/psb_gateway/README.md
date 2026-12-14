# psb-gateway

`psb-gateway` is the Tier 3 stateless HTTP/REST + SSE + OpenMetrics gateway for
browser and remote HTTP access to a `psb-svc` daemon. It does not own serial
ports, does not talk Modbus, and owns no SQLite database — it forwards all UI
and telemetry API operations over a persistent gRPC connection (`GrpcUiBackend`
+ `PsbUiDispatcher` + `GatewayEventRelay`) to `psb-svc` (see
[ADR 008](../../../docs/adr/008-muon-domain-integration-and-gateway-boundary.md),
[ADR 009](../../../docs/adr/009-gateway-auth-and-write-ownership-lease.md), and
[ADR 010](../../../docs/adr/010-four-tier-host-architecture-and-sdk.md)).

The server uses Drogon (`v1.9.11`, with `disableSigtermHandling()` for clean
shutdown) and embeds the compiled `host/web/` (`Preact` + `@preact/signals` +
`uPlot`) SPA via `host/libs/psb_ui_api/embedded_assets.h` (overridable with
`--static-dir <dir>` during frontend development).

## Authentication & Write Ownership Lease

- When `require_api_key = true` (production default), API clients authenticate
  with the `x-psb-api-key` header (or `?api_key=` for `EventSource` SSE);
  browser users log in via the UI Auth/Lease pill.
- Mutating endpoints require `allow_writes = true`, an operator role with write
  permission (`operator`/`maintainer`/`admin`), and a valid service-owned Write
  Ownership Lease (`POST /api/lease/acquire` / `renew` / `release`).
- **Lab/bench mode (`require_api_key = false`)**: with `allow_writes = false`
  (default), anonymous requests are strictly read-only (`viewer`). When
  `allow_writes = true` is explicitly configured alongside
  `require_api_key = false`, `psb-gateway` logs a startup warning, grants
  anonymous requests `operator`/`maintainer` roles, and auto-acquires a
  service-owned `anonymous` write lease on demand (still yielding `409` if
  another operator holds an active lease).
- **Safety exemption**: `POST /api/safety/all-off` and `POST /api/hv/all-off`
  are lease-exempt so any authorized operator can drop HV immediately during an
  interlock or incident.
- **Calibration isolation**: `/api/calibration/*` permanently returns `HTTP 501`
  — calibration is restricted exclusively to Tier 1 `psb-factory`.

## HTTP & SSE Endpoints

### Read, Streams & Telemetry
- `GET /` — embedded `host/web/` single-page application
- `GET /api/health` — service & gateway health summary
- `GET /api/bootstrap` — initial UI bootstrap payload (topology, snapshot, capabilities, storage status)
- `GET /api/snapshot` — current `ServiceSnapshot` (boards, channels, groups, `ext_env`)
- `GET /api/topology` — loaded buses, boards, and Operator Channel Groups
- `GET /api/auth/status`, `GET /api/me` — active operator identity, roles, and write-lease state
- `GET /api/lease`, `GET /api/write-lease` — current write ownership lease status
- `GET /api/events` — unary event replay (`?after=<seq>&limit=<n>`)
- `GET /api/live/stream` — multiplexed live SSE stream (`event: snapshot`, `event: service_event`)
- `GET /api/events/stream` — legacy SSE stream (`?after=<seq>`, `Last-Event-ID`, `: keepalive` heartbeats)
- `GET /api/history/series`, `/api/history/histogram`, `/api/history/search` — SQLite WAL time-series, rollups, histograms, and anomaly search
- `GET /api/export/csv`, `/api/export/sqlite`, `/api/export/topology.toml` — telemetry & topology exports
- `GET /api/serial/ports` — host serial port list reported by `psb-svc`
- `GET /metrics` — OpenMetrics Prometheus scrape endpoint

### Write, Lease & Management Endpoints
- `POST /api/lease/*` (`/api/write-lease/*`) — acquire, renew, release, or admin-override write lease
- `POST /api/safety/all-off`, `POST /api/hv/all-off` — lease-exempt emergency HV all-off (`{"immediate": false|true}`)
- `POST /api/boards/<board>/{connect,reconnect,disconnect}`
- `POST /api/boards/<board>/mode/{normal,automatic}`
- `POST /api/boards/<board>/startup-policy`, `/aliases`, `/ext-env/poll-interval`
- `POST /api/boards/<board>/channels/<index>/target-voltage` (`{"targetVoltageRaw": <int16>}`)
- `POST /api/boards/<board>/channels/<index>/output/{enable,disable,kill,zero}`
- `POST /api/boards/<board>/channels/<index>/{ramp,protection,recovery}`
- `POST /api/boards/<board>/channels/<index>/fault/{clear-active,clear-history}`
- `POST /api/boards/<board>/params/{save,load,factory-reset}` & `/channels/<index>/params/{save,load,factory-reset}`
- `POST /api/topology`, `/api/topology/boards`, `/api/topology/groups`, `POST /api/serial/scan` — topology authoring & live bus scan
- `GET/POST /api/storage/retention`, `POST /api/storage/prune` — SQLite retention policy & on-demand pruning

See [`docs/guide/psb-monitor-guide.md`](../../../docs/guide/psb-monitor-guide.md)
for `psb-gateway.toml` configuration and systemd deployment examples.
