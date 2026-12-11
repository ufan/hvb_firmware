# ADR 008: Muon Domain Integration and `psb-gateway` Boundary

Date: 2026-07-27
Status: Accepted (Implemented; Drogon migration and Auth/Write Lease completed per ADR 009; `psb_service_core` consolidated into `Psb::Core` SDK per [ADR 010](010-four-tier-host-architecture-and-sdk.md))

## Purpose

The Jianwei Power Supply System is no longer only board firmware plus local
host tools. With `psb-svc`, it becomes a control-plane power supply domain
service that can be used in two roles:

- As the high-voltage or low-voltage domain controller inside the larger
  muography instrument platform.
- As a standalone production service with browser-facing remote access for
  operators and field engineers.

This ADR extends, but does not replace, the canonical
`psb-svc` service-layer design in
`docs/adr/007-psb-svc-service-layer-architecture.md`.

## Source Context

Within the broader Muon muography instrument platform architecture, the power
supply subsystem operates under the following platform constraints:

- The instrument is a modular scientific platform, not a generic IoT device.
- High voltage, gas, DAQ, pose, health, configuration, reconstruction, and
  application software are independent technical domains.
- PSB belongs to the control plane. It must not be coupled to the high-rate
  scientific data plane.
- Applications must not access hardware directly. The required boundary is:

```text
Hardware
  -> Firmware / domain controller
  -> Service API
  -> Central software
  -> Application
```

- Preferred service contracts are protobuf and gRPC.
- Deployment targets include Linux ARM64 edge appliances, systemd services, and
  Debian packages initially.
- Critical reliability concerns include HV safety, unattended operation,
  watchdog recovery, fault reporting, remote diagnostics, and safe shutdown.

## Decisions

- Keep `psb_service_core` as the reusable transport-independent PSB domain
  runtime and adapter-facing API.
- Keep `psb-svc` as the local service process that owns physical board
  connections and serial ports.
- Treat Unix-domain gRPC as the baseline local integration boundary for
  process-separated clients.
- Treat direct `psb_service_core` linking as an optional in-process integration
  mode for larger domain services that intentionally embed PSB runtime logic.
- Add the production browser/remote capability as a separate gateway process,
  not as a web server inside `psb-svc`.
- The gateway talks to `psb-svc` through the versioned service API. It must not
  open serial ports, parse Modbus registers, duplicate topology management, or
  implement board runtime policy.
- Demo TUI/GUI/CLI tools remain direct-Modbus topology authoring and debug
  tools. They generate the shared topology/grouping config for deployment, but
  they are not production runtime owners when `psb-svc` is running.
- A physical PSB RS485 bus port has one active Modbus master. In deployed
  runtime, that master is `psb-svc`; direct-Modbus tools require the matching
  service instance to be stopped, disconnected, or pointed at a different port.
- The gateway exposes web-native APIs for browsers and operators. Those APIs
  are application-facing and are not the canonical integration API for the
  larger Muon platform.
- Calibration remains excluded from all service and gateway remote APIs.
- Remote write access must be identity-aware and policy-gated. The service-core
  policy gate remains the final enforcement point before hardware mutation.

## Architecture

### Layered View

```text
Browser / standalone operator UI
  -> PSB production gateway
  -> local Unix gRPC / future secured service adapter
  -> psb-svc
  -> psb_service_core
  -> psb_modbus_core
  -> board firmware / physical PSB boards

Muon instrument service / domain aggregation layer
  -> PSB domain service API
  -> local Unix gRPC client or in-process psb_service_core adapter
  -> psb-svc or embedded service runtime
  -> psb_modbus_core
  -> board firmware / physical PSB boards
```

### `psb_service_core`

`psb_service_core` remains the stable source-level API for service adapters and
in-process integrators. It owns the PSB domain model:

- configured topology
- board and group lifecycle
- cached board/channel/group snapshots
- event stream and sequence numbers
- command serialization
- write-policy gate
- audit sink
- service API version metadata

It must not depend on HTTP, WebSocket, TLS, web sessions, frontend schemas,
system-specific Muon orchestration, or browser UI concerns.

### `psb-svc`

`psb-svc` remains the local daemon and hardware owner. It should be deployable
as one or more systemd instances on a Linux edge appliance.

Recommended production default for distinct HV and LV domains:

- run separate instances when HV and LV have different hardware buses,
  lifecycle, safety policy, fault isolation, or maintenance windows
- use instance-specific names such as `psb-svc@hv.service` and
  `psb-svc@lv.service`
- use instance-specific config, topology, socket, runtime directory, and logs

A single multi-domain instance remains acceptable for bench systems or tightly
coupled deployments where HV/LV topology and policy are intentionally managed
together.

### Production Gateway

The production gateway is a separate process named `psb-gateway`
(`host/services/psb_gateway/`).

Responsibilities:

- Serve the standalone browser UI and HTTP/SSE web API.
- Authenticate operators and propagate browser/API caller identity into
  service-core request metadata (ADR 009).
- Provide HTTP read APIs for snapshots, topology, health, versions, operator
  identity, write-lease status, and bounded recent events.
- Provide non-blocking Server-Sent Events (`/api/events/stream`) for live
  service updates.
- Provide role- and lease-gated operational write APIs backed by
  `psb_service_core` policy and `expectedLeaseId` enforcement (ADR 009).
- Expose deployment-safe diagnostics for operators.
- Preserve the same topology and naming rules used by `psb-svc`, demo TUI, and
  CLI.

Non-responsibilities:

- no serial-port ownership
- no direct Modbus
- no independent topology schema
- no calibration
- no hidden board runtime cache that diverges from `psb-svc`
- no replacement for the Muon system integration API

### Gateway Technology

`psb-gateway` is implemented in C++ on **Drogon** (`host/services/psb_gateway/`) for
HTTP routing, non-blocking SSE streaming, static asset serving, operator
authentication, and service-owned Write Ownership Lease integration (see
`docs/adr/009-gateway-auth-and-write-ownership-lease.md`; an early read-only
`cpp-httplib` prototype was retired in favor of Drogon).

### Muon Domain Integration

The larger Muon instrument should treat PSB as a peer control-plane domain
service.

The preferred integration contracts are:

- protobuf/gRPC for process-separated integration
- `psb_service_core` source API for deliberate in-process embedding
- future Zenoh adapter only when distributed pub/sub is required by the Muon
  deployment architecture

The Muon aggregation layer should see domain-shaped concepts, not raw board
registers:

- service instance identity such as `hv`, `lv`, `bench`, or deployment-defined
  names
- board and group topology
- channel snapshots
- freshness and degraded-state information
- command result and audit events
- version and provenance metadata

The Muon integration layer should not depend on the standalone gateway's HTTP
API. The gateway exists for standalone operator access; the Muon platform should
reuse the service API directly.

### Topology Authoring Versus Runtime Ownership

The project supports two distinct workflows:

```text
Topology Authoring Mode
  local demo TUI/GUI/CLI
  -> direct Modbus scan, debug, grouping wizard
  -> shared topology.toml

Service Runtime Mode
  shared topology.toml
  -> psb-svc
  -> gateway, psbctl, Muon integration, or other service clients
```

The demo TUI/GUI is intentionally not migrated on top of `psb-svc` by default.
It remains useful before deployment because it can discover boards, exercise
direct Modbus behavior, run local debug/factory flows, and author the topology
and Operator Channel Group config interactively.

Once `psb-svc` is running, it is the live source of truth. Gateway and Muon
integration clients read topology/groups through the service API. Tools must
not silently modify the active topology file behind the daemon's back; they
either use service topology APIs or produce an offline config artifact that is
deployed through an explicit reload/restart workflow.

The mode boundary is also a serial ownership boundary. `psb-svc` and a
direct-Modbus TUI/GUI/CLI cannot both act as masters on the same RS485 port.
The shared Modbus core should fail fast on concurrent process ownership rather
than relying on timeouts or corrupted bus traffic to reveal the mistake.

## API Boundary

### Canonical Domain API

The canonical API is the combination of:

- `psb_service_core` source API for local adapters and in-process integrators
- `psb_service.proto` for process-separated clients

API versioning must communicate:

- service-core API version
- protobuf schema version
- daemon version
- board firmware version
- board protocol version
- board variant and hardware revision
- topology revision

Compatible minor releases should preserve source-level API compatibility for
`psb_service_core` and wire compatibility for protobuf clients.

### Gateway API

The gateway API is a product-facing web API (`host/services/psb_gateway/README.md`). It
may evolve independently from the service API, but remains a strict projection
of `psb-svc` data, leases, and commands:

- Read and event endpoints: `GET /api/health`, `GET /api/topology`,
  `GET /api/snapshot`, `GET /api/events` (unary bounded replay), and
  `GET /api/events/stream` (non-blocking SSE).
- Identity and lease endpoints: `GET /api/me` and
  `/api/write-lease/{acquire,renew,release,force-release,force-acquire}`
  (defined in `docs/adr/009-gateway-auth-and-write-ownership-lease.md`).
- Operational write endpoints: board `connect`/`reconnect`/`disconnect`,
  operating mode (`normal`/`automatic`), channel `target-voltage`, channel
  `output` actions, channel `fault` clear commands, and system/channel `params`
  persistence actions, gated behind `allow_writes = true`, role authorization,
  and `expectedLeaseId` preconditions.
- Static login-first browser UI (`/`, `/index.html`).
- Explicit `501` responses for deferred gateway topology-mutation routes and
  permanently unsupported calibration routes.

## Security

Security is layered:

- `psb-svc` local Unix socket permissions control local machine access.
- `psb_service_core` write-policy gate controls hardware mutation.
- `psb-gateway` controls remote authentication, browser sessions, CSRF-safe
  writes, authorization, and network exposure.
- systemd and deployment packaging control users, groups, runtime directories,
  file permissions, service restarts, and logs.

Remote read access must still be authenticated for production deployments
because it exposes topology, live hardware status, operational state, and
possibly instrument availability.

Remote write access must be stricter:

- role-based
- auditable
- tied to a client/session identity
- mapped into the service-core policy context
- rejectable by deployment policy even if the gateway accepts the request shape

Calibration is explicitly outside remote access.

## Deployment Modes

### Standalone PSB Appliance

Use when PSB is operated as its own field or lab service.

```text
psb-svc
psb-gateway
browser clients
optional local psbctl
```

The gateway is the primary operator surface. `psbctl` remains the local
diagnostic and deployment tool.

### Muon Integrated Edge Appliance

Use when PSB is part of a full muography instrument.

```text
psb-svc@hv
psb-svc@lv
Muon domain aggregation / instrument service
central application services
optional psb-gateway for local maintenance
```

The Muon aggregation layer uses the PSB service API. The gateway, if present,
is a maintenance/operator tool and not the integration backbone.

### Development And Bench

Use when iterating on boards, topology, and service behavior.

```text
demo TUI/CLI direct Modbus for scan/debug/config authoring
single psb-svc instance for runtime smoke
psbctl against psb-svc
optional lab web demo or development gateway
```

Security may be relaxed only for local development and must not become the
production default.

## Reliability And Operations

The service and gateway must support field operation:

- degraded state reporting when a board, channel, adapter, or gateway path is
  unhealthy
- watchdog-friendly process behavior
- clean SIGTERM shutdown
- journald-visible logs
- structured command audit lines
- version and topology provenance
- read APIs that remain responsive when a board is offline
- explicit stale/offline timestamps and ages
- no startup writes unless a future startup policy explicitly enables them

Gateway failure must not stop `psb-svc` board monitoring or local control.
`psb-svc` failure must make gateway state clearly unavailable rather than
serving stale data as if it were live.

## Deferred Scope

- Remote topology mutating commands through `psb-gateway`.
- Aggregating multiple simultaneous `psb-svc@hv` and `psb-svc@lv` instances
  behind a single `psb-gateway` process.
- Direct TCP gRPC listener policy, Zenoh adapter, and D-Bus adapter scope.
- TLS termination packaging, Debian (`.deb`) packaging, and RAUC/Mender OTA
  integration.
