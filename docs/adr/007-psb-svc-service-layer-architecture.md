# ADR 007: `psb-svc` Service Layer Architecture

Date: 2026-07-24
Status: Accepted (Milestones 1–3 implemented; Gateway extended in ADR 008 & ADR 009)

## Purpose

`psb-svc` is a headless Linux service that owns configured PSB board Modbus
connections and exposes a machine-oriented Power Supply Service abstraction.
It is meant to be an integrated building block of a larger system: local
automation, middleware, supervisory applications, or system-level orchestration
can monitor and control the power supply domain without racing the serial ports
directly or depending on board-specific Modbus details.

The first milestone is deliberately read-only. It proves the daemon,
runtime ownership, cached snapshots, baseline Unix-domain gRPC adapter, and
event stream before adding mutating operations.

## Decisions

- Primary integration API: `psb_service_core`, a transport-independent,
  version-managed C++ source API for service adapters and in-process
  integrators. It does not promise C++ binary ABI stability.
- Baseline communication adapter: gRPC/protobuf over a Unix domain socket.
- v1 listener: Unix domain gRPC only, no TCP listener.
- Optional future adapters: D-Bus for local Linux integration, plus Zenoh,
  ZeroMQ, TCP/gRPC, HTTP/WebSocket, or integrator-provided adapters when a
  deployment requires them. These adapters must reuse `psb_service_core` rather
  than duplicating board runtime logic.
- Daemon name: `psb-svc`.
- Client name: `psbctl`.
- Serial ownership: the daemon is the exclusive owner of all boards in its
  loaded topology while it is running.
- Physical bus rule: a PSB RS485 bus port has exactly one active Modbus
  master. Direct-Modbus tools and `psb-svc` must not access the same serial
  port at the same time without a future explicit arbitration layer.
- Topology authoring: demo TUI/GUI/CLI tools may continue to talk directly to
  boards through `psb_modbus_core` for bench, factory, bring-up, scanning, and
  interactive topology/grouping config generation.
- Runtime topology ownership: after a topology/grouping config is deployed to
  `psb-svc`, the running daemon is the source of truth for topology, groups,
  board state, events, and commands.
- Active config edits: tools must not silently edit the topology file used by a
  running `psb-svc` instance behind the daemon's back. Runtime changes go
  through service topology APIs or through an explicit offline deploy/reload
  workflow.
- Configuration location:
  - `/etc/psb/psb-svc.toml`
  - `/etc/psb/topology.toml`
  - `/run/psb/psb-svc.sock`
- systemd unit: `psb-svc.service`, `Type=simple`, `Restart=on-failure`,
  `RuntimeDirectory=psb`.
- Startup behavior: load topology, create runtime entries for all boards,
  auto-connect configured boards, and treat board connection failures as
  per-board offline state rather than daemon startup failure.
- Startup safety: observe-only. The daemon does not write to boards during
  startup auto-connect.
- Monitoring model: fixed poll loop per board, cached snapshots served to
  clients, and server-side event stream for changes.
- Persistence model: explicit persistence only. Runtime board commands do
  not silently save firmware NVS.
- Write-control model: all mutating service operations must pass through a
  core-level authorization/policy gate before touching hardware. Adapters map
  local credentials, remote identity, roles, or deployment policy into that
  core gate.
- Remote operator lease model: the write ownership lease used by the production
  gateway coordinates remote/browser gateway clients. It does not replace local
  Unix-socket permissions or require local `psbctl` maintenance commands to
  acquire a browser/operator lease.
- Remote access: deferred. Remote reads/writes require a later secured adapter
  or gateway.
- Calibration boundary: calibration mode, DAC sweep, self-calibration, and
  instrumental calibration are never exposed through psb-svc, including local
  Unix-socket APIs. Calibration remains local direct tooling only, such as
  factory/local TUI, GUI, or CLI flows.

## Architecture

### `psb_modbus_core`

The existing core remains the hardware/protocol foundation:

- `PsbModbusClient` and `PsbBoardSession` for Modbus session operations.
- `TopologyConfig` and topology rules for board/group configuration shared by
  demo TUI/GUI/CLI authoring tools and `psb-svc`.
- `MessageCenter` for action-scoped status/event messages.
- Existing register/domain types for system, channel, config, and
  calibration data.

This layer must stay transport-free. It must not know about gRPC, systemd,
or daemon deployment.

`psb_modbus_core` is also the shared topology-authoring foundation. Direct
Modbus tools may use it to scan attached boards and write the same
`topology.toml` schema that `psb-svc` later loads. This avoids duplicating
topology and grouping rules while keeping the demo TUI/GUI useful as local
configuration and debug tools.

### `psb_service_core`

Transport-independent Power Supply Service runtime library.

Responsibilities:

- Load daemon settings from `/etc/psb/psb-svc.toml`.
- Load topology from `/etc/psb/topology.toml`.
- Own one runtime object per configured board.
- Auto-connect configured boards on startup.
- Run one poll loop per connected board.
- Maintain cached board/channel/group/service snapshots.
- Maintain a bounded service-wide event ring with monotonic sequence
  numbers.
- Expose the stable service API used by all adapters. Compatible releases keep
  source-level compatibility for this API; wire adapters publish their own
  explicit protocol versions.
- Serialize writes per board in later milestones.
- Enforce the shared mutating-operation policy gate in later milestones.
- Emit structured events for lifecycle, snapshot, topology, command, and
  message changes.

This library is the stable boundary that allows future transports such as
D-Bus, Zenoh, ZeroMQ, TCP/gRPC, or HTTP/WebSocket without duplicating board
runtime logic.

### Service communication adapters

Communication adapters bind `psb_service_core` to a concrete transport. They
translate transport-specific authentication, identity, and error semantics into
service-core requests and results. They must not own hardware sessions or
product policy.

The baseline adapter is `psb_service_grpc`:

- Defines versioned `psb_service.proto`.
- Maps protobuf request/response types to `psb_service_core` methods.
- Serves gRPC on the Unix domain socket configured by `psb-svc`.
- Enforces v1 read-only scope at the adapter surface while relying on the
  service core as the final mutation gate in later milestones.
- Converts service-core errors to gRPC status codes.

Optional later adapters:

- D-Bus for local Linux desktop/system integration.
- Zenoh or ZeroMQ for deployment environments that standardize on those buses.
- Secured TCP/gRPC or HTTP/WebSocket gateway for remote clients.
- Integrator-provided adapters linked against `psb_service_core`.

### `psb-svc`

Daemon executable.

Responsibilities:

- Parse daemon flags:
  - `--config /etc/psb/psb-svc.toml`
  - `--topology /etc/psb/topology.toml`
  - `--socket /run/psb/psb-svc.sock`
- Initialize `psb_service_core`.
- Start configured service communication adapters. v1 starts the baseline
  Unix-domain gRPC adapter only.
- Log service lifecycle and future mutating command summaries to stdout/stderr
  for journald capture.
- Shut down poll loops and serial sessions cleanly on SIGINT/SIGTERM.

### `psbctl`

Small local command-line client for the daemon.

Milestone 1 commands:

- `psbctl health`
- `psbctl topology`
- `psbctl status`
- `psbctl watch`

Milestone 2 commands:

- `psbctl connect <board>`
- `psbctl reconnect <board>`
- `psbctl disconnect <board>`
- `psbctl mode <board> <normal|automatic>`
- `psbctl target <board> <channel> <raw>`
- `psbctl output <board> <channel> <enable|disable|kill>`
- `psbctl fault <board> <channel> <active|history>`
- `psbctl config <board> <save|load|factory-reset> [--channel <index>]`

`psbctl` talks only to `psb-svc`; it does not open serial ports.

### Demo TUI/GUI/CLI Authoring Tools

The demo desktop tools are not migrated on top of `psb-svc` by default. They
remain direct-Modbus tools for local bring-up, debug, scanning, and interactive
topology/grouping authoring.

While connected to a physical RS485 port, one direct-Modbus tool is the Serial
Bus Owner for that port. If `psb-svc` is already running with the same port in
its topology, the tool must fail fast or the service must be stopped,
disconnected, or reconfigured first.

Responsibilities:

- scan locally attached boards and buses
- help users assign board nicknames and group channel aliases
- validate using the shared `psb_modbus_core` topology rules
- write the shared `topology.toml` schema used by `psb-svc`
- support calibration and factory/debug workflows that remain outside service
  and gateway APIs

Non-responsibilities:

- no production hardware ownership while `psb-svc` is running
- no independent topology/grouping schema
- no hidden runtime state that should diverge from `psb-svc`
- no remote-service authorization or write-lease enforcement

Recommended workflow:

```text
Topology Authoring Mode:
  demo TUI/GUI/CLI -> direct Modbus scan/debug -> topology.toml

Service Runtime Mode:
  topology.toml -> psb-svc -> psbctl / gateway / system integrators
```

The shared `PsbSerialBus` layer enforces best-effort process-level serial-port
ownership so accidental concurrent masters fail before Modbus frames are sent.

## Snapshot Model

Snapshots are domain-shaped, not raw-register-shaped.

### `TopologySnapshot`

Contains:

- topology revision
- buses
- boards
- groups
- board nicknames
- group names
- channel aliases

External IDs use current topology names:

- board ID: board nickname
- board channel ID: board nickname plus firmware channel index
- group ID: group name
- group channel ID: group name plus group-local alias

Renaming a board, group, or group channel changes the external ID.

### `BoardSnapshot`

Contains:

- board ID
- endpoint: port, baud, slave ID
- connection state: `offline`, `connecting`, `online`
- last error, if any
- firmware facts: protocol, variant, family, hardware revision, firmware
  version, supported channel count
- system live info/status
- system config, if loaded
- channel snapshots
- freshness timestamp and age

### `ChannelSnapshot`

Contains:

- board ID
- canonical firmware channel index
- optional board-view name/alias from topology
- capability flags
- live measured values and status flags
- channel config cache
- calibration config cache, read-only in v1
- online/offline/freshness marker

### `GroupSnapshot`

Contains:

- group ID
- group channel aliases
- backing board ID and channel index for each group channel
- projected live state from the backing board/channel snapshot

### `ServiceSnapshot`

Contains:

- daemon uptime
- config paths
- topology revision
- event sequence watermark
- event ring capacity/oldest retained sequence
- all board and group snapshots

## Event Model

Every event has a service-wide monotonic `uint64 sequence`.

Milestone 1 event kinds:

- `ServiceStarted`
- `ServiceStopping`
- `TopologyLoaded`
- `BoardConnecting`
- `BoardOnline`
- `BoardOffline`
- `BoardSnapshotUpdated`
- `GroupSnapshotUpdated`
- `MessageRecord`

Later mutating milestones add:

- `CommandAccepted`
- `CommandFinished`
- `BoardRenamed`
- `GroupRenamed`
- `GroupChannelRenamed`
- `TopologySnapshotUpdated`

`SubscribeEvents(after_sequence)` behavior:

- If `after_sequence` is retained, replay events after it and then stream
  live events.
- If `after_sequence` is too old, return `OUT_OF_RANGE`; client must fetch
  snapshots and subscribe again without replay.
- If omitted or zero, do not replay history; start streaming the next live
  event after subscription registration.

Snapshots include the sequence number that produced or last updated them so
clients can correlate snapshots and events.

## v1 Baseline gRPC Surface

Milestone 1 read-only RPCs:

```protobuf
service PsbService {
  rpc Health(HealthRequest) returns (HealthResponse);
  rpc GetTopology(GetTopologyRequest) returns (TopologySnapshot);
  rpc GetSnapshot(GetSnapshotRequest) returns (ServiceSnapshot);
  rpc GetBoard(GetBoardRequest) returns (BoardSnapshot);
  rpc GetGroup(GetGroupRequest) returns (GroupSnapshot);
  rpc SubscribeEvents(SubscribeEventsRequest) returns (stream ServiceEvent);
}
```

Milestone 2 operational write RPCs:

- connect board (implemented as an opt-in local Unix-socket command)
- reconnect board (implemented as an opt-in local Unix-socket command)
- disconnect board (implemented as an opt-in local Unix-socket command)
- set operating mode (implemented as an opt-in local Unix-socket command; calibration mode remains excluded)
- set channel target (implemented as an opt-in local Unix-socket command)
- send output action (implemented as an opt-in local Unix-socket command)
- clear faults (implemented as an opt-in local Unix-socket command)
- save/load/factory-reset normal system/channel config (implemented as an opt-in local Unix-socket command)

Milestone 3 topology write RPCs:

- replace topology from the shared topology TOML schema (implemented as an
  opt-in local Unix-socket command; running daemons reconnect replacement
  board runtimes after the transaction)
- rename board/group/group-channel external IDs (implemented as opt-in local
  Unix-socket commands)
- add board and remove board (implemented as opt-in local Unix-socket commands; group
  channel references to the removed board are deleted during the transaction)
- add/remove/rename board (implemented as opt-in local Unix-socket commands)
- add group and add group channel (implemented as opt-in local Unix-socket
  commands)
- add/remove/rename group (implemented as opt-in local Unix-socket commands)
- add/remove/rename group channel (implemented as opt-in local Unix-socket
  commands)
- save topology (implemented as an opt-in local Unix-socket command; persists
  the current runtime topology without changing the topology revision)

Raw Modbus is outside v1. Calibration RPCs are outside psb-svc entirely.

## Concurrency

Milestone 1:

- Polling is per board.
- Cached snapshot reads are non-blocking and do not perform Modbus I/O.
- Events are appended by runtime workers and streamed to clients.

Milestone 2:

- Each board has a FIFO command queue.
- Commands for different boards may run concurrently.
- Commands for the same board execute in order.
- Every mutating command is checked by the service-core policy gate before it
  is accepted by a board queue.
- A write publishes `CommandAccepted`, performs the Modbus operation, refreshes
  the affected cache if appropriate, then publishes `CommandFinished`.
- If a board is offline, queued writes fail fast until reconnect succeeds.

## Error Handling

- Board connection failure creates an offline board snapshot and event. It
  does not fail daemon startup.
- Missing topology file starts the daemon with an empty topology and a warning.
  Malformed topology file is a daemon startup configuration error.
- Poll failure marks the affected board or channel stale/offline according to
  existing timeout policy.
- gRPC `NOT_FOUND`: requested board/group/channel ID does not exist.
- gRPC `FAILED_PRECONDITION`: target exists but is offline or not ready.
- gRPC `PERMISSION_DENIED`: write rejected by read-only adapter scope or by
  the service-core write policy gate.
- gRPC `OUT_OF_RANGE`: event replay requested before retained history.
- gRPC `INVALID_ARGUMENT`: malformed request or topology rule violation.

## Security

v1 uses local Unix socket access only.

- The socket lives at `/run/psb/psb-svc.sock`.
- systemd creates `/run/psb` through `RuntimeDirectory=psb`.
- File permissions and group membership control local access.
- Remote TCP, TLS, token auth, and mTLS are deferred.

Remote access must not be enabled without authentication. Even read-only
remote access exposes board topology and live hardware state.

Final-product write access is stricter than read access. Remote and local
adapters may accept multiple clients, but all mutating operations must be
mediated by the service-core policy gate so transport-specific adapters cannot
silently bypass deployment policy.

## Logging and Audit

v1 logs service lifecycle, board lifecycle events, and mutating command audit
summaries to stdout/stderr for journald capture. Command audit summaries are
emitted as stable `psb-svc-audit kind=command ...` key/value lines from the
daemon process and include a `client=` field populated from the gRPC transport
peer string when available. No custom persistent audit database is included in
v1.

- client identity, if obtainable from the adapter transport context
- command type
- target IDs
- requested values
- result or error

No custom persistent audit database is included in v1.

## Deployment

Milestone 1 deploy artifact:

- script: `tools/deploy_psb_svc_linux.sh`
- output: tarball under `tools/deploy/`

Tarball contents:

- `bin/psb-svc`
- `bin/psbctl`
- `share/psb/proto/psb_service.proto`
- `etc/psb/psb-svc.example.toml`
- `etc/psb/topology.example.toml`
- `systemd/psb-svc.service`
- `README.md`

No Windows service package is required for v1.

## Milestones

### Milestone 1: Read-Only Local Daemon

- Add `psb_service_core`.
- Add `psb_service_grpc`.
- Add `psb-svc`.
- Add `psbctl`.
- Add protobuf definitions.
- Load `/etc/psb/topology.toml`.
- Auto-connect boards.
- Poll cached snapshots.
- Expose read-only gRPC RPCs over Unix socket.
- Provide systemd unit and Linux deploy tarball.

### Milestone 1.5: Service-Core API Hardening

- Document `psb_service_core` as the stable adapter-facing API.
- Add source-level API version constants or metadata.
- Add adapter-boundary tests for gRPC mapping, Unix socket behavior, event
  replay, and service errors.
- Add mock/virtual board runtime tests for online polling and stale/offline
  transitions.
- Keep calibration out of the service-core API.

### Milestone 2: Operational Writes

- Add per-board command queues. Implemented as a per-board command lane in
  `BoardRuntime`: concurrent commands targeting the same board serialize before
  reaching the board IO seam.
- Add service-core write policy gate and adapter identity context.
- Add normal control/config write RPCs.
- Add journald command audit summaries. Implemented via structured stdout
  command-audit lines from `psb-svc`, backed by a service-core audit sink.
- Add explicit save/load/factory-reset RPCs.

### Milestone 3: Runtime Topology Editing

- Add topology replacement and CRUD RPCs. Implemented for full replacement,
  board add/remove/rename, group add/remove/rename, and group-channel
  add/remove/rename.
- Add explicit topology save. Implemented as `SaveTopology` /
  `psbctl topology save`.
- Apply topology transactions safely:
  - validate new topology (implemented for full replacement)
  - prepare new board runtime entries (implemented for full replacement)
  - stop removed runtime entries (implemented for full replacement)
  - publish new topology snapshot (implemented for full replacement)
  - persist TOML (implemented for full replacement)
- Add explicit rename events. Implemented for board, group, and group-channel
  rename operations.

### Milestone 4: Secured Remote Access

- Add TCP listener only with authentication.
- Support TLS token auth or mTLS.
- Consider HTTP/WebSocket gateway for browser clients.
- Consider Zenoh only if distributed pub/sub becomes a real deployment
  requirement.
- Consider ZeroMQ when an integrator requires that transport.

### Milestone 5: Optional Local System Adapters

- Consider D-Bus as a local Linux integration adapter.
- Keep D-Bus read/write policy delegated to the same service-core policy gate.
- Do not expose calibration over D-Bus.

## Implementation Status

Last updated: 2026-07-27

This section is the running pick-up point for future psb-svc work. Update it
when service-layer features are implemented, partially implemented, deferred,
or explicitly kept out of scope.

Related production/integration ADRs:

- `docs/adr/008-muon-domain-integration-and-gateway-boundary.md`
  defines how this service layer is reused by the larger Muon instrument as an
  HV/LV domain controller and how a separate production web gateway (`psb-gateway`) sits
  above `psb-svc`.
- `docs/adr/009-gateway-auth-and-write-ownership-lease.md`
  defines operator authentication, roles, and the service-owned Write Ownership Lease.

### Implemented

- Transport-independent `psb_service_core` runtime library.
- Unix-domain gRPC adapter in `psb_service_grpc`.
- `psb-svc` headless daemon and `psbctl` local client.
- Shared topology TOML loading using the same schema as the demo TUI/CLI.
- Multi-board runtime ownership, auto-connect, polling, and cached snapshots.
- Board, channel, group, topology, and service snapshots.
- Service event ring with monotonic sequence numbers, replay, and streaming.
- Service-core API version metadata, currently `0.13.0-experimental`.
- gRPC health metadata for daemon version, service API version, and service
  instance identity.
- Board system telemetry exposure, including supported channels, active
  channel mask, uptime, active mode, system capability/status/fault flags,
  environment raw values, and current unit exponent.
- JSON output for read-only `psbctl` commands.
- Local policy-gated operational write commands: connect, reconnect,
  disconnect, normal/automatic mode set, target voltage set, output action,
  fault clear, and normal config save/load/factory-reset.
- Local policy-gated topology commands: replace, save, board add/remove/rename,
  group add/remove/rename, and group-channel add/remove/rename.
- Structured command audit lines on daemon stdout for journald capture.
- Read-only Node.js browser demo backed by `psbctl --json`.
- Linux deployment tarball containing service/client/gateway binaries,
  protobuf schema, example config/topology files, systemd units, gateway static
  assets, and README.

### Partial

- Deployment hardening: tarball packaging and systemd unit exist; full install,
  user/group/socket-permission setup, and end-to-end systemd install test remain
  pending.
- Web access: `psb-gateway` runs as a separate C++ Drogon HTTP/SSE process with
  Unix-gRPC service access, role-based operator authentication, service-owned
  Write Ownership Leases (ADR 009), static browser UI, and Linux/ARM64 tarball packaging.
  Topology write routes through the gateway and TLS termination remain deferred.
- API lifecycle: daemon/service API metadata exists; compatibility matrix,
  generated client SDK packages, and release policy remain pending.
- Multi-client write control: service-core policy gate and per-board
  serialization exist; role-based/per-target authorization and operator session
  ownership remain pending.
- Service health: health counters and snapshots exist; detailed degraded-state
  diagnostics, poll latency, queue depth, adapter error counters, and event-drop
  metrics remain pending.

### Deferred

- Secured remote TCP/gRPC listener.
- TLS token authentication or mTLS.
- Write-enabled production HTTP/WebSocket gateway operations.
- D-Bus local Linux adapter.
- Zenoh adapter.
- ZeroMQ adapter.
- Example integrator adapter linked directly against `psb_service_core`.
- `psb_demo_cli` / `psb_demo_tui` service-backed mode.
- Persistent audit database or structured log retention/query API.
- Configurable startup safety policy.
- Startup sequencing dependencies between boards/groups.
- Raw Modbus diagnostic adapter.

### Explicitly Out of Scope

- Calibration through `psb-svc`.
- Calibration RPCs on local or remote service adapters.
- Raw Modbus passthrough as a normal service API.

## Testing Strategy

Core tests:

- missing topology starts with zero boards and warning status
- malformed topology returns a startup configuration error
- board runtime can transition offline to online with a virtual/mock client
- poll loop updates cached snapshots without client-triggered Modbus reads
- event ring replay and `OUT_OF_RANGE`
- snapshot ID/name rules

gRPC tests:

- Unix socket server starts and answers `Health`
- `GetTopology` and `GetSnapshot` map domain snapshots correctly
- `SubscribeEvents` replays retained events and streams new events
- error-code mapping for unknown IDs and out-of-range event replay

Service-core API tests:

- API version metadata reports the expected service-core version.
- Adapters can call read APIs without transport-specific dependencies.
- Mutating calls are denied when the policy gate is read-only or unauthorised.
- Calibration operations are absent from service-core and adapter APIs.

Integration tests:

- run `psb-svc` against a virtual board if available
- run `psbctl health/status/watch` against the daemon
- run live hardware smoke only when explicitly requested

Deployment tests:

- build `psb-svc` and `psbctl`
- verify tarball contents
- verify systemd unit syntax where available

## Open Deferrals

- Remote TCP API and authentication.
- Browser/web gateway.
- Optional D-Bus local adapter.
- Zenoh or ZeroMQ integration adapters.
- CLI/TUI `--service` mode.
- Raw Modbus diagnostics.
- Persistent audit database.
- Configurable startup safety policy.
