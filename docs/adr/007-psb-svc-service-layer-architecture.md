# ADR 007: `psb-svc` Service Layer Architecture

Date: 2026-07-24
Status: Accepted (Implemented; extended by ADR 008 & ADR 009; `psb_service_core` consolidated into `Psb::Core` per [ADR 010](010-four-tier-host-architecture-and-sdk.md))

## Purpose

`psb-svc` is a headless Linux service that owns configured PSB board Modbus
connections and exposes a machine-oriented Power Supply Service abstraction.
Local automation, middleware, supervisory applications, `psb-gateway`, and
instrument-level orchestration monitor and control the power supply domain
through `psb-svc` without racing serial ports directly or coupling to
board-specific Modbus register layouts.

## Decisions

- **Primary integration API**: `psb_service_core`, a transport-independent,
  source-versioned C++ API (`PSB_SERVICE_API_VERSION`) for service adapters and
  in-process integrators. It does not promise C++ binary ABI stability.
- **Baseline communication adapter**: `psb_service_grpc` serving versioned
  gRPC/protobuf (`psb.service.v1.PsbService`) over a local Unix domain socket
  (no TCP listener inside `psb-svc`).
- **Remote/browser gateway boundary**: standalone HTTP/SSE browser and remote API
  access lives in a separate `psb-gateway` process layered over the local Unix
  gRPC socket (see `docs/adr/008-muon-domain-integration-and-gateway-boundary.md`
  and `docs/adr/009-gateway-auth-and-write-ownership-lease.md`).
- **Future transport adapters**: optional D-Bus, Zenoh, ZeroMQ, secured
  TCP/gRPC, or integrator-provided adapters must wrap `psb_service_core` rather
  than duplicating board runtime logic.
- **Daemon and local client names**: `psb-svc` (daemon) and `psbctl` (local CLI).
- **Exclusive serial ownership**: `psb-svc` is the sole active Modbus master for
  all RS-485 ports in its loaded topology while running. Direct-Modbus tools and
  `psb-svc` must never drive the same serial port concurrently.
- **Topology authoring vs. runtime ownership**: demo TUI/GUI/CLI tools talk
  directly to hardware via `psb_modbus_core` during bench bring-up, scanning,
  and interactive `topology.toml` authoring. Once deployed to `psb-svc`, the
  running daemon is the live source of truth for topology, Operator Channel
  Groups, board state, events, and commands; live edits must go through service
  topology RPCs or an explicit reload/restart workflow.
- **Default paths and systemd units**:
  - `/etc/psb/psb-svc.toml`
  - `/etc/psb/topology.toml`
  - `/run/psb/psb-svc.sock`
  - `psb-svc.service` (single instance) and `psb-svc@.service` (per-domain
    template, `Type=simple`, `Restart=on-failure`, `RuntimeDirectory=psb`)
- **Startup behavior and safety**: startup is observe-only (never writes to
  hardware on auto-connect). `psb-svc` loads `topology.toml`, creates runtime
  entries for all configured boards, and treats connection failures as per-board
  `offline` state rather than daemon startup failure.
- **Monitoring model**: fixed poll loop per board, non-blocking cached snapshots
  for read RPCs, and a bounded monotonic event ring supporting both unary batch
  reads (`GetEvents`) and live server streaming (`SubscribeEvents`).
- **Explicit firmware persistence**: runtime operational commands never silently
  save firmware NVS; saving, loading, or factory-resetting configuration
  requires explicit parameter-action commands.
- **Write-control and lease gate**: all mutating operations pass through the
  `psb_service_core` policy gate before touching hardware. Remote/gateway writes
  additionally enforce the service-owned Write Ownership Lease (ADR 009), while
  local Unix-socket clients (`psbctl`) are governed by socket permissions and
  `allow_local_mutating_operations`.
- **Permanent calibration exclusion**: calibration mode, raw DAC sweeps,
  self-calibration, and instrumental calibration are never exposed through
  `psb-svc` or any local/remote adapter; calibration remains exclusive to local
  direct-Modbus factory/bench tools.

## Architecture

### `psb_modbus_core`

Remains the transport-free hardware and topology foundation:

- `PsbSerialBus`, `PsbBoardSession`, and `PsbModbusClient` for serialized RTU
  transactions and best-effort process-level port locking.
- `TopologyConfig` and `topology_rules` shared across interactive authoring
  tools and `psb-svc`.
- `MessageCenter` and canonical system/channel domain types.

### `psb_service_core`

Transport-independent Power Supply Service runtime library:

- Loads daemon configuration (`psb-svc.toml`, including `instance_id` and
  mutation policy flags) and topology (`topology.toml`).
- Owns board runtime lifecycles, auto-connect, per-board poll loops, and
  per-board FIFO command lanes.
- Maintains cached `TopologySnapshot`, `BoardSnapshot`, `ChannelSnapshot`,
  `GroupSnapshot`, and `ServiceSnapshot` projections.
- Maintains the bounded service-wide event ring with monotonic `uint64`
  sequence numbers.
- Enforces the transport-independent write policy gate and authoritative
  service-owned Write Ownership Lease (`expectedLeaseId` preconditions, Lease
  Participant tracking, admin overrides, and Local Override audit attribution).
- Emits structured lifecycle, snapshot, topology, command, and audit events.

### Service Communication Adapters

Adapters bind `psb_service_core` to a concrete transport, translating transport
identity, metadata, and error codes without owning hardware sessions.

`psb_service_grpc` is the baseline adapter:

- Defines `psb.service.v1.PsbService` in `psb_service.proto`.
- Serves gRPC over the Unix domain socket configured by `psb-svc`.
- Propagates caller identity metadata (`x-psb-operator-id`, `x-psb-operator-role`,
  `x-psb-client-kind`) into `ServiceRequestContext` for policy, lease, and audit
  enforcement in `psb_service_core`.
- Maps service-core results and preconditions to canonical gRPC status codes.

### `psb-svc`

Headless daemon executable (`--config`, `--topology`, `--socket`). Initializes
`psb_service_core`, hosts the Unix-domain gRPC server, emits lifecycle and
structured `psb-svc-audit` lines to stdout/stderr for `journald`, and drains
poll loops and serial sessions cleanly on `SIGINT`/`SIGTERM`.

### `psbctl`

Local CLI client (`host/services/psbctl/`) that talks exclusively to `psb-svc` over its
Unix-domain gRPC socket for health/snapshot/event inspection (`--json` and human
output), operational board/channel control, and online topology CRUD/replacement.
See `host/services/psb_svc/README.md` for the complete `psbctl` subcommand reference.

### Demo TUI/GUI/CLI Authoring Tools

Interactive desktop/bench tools remain direct-Modbus clients over
`psb_modbus_core` for hardware bring-up, bus scanning, calibration, and
authoring the shared `topology.toml` file consumed by `psb-svc`:

```text
Topology Authoring Mode:
  demo TUI/GUI/CLI -> direct Modbus scan/debug -> topology.toml

Service Runtime Mode:
  topology.toml -> psb-svc -> psbctl / psb-gateway / system integrators
```

## Snapshot Model

Snapshots are domain-shaped rather than raw-register-shaped:

- **`TopologySnapshot`**: topology `revision`, buses, boards, groups, board
  nicknames, group names, and channel aliases. External IDs use current names
  (`board_id` = board nickname, `group_id` = group name, `group_channel_id` =
  group name + alias); renaming an entity updates its external ID and increments
  `revision`.
- **`BoardSnapshot`**: `board_id`, endpoint (`port`, `baud_rate`, `slave_id`),
  connection state (`offline`, `connecting`, `online`), `last_error`, firmware
  identity (`protocol_major/minor`, `variant_id`, `hw_revision`,
  `firmware_version`, `supported_channels`), system status/capability/fault
  flags, active operating mode, environment readings, `current_unit_exponent`,
  and `ChannelSnapshot` list.
- **`ChannelSnapshot`**: `board_id`, firmware `channel_index`, optional topology
  alias, `capability_flags`, `online` state, live measured voltage/current,
  configured target voltage, and channel `status_flags`.
- **`GroupSnapshot`**: `group_id` and projected `GroupChannelSnapshot` entries
  referencing their backing `board_id` + `channel_index`.
- **`ServiceSnapshot`**: `instance_id`, config/topology paths,
  `topology_revision`, `event_sequence`, `oldest_event_sequence`,
  `event_ring_capacity`, `TopologySnapshot`, and all board and group snapshots.

## Event Model

Every `ServiceEvent` carries a monotonic `uint64 sequence`, `ServiceEventKind`,
`source`, and `text`:

- Lifecycle & connectivity: `ServiceStarted`, `ServiceStopping`,
  `TopologyLoaded`, `BoardConnecting`, `BoardOnline`, `BoardOffline`
- State & messages: `BoardSnapshotUpdated`, `GroupSnapshotUpdated`,
  `MessageRecord`
- Commands & topology mutations: `CommandAccepted`, `CommandFinished`,
  `BoardRenamed`, `GroupRenamed`, `GroupChannelRenamed`

Clients consume events through two RPCs:

- **`GetEvents(after_sequence, limit)`**: unary bounded fetch returning retained
  events after `after_sequence` (up to `limit`) alongside `latest_sequence` for
  non-blocking polling and gateway/CLI cursors. Returns `OUT_OF_RANGE` if
  `after_sequence` precedes the oldest retained event in the ring.
- **`SubscribeEvents(after_sequence)`**: server-streaming RPC. Replays retained
  events after `after_sequence` when non-zero (or returns `OUT_OF_RANGE` if
  evicted), then streams live events; when `after_sequence` is omitted or `0`,
  streams new live events from subscription registration onward.

## gRPC Surface (`psb_service.proto`)

`psb.service.v1.PsbService` groups RPCs into four categories:

1. **Read & Event RPCs**: `Health`, `GetTopology`, `GetSnapshot`, `GetBoard`,
   `GetGroup`, `GetEvents` (unary), `SubscribeEvents` (server stream).
2. **Write Ownership Lease RPCs** (ADR 009): `GetWriteLease`,
   `AcquireWriteLease`, `RenewWriteLease`, `ReleaseWriteLease`,
   `CloseWriteLeaseParticipant`, `ForceReleaseWriteLease`,
   `ForceAcquireWriteLease`.
3. **Operational Write RPCs**: `ConnectBoard`, `ReconnectBoard`,
   `DisconnectBoard`, `SetOperatingMode` (`Normal` / `Automatic` only),
   `SetConfiguredTargetVoltage`, `SendOutputAction`, `SendChannelFaultCommand`,
   `SendParamAction` (system/channel `Save`, `Load`, `FactoryReset`, system
   `SoftwareReset`).
4. **Topology Write RPCs**: `ReplaceTopology`, `SaveTopology`, `AddBoard`,
   `RemoveBoard`, `RenameBoard`, `AddGroup`, `RemoveGroup`, `RenameGroup`,
   `AddGroupChannel`, `RemoveGroupChannel`, `RenameGroupChannel` (all mutating
   topology RPCs support `persist = true/false`; `RemoveBoard` prunes referencing
   group channels and `RenameBoard` updates referencing group channels within the
   same validated transaction).

## Concurrency & Error Handling

- **Snapshot reads** are non-blocking and never trigger inline Modbus I/O.
- **Per-board command lanes**: each board runtime serializes mutating commands
  in FIFO order, while commands targeting distinct boards on separate buses may
  proceed concurrently.
- **Pre-queue policy gate**: every mutating RPC is checked by the
  `psb_service_core` policy gate (and atomic `expectedLeaseId` check for
  gateway-originated requests) before entering a board command lane. Accepted
  writes emit `CommandAccepted`, execute the Modbus transaction, refresh affected
  cached state, and emit `CommandFinished`. Offline targets fail fast with
  `FAILED_PRECONDITION`.
- **Canonical gRPC status mapping**:
  - `NOT_FOUND`: unknown board, group, or channel identifier.
  - `FAILED_PRECONDITION`: target offline/not ready or lease precondition mismatch.
  - `PERMISSION_DENIED`: rejected by deployment write policy, role, or lease ownership.
  - `OUT_OF_RANGE`: requested `after_sequence` evicted from event ring.
  - `INVALID_ARGUMENT`: malformed argument, unsupported calibration mode, or
    topology validation error.

## Security, Logging, and Audit

- Local access to `/run/psb/psb-svc.sock` is controlled by filesystem
  permissions (`RuntimeDirectory=psb`) and `allow_local_mutating_operations`.
- Remote access is never exposed unauthenticated; `psb-gateway` enforces
  authenticated Operator Identities, roles, and Write Ownership Leases before
  forwarding requests over the local Unix socket (ADR 009).
- `psb-svc` writes service lifecycle logs and structured command audit lines
  (`psb-svc-audit kind=command ...`) to stdout/stderr for `journald` capture,
  recording caller identity (`client=`), command type, target IDs, requested
  values, lease/override metadata, and outcome.

## Deployment

`host/deploy_psb_svc_linux.sh` builds the `linux-service-only` preset and packages
`psb-svc`, `psbctl`, `psb-gateway`, `psb_service.proto`, gateway static UI
assets, example TOML configs, and `systemd` units (`psb-svc.service`,
`psb-svc@.service`, `psb-gateway.service`) into a Linux release tarball under
`host/deploy/`. See `host/services/psb_svc/README.md` for full tarball layout,
installation commands, and Ubuntu 24.04 runtime library notes.

## Non-Goals & Deferred Scope

Permanently out of scope:

- Calibration mode, DAC sweep, and calibration coefficient writes through
  `psb-svc` or any service/gateway adapter.
- Raw Modbus register passthrough as a normal service API.

Deferred until concrete deployment requirements arise:

- Direct TCP/gRPC listener on `psb-svc` with TLS token auth or mTLS.
- Optional D-Bus, Zenoh, or ZeroMQ communication adapters over `psb_service_core`.
- Persistent command audit database and audit query API.
- Configurable startup write or cross-board power-sequencing policy.
- Service-backed `--service` mode in `psb_demo_tui` / `psb_demo_cli`.
