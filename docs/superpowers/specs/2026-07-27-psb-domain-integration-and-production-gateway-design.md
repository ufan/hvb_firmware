# PSB Domain Integration and Production Gateway Design

Date: 2026-07-27

## Purpose

The Jianwei Power Supply System is no longer only board firmware plus local
host tools. With `psb-svc`, it becomes a control-plane power supply domain
service that can be used in two roles:

- As the high-voltage or low-voltage domain controller inside the larger
  muography instrument platform.
- As a standalone production service with browser-facing remote access for
  operators and field engineers.

This spec extends, but does not replace, the canonical
`psb-svc` service-layer design in
`docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`.

## Source Context

The Muon platform context comes from `https://github.com/ufan/muon_docs` at
commit `126d0810cefa4f2c7d39a428a86884c04a581931`.

Relevant platform constraints:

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

The production gateway is a separate process, tentatively named
`psb-gateway`.

Responsibilities:

- Serve the standalone browser UI and web API.
- Translate browser/session identity into service-core identity metadata.
- Provide HTTP read APIs for snapshots, topology, health, versions, and recent
  events.
- Provide WebSocket or Server-Sent Events for live service updates.
- Provide controlled write APIs only after authentication, authorization, and
  deployment policy are defined.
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

### Gateway Technology Direction

Gateway Slice 1 uses `cpp-httplib` intentionally as a proof-slice dependency:
it is small, C++17-friendly, easy to package for ARM64, sufficient for
read-only HTTP/SSE projection, and keeps the first gateway slice focused on
the service boundary rather than web framework integration.

This is not a final commitment for the write-enabled, end-user-facing
production gateway. Before adding rich browser workflows or remote write
mutations, the project should run a decision gate for a production web
framework. Drogon is the preferred candidate to evaluate because it provides
first-class routing, controllers, filters, middleware, WebSocket support,
static asset serving, JSON handling, and application-server structure. That
structure is a better match once the gateway owns sessions, permissions,
operator actions, richer UI state, and long-lived browser connections.

Boost.Beast remains a fallback candidate when low-level transport control,
connection lifecycle management, or custom backpressure matters more than web
application productivity. Continuing with `cpp-httplib` is acceptable only if
the write surface remains narrow and production hardening such as TLS,
authentication, rate limiting, and request policy is provided by a reverse
proxy or another deployment layer.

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

The gateway API is a product-facing web API. It may evolve independently from
the service API, but it must be a projection of service API data and commands.

Initial production gateway scope:

- read-only health and version endpoint
- read-only topology endpoint
- read-only full snapshot endpoint
- board and group detail endpoints
- event streaming endpoint
- static browser UI
- explicit unsupported response for calibration and disabled write APIs

Write APIs are deferred until identity, roles, operator ownership, and
deployment policy are specified.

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

## Testing Strategy

Core/service tests:

- service API version and protobuf version are published
- read-only snapshot APIs expose service instance identity
- write policy receives gateway-provided identity metadata
- calibration is absent from service and gateway-accessible APIs

Gateway tests:

- gateway starts without owning serial ports
- health endpoint reflects `psb-svc` reachable and unreachable states
- HTTP snapshot output matches service snapshot input
- event stream reconnects and resumes from retained service sequence numbers
- disabled write endpoints return explicit errors
- unauthenticated production-mode requests are rejected

Deployment tests:

- systemd units can run `psb-svc` and `psb-gateway` separately
- instance-specific `psb-svc@hv` and `psb-svc@lv` paths do not collide
- Linux ARM64 package includes binaries, units, configs, static UI assets, and
  README
- package smoke test runs on the Firefly ARM64 board against attached hardware

## Open Deferrals

- Drogon production gateway evaluation before rich UI or write-enabled gateway
  work.
- Gateway authentication mechanism.
- Role and permission schema.
- Operator command ownership and lock model.
- TCP gRPC listener policy.
- Zenoh adapter scope.
- D-Bus adapter scope.
- Debian package implementation.
- RAUC or Mender OTA integration.
- Production browser UI design.

## Implementation Status

Last updated: 2026-07-29

### Implemented

- Service instance identity is loaded from `psb-svc` config and published
  through service-core snapshots, gRPC health, and gRPC service snapshots.
- `psb-svc@.service` provides an instance-safe systemd template for separated
  HV/LV deployments.
- `psb-gateway` runs as a separate C++ HTTP/SSE process above `psb-svc`.
- `cpp-httplib` is documented as the Slice 1 proof dependency, with Drogon
  evaluation deferred before rich UI or write-enabled production gateway work.
- Gateway Slice 1 read APIs are implemented:
  - `GET /api/health`
  - `GET /api/topology`
  - `GET /api/snapshot`
  - `GET /api/events`
  - `GET /api/events/stream`
- Gateway static browser UI displays live health/snapshot data, board cards,
  channel measurements, a local write-mode switch, board
  connect/reconnect/disconnect controls, and channel output controls.
- Gateway production mode supports API-key-protected reads through
  `x-psb-api-key`.
- Initial gateway write endpoints are implemented behind `allow_writes = true`
  and API-key authorization:
  - `POST /api/boards/<board>/connect`
  - `POST /api/boards/<board>/reconnect`
  - `POST /api/boards/<board>/disconnect`
  - `POST /api/boards/<board>/mode/normal`
  - `POST /api/boards/<board>/mode/automatic`
  - `POST /api/boards/<board>/channels/<index>/target-voltage`
  - `POST /api/boards/<board>/channels/<index>/output/enable`
  - `POST /api/boards/<board>/channels/<index>/output/disable`
  - `POST /api/boards/<board>/channels/<index>/output/kill`
  - `POST /api/boards/<board>/channels/<index>/output/zero`
  - `POST /api/boards/<board>/channels/<index>/fault/clear-active`
  - `POST /api/boards/<board>/channels/<index>/fault/clear-history`
  - `POST /api/boards/<board>/params/save`
  - `POST /api/boards/<board>/params/load`
  - `POST /api/boards/<board>/params/factory-reset`
  - `POST /api/boards/<board>/channels/<index>/params/save`
  - `POST /api/boards/<board>/channels/<index>/params/load`
  - `POST /api/boards/<board>/channels/<index>/params/factory-reset`
- Topology mutating gateway paths return explicit "deferred to write-enabled
  gateway slice" errors.
- Calibration gateway paths return permanent unsupported errors.
- Linux tarball packages `psb-svc`, `psbctl`, `psb-gateway`, protobuf schema,
  example configs, systemd units, and static gateway UI assets.
- Firefly ARM64 read smoke passed against real boards on `/dev/ttyS4` using
  the available `/home/firefly/.psb_demo_app/topology.toml`: 4 configured
  boards, live gateway health/snapshot/SSE verified.
- Firefly ARM64 patched gateway smoke for commit `e6d713e` passed against the
  live `psb-svc` socket: 4 configured boards, 3 online, gateway read APIs
  returned real board state, `allow_writes = false` rejected writes at the
  gateway with `403`, and `allow_writes = true` forwarded the command to the
  service where current service policy rejected it with `403`.
- Firefly ARM64 package smoke for commit `3d8283a` passed from the packaged
  binaries/static assets: the gateway served the browser controls, a temporary
  `psb-svc` with `allow_local_mutating_operations = true` and gateway
  `allow_writes = true` accepted `POST /api/boards/hv-up/connect` and
  `POST /api/boards/hv-up/reconnect`, both returned `200`, and post-smoke
  service health reported 4 configured boards and 4 online.
- Firefly ARM64 safe gateway smoke for board/channel configuration endpoints
  passed against real boards on `/dev/ttyS4`: target-voltage, operating-mode,
  fault-clear, and param-action routes reached the service lease gate and
  returned `409` for stale/no active lease without issuing hardware writes;
  service health remained 4 configured boards and 4 online.

### Deferred

- Remaining remote topology mutating commands through the gateway.
- Role and permission schema.
- Operator ownership and lock model.
- TLS termination.
- Debian packaging.
- Production browser UI polish.
- Gateway integration with separate `psb-svc@hv` and `psb-svc@lv` instances.
