# ADR 009: `psb-gateway` Auth and Service-Owned Write Ownership Lease

Date: 2026-07-28
Status: Accepted (Implemented; `psb_service_core` consolidated into `Psb::Core` and gateway UI unified in `host/web/` per [ADR 010](010-four-tier-host-architecture-and-sdk.md))

## Purpose

An early `psb-gateway` prototype had only a coarse guard (`x-psb-api-key` + `allow_writes = true`).
This ADR defines the production operator authorization contract:
authenticated operator identity, role-based write permission,
time-limited service-owned write ownership lease, and audit attribution.

This ADR extends:

- `docs/adr/007-psb-svc-service-layer-architecture.md`
- `docs/adr/008-muon-domain-integration-and-gateway-boundary.md`

## Decisions

- Keep `psb-svc` as the only process that owns boards and serial ports.
- Treat `psb-svc` as the single source of truth for topology, groups,
  board/channel state, service events, and hardware command execution.
- Treat `psb-gateway` as a browser/HTTP access adapter and view into
  `psb-svc`; it must not become the owner of topology or groups.
- Keep `psb_service_core` as the final transport-independent write-policy
  gate before hardware mutation.
- Add production gateway authentication in the gateway layer, then propagate
  identity into service command context.
- Keep the authoritative write ownership lease in `psb-svc`/`psb_service_core`
  so multiple Gateway Processes or local service clients cannot create
  independent write-ownership islands.
- Apply Write Ownership Lease requirements only to remote/browser gateway
  clients. Local `psbctl` and other local Unix-socket service clients are
  governed by local socket permissions and the Service Write Policy Gate, not
  by the gateway operator lease.
- Do not expose calibration through the gateway under any role, lock, or local
  override.
- Use a Power Supply Service Instance-wide write ownership lease
  (`service_instance`). Per-board or per-Operator-Channel-Group leases are
  deferred.
- `psb-gateway` runs on **Drogon** (`host/services/psb_gateway/`).
- Treat static API keys (`sha256:<hex>`) as bootstrap credentials until external
  identity providers or site-wide user management are required.

## Ubiquitous Language

- **Operator Identity**: authenticated human or integration client identity
  attached to gateway requests and propagated to service audit records.
- **Credential Type**: whether an Operator Identity credential represents one
  accountable principal (`individual`) or a deliberately shared credential
  (`shared`) with weaker attribution.
- **Operator Role**: deployment-defined permission set assigned to an
  Operator Identity.
- **Write Ownership Lease**: a time-limited exclusive permission for one
  remote/browser Operator Identity to issue mutating commands through a
  Gateway Process within a Power Supply Service-owned Write Scope.
- **Lease Participant**: one active browser tab/session authenticated as the
  Operator Identity that owns the current Write Ownership Lease.
- **Write Scope**: the target range controlled by a Write Ownership Lease.
  The current contract uses one Power Supply Service Instance scope
  (`service_instance`).
- **Power Supply Service Instance**: one running `psb-svc` daemon with its own
  service identity, config, topology file, local API socket, event stream, and
  board ownership boundary.
- **Gateway Process**: one running `psb-gateway` adapter process that exposes
  HTTP/browser access to a Power Supply Service Instance.
- **Operator Channel Group**: a topology-defined group of board channels,
  named for operator workflow. It is not a service instance or gateway
  instance.
- **Command Audit Record**: stable audit record of mutating service commands,
  including identity, role, target, result, timestamp, and reason.

## Architecture

```text
Browser / client
  -> psb-gateway auth filter
  -> gateway operator context
  -> gateway role policy
  -> local Unix gRPC client metadata
  -> psb-svc gRPC adapter
  -> psb_service_core ServiceRequestContext
  -> atomic Service Write Policy Gate + expected lease check
  -> board runtime command lane
  -> Modbus board
```

The gateway owns browser-facing authentication, authorization, and lease
ergonomics. The service owns the authoritative lease state, final hardware
write policy, and command audit records. Both layers must reject unsafe writes
independently:

- gateway rejects unauthenticated or unauthorized writes before calling
  `psb-svc`
- `psb-svc` rejects writes when its deployment policy disables mutation or
  when the command is lease-conflicting, invalid for current hardware state,
  or outside the caller's propagated permission
- Gateway-side lease reads are for UI state and fast preflight only. The
  authoritative lease decision happens inside `psb_service_core` at command
  acceptance time.

The Write Ownership Lease is a remote-operator coordination primitive, not a
universal local maintenance lock. Local `psbctl` writes do not need to acquire
the gateway lease; they still pass through local Unix-socket access control,
deployment write policy, command validation, and audit attribution.

If a local Unix-socket client issues a mutating command while a remote/browser
Operator Identity holds the gateway lease, `psb-svc` must allow or reject the
local command according to local policy, not the gateway lease. If the local
command is accepted, `psb-svc` records it as a local override of the active
remote lease so operators can reconstruct what happened.

A Local Override is audit-only. It does not release, invalidate, shorten,
transfer, or otherwise modify the active remote Write Ownership Lease.
Only the current remote lease holder should receive an active browser
notification when the gateway observes a Local Override event for its Power
Supply Service Instance.

## Service, Gateway, And Groups

This spec reserves **service** for `psb-svc`, the Power Supply Service daemon.
`psb-svc` owns the underlying buses and boards and is the single source of
truth for topology and Operator Channel Groups.

That runtime ownership does not require migrating the demo TUI/GUI onto
`psb-svc`. In Topology Authoring Mode, local demo tools may talk directly to
boards through `psb_modbus_core` to scan hardware and generate the shared
topology/grouping config. In Service Runtime Mode, the deployed `psb-svc`
loads that config and becomes the live source of truth.

This is also a physical serial-bus ownership rule. A PSB RS485 port has one
active Modbus master. A direct-Modbus authoring/debug tool may use the port
only when the matching `psb-svc` instance is stopped, disconnected, or not
configured for that port.

`psb-gateway` is a Gateway Process. It presents browser/HTTP views and
enforces browser-facing authentication, authorization, and lease ergonomics,
but it does not own topology, groups, board state, write ownership, or command
execution.

The `group` concept in `psb_modbus_core` maps to an Operator Channel Group:
a user-defined topology object that contains `board_nickname/channel_index`
members with operator-facing aliases. It does not map to a Gateway Process or
Power Supply Service Instance.

Future group-scoped leases may use Operator Channel Groups as narrower write
scopes, for example `group:detector_bias`. That is a lease scope over topology
objects, not an instance boundary.

## Operator Identity

`psb-gateway` configuration defines a static operator table:

```toml
[[operator]]
id = "bench-operator"
display_name = "Bench Operator"
api_key_hash = "sha256:..."
credential_type = "individual"
roles = ["operator"]

[[operator]]
id = "bench-shared"
display_name = "Bench Shared"
api_key_hash = "sha256:..."
credential_type = "shared"
roles = ["viewer"]
```

Rules:

- `id` is the stable identity used in audit records.
- `display_name` is UI text only.
- `api_key_hash` authenticates the caller for production deployments.
- Plain `api_key` is accepted only for lab/demo compatibility and example
  configs. Production examples and docs should prefer hashed keys.
- `credential_type` is either `individual` or `shared`.
- `roles` controls authorization.
- Duplicate `id` values are invalid config.
- Empty `api_key` values are invalid when gateway auth is required.
- Empty `api_key_hash` values are invalid for production operator entries.
- If both `api_key` and `api_key_hash` are present for one operator, the config
  is invalid.
- Missing or unknown `credential_type` values are invalid when gateway auth is
  required.
- API keys must not be logged.
- `individual` means audit may treat the identity as one accountable human or
  integration client.
- `shared` means audit must treat the identity as a shared credential identity,
  not a specific human.

This is intentionally static because the project does not yet have user
management, password storage, OAuth, or deployment-wide identity provider
requirements. Later production deployments may replace the static table with
OIDC, mTLS, reverse-proxy identity headers, or another site identity system.

API-key hash format:

- Static operator keys use `sha256:<hex>` digests.
- Hash comparison must be constant-time.
- Raw API keys must not appear in audit logs, service events, or normal gateway
  logs.
- Stronger password/key storage such as Argon2id remains deferred until the
  project has real user-management requirements.

Legacy compatibility:

- If one or more `[[operator]]` entries exist, the gateway uses only the
  operator table.
- If no `[[operator]]` entries exist and legacy `api_key` is configured, the
  gateway synthesizes a deprecated shared identity:
  - `id = "legacy-api-key"`
  - `display_name = "Legacy API Key"`
  - `credential_type = "shared"`
  - roles are `["viewer"]` when `allow_writes = false`
  - roles are `["operator"]` when `allow_writes = true`
- The synthesized shared identity may not acquire a write lease unless
  `allow_shared_write_lease = true`.
- Legacy API-key identity mode is retained only for backward compatibility with
  single-key configs and emits a startup warning.

## Roles And Permissions

Operator roles:

| Role | Read | Acquire Lease | Force Lease | Board Connect | Board Disconnect | Channel Output | Topology Write | Calibration |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `viewer` | yes | no | no | no | no | no | no | no |
| `operator` | yes | yes | no | yes | yes | yes | no | no |
| `maintainer` | yes | yes | no | yes | yes | yes | yes | no |
| `admin` | yes | yes | yes | yes | yes | yes | yes | no |

Enforced role behavior:

- `viewer` provides authenticated read-only access.
- `operator` grants operational board/channel write access and normal lease
  acquire/renew/release.
- `admin` grants operational write access plus `force-release` and
  `force-acquire` of active remote gateway leases.
- `maintainer` and `admin` roles are parsed and surfaced in operator identity
  metadata, while gateway topology-write routes remain deferred (`501`).

Calibration remains permanently denied for every role.

## Write Ownership Lease

The gateway exposes the Power Supply Service Instance-wide lease owned by
`psb-svc`:

- `GET /api/write-lease`
- `POST /api/write-lease/acquire`
- `POST /api/write-lease/renew`
- `POST /api/write-lease/release`
- `POST /api/write-lease/force-release`
- `POST /api/write-lease/force-acquire`

Lease fields:

```json
{
  "ok": true,
  "held": true,
  "leaseId": "lease-01J8Z4EXAMPLE",
  "ownerId": "bench-operator",
  "ownerDisplayName": "Bench Operator",
  "credentialType": "individual",
  "scope": "service_instance",
  "participantCount": 2,
  "forceAcquired": false,
  "expiresAtUnixMs": 1785212345000,
  "ttlMs": 30000
}
```

Rules:

- Reads do not require a lease.
- `leaseId` is an opaque service-generated lease identity. Clients must not
  parse it or infer ordering from it.
- `leaseId` is generated by `psb_service_core` at lease creation.
- `leaseId` remains stable across renewals and Lease Participant changes.
- `leaseId` changes on normal acquire, auto-acquire, and admin force-acquire.
- `leaseId` is absent or empty when no lease is held.
- Mutating gateway commands require a valid lease held by the same Operator
  Identity.
- A Write Ownership Lease is owned by Operator Identity, not by one browser
  tab. Multiple active browser tabs/sessions authenticated as the same
  Operator Identity may participate in the same lease.
- Gateway implementations track Lease Participants so a same-identity tab can
  continue work smoothly when an operator opens another tab.
- Renew/write/release checks require the same Operator Identity as the lease
  owner. They do not require the same browser tab that originally acquired the
  lease.
- Local `psbctl` and other local Unix-socket service clients do not acquire or
  consume the gateway write lease.
- If a local Unix-socket client accepts a mutating command while a remote
  gateway lease is active, the command result includes or emits local override
  audit metadata.
- A Local Override does not change lease ownership or expiry.
- Lease ownership is checked atomically by `psb_service_core` when a mutating
  gateway-originated command is accepted. A separate gateway-side "validate
  lease, then command" flow is not authoritative because the lease could
  expire, be released, or be taken by another operator between the two
  operations.
- Gateway-originated mutating commands include `expectedLeaseId` as a lease
  precondition.
- Browser clients supply `expectedLeaseId` explicitly with each mutating HTTP
  request. The gateway may keep session-side lease state for UI ergonomics, but
  it must not replace the tab's explicit lease precondition with server-side
  state.
- For command requests, `expectedLeaseId` is carried in the JSON request body,
  not an HTTP header. It is part of the command precondition and should be
  tested with the rest of the command payload.
- `psb_service_core` accepts a gateway-originated mutating command only when
  caller identity owns the active lease, active `leaseId == expectedLeaseId`,
  the lease is not expired, and role/policy/command validation passes.
- Missing `expectedLeaseId` is rejected for normal gateway writes.
- Stale or mismatched `expectedLeaseId` is rejected as a lease precondition
  failure and maps to HTTP `409`.
- Auto-acquire is the exception: the gateway first acquires a lease, then uses
  the returned `leaseId` as `expectedLeaseId` for the original command in the
  same user action.
- Operators with `credential_type = "shared"` may not acquire or renew a write
  lease by default.
- Bench/lab deployments may set `allow_shared_write_lease = true` to permit
  shared credentials with a write-capable role to acquire the lease.
- When a shared credential owns the lease, gateway UI and audit output must
  present it as a shared credential rather than a human operator.
- A lease has a default TTL of 30 seconds and a configurable maximum TTL.
- The owner may renew before expiry.
- The owner may release explicitly.
- Another operator may acquire only after expiry.
- `admin` may force-release a lease held by another Operator Identity.
- `admin` may force-acquire a lease held by another Operator Identity,
  replacing the previous owner with the admin identity.
- Admin force-acquire transfers lease ownership but does not automatically add
  the admin's current browser tab/session as a Lease Participant.
- A force-acquired lease may have `participantCount = 0`. It remains valid
  until explicit release or TTL expiry; zero participants do not immediately
  release a force-acquired lease.
- If the admin later performs normal browser activity under the force-acquired
  lease, that browser tab/session may become a Lease Participant through the
  normal participant-tracking path.
- `forceAcquired` describes how the current lease ownership began. It is
  immutable for the lifetime of that lease generation and remains `true` even
  if the admin later gains Lease Participants through normal browser activity.
- Force-release and force-acquire are audited operator override actions and
  must include previous owner, admin identity, scope, and timestamp. A reason
  string is optional and is included in audit records when provided.
- Browser sessions participating in the previous owner's lease receive an
  active notification when an admin force-releases or force-acquires that
  lease.
- `psb-svc` restart clears the lease.
- Gateway restart does not clear the lease unless it is the only process
  supervising and restarting the matching `psb-svc` instance.
- Lease state is held in memory in `psb_service_core`. Persistent lease recovery
  across service restarts is deferred.
- The lease gates command acceptance, not command completion. If a mutating
  command is accepted while the lease is valid, it may complete after the lease
  expires.
- Lease expiry blocks subsequent commands but does not cancel already accepted
  commands.
- Browser UI may auto-renew while the operator's browser tab/session remains
  open, including when the tab is idle or backgrounded.
- Browser UI must attempt a best-effort lease release when the tab/session is
  closed. For identity-owned leases, this removes that tab/session as a Lease
  Participant.
- Closing one browser tab must not release the lease while other Lease
  Participants for the same Operator Identity remain active.
- Clicking explicit Release in any participating browser tab releases the
  entire identity-owned lease for that Operator Identity.
- A normal browser-acquired lease is also released when the last Lease
  Participant closes or when the TTL expires.
- A force-acquired lease with zero participants is released only by explicit
  release, admin force-release, or TTL expiry.
- Lease TTL expiry remains the fallback when browser close/unload signaling
  does not reach the gateway or service.
- Renewal failure must not be presented as cancellation of an already accepted
  command, but the UI must make loss of lease ownership visible before later
  write attempts.
- Browser UI may auto-acquire the lease on the first attempted mutating action
  when the current Operator Identity is eligible and the lease is free.
- Auto-acquire failure must be reported as a write precondition failure rather
  than silently dropping the requested command.
- When auto-acquire succeeds, the gateway executes the original mutating
  command as part of the same user action. The browser must not require a
  second click merely because the lease was acquired first.

## Request Flow

Read request:

```text
client -> gateway
gateway authenticates API key
gateway builds OperatorContext
gateway confirms read permission
gateway calls psb-svc read API
gateway returns projection
```

Write request:

```text
client -> gateway
gateway authenticates API key
gateway checks role permission
gateway auto-acquires lease if needed and eligible
gateway calls psb-svc command API with identity metadata and expectedLeaseId
psb-svc atomically applies Service Write Policy Gate and expected lease check
psb-svc emits command audit record
gateway maps command result to HTTP response
```

## Gateway HTTP API

Authentication:

- Existing `x-psb-api-key` remains accepted.
- The gateway resolves the key to an Operator Identity.
- Unknown keys return `401`.
- Authenticated but unauthorized requests return `403`.
- Production mode requires authentication for all gateway API endpoints,
  including reads.
- `viewer` is an authenticated read-only role, not anonymous access.
- Static assets such as `/` and `/index.html` may be served without API
  authentication so the browser can load the app shell.
- If `require_api_key = false` and `allow_writes = false` (default), the gateway
  exposes anonymous demo reads through a synthetic read-only identity:
  - `id = "anonymous"`
  - `display_name = "Anonymous"`
  - `credential_type = "shared"`
  - roles = `["viewer"]`
  - lease acquisition is denied
- For isolated lab/bench deployments, setting both `require_api_key = false` and
  `allow_writes = true` enables passwordless bench writes: `psb-gateway` emits a
  startup warning, grants the synthetic `anonymous` identity
  `["operator", "maintainer"]` roles, and transparently acquires/renews an
  `anonymous` service-owned write lease on mutations (still returning `409` if
  another operator holds an active lease).

Identity endpoint:

- `GET /api/me`

Response:

```json
{
  "ok": true,
  "operator": {
    "id": "bench-operator",
    "displayName": "Bench Operator",
    "credentialType": "individual",
    "roles": ["operator"]
  }
}
```

Write lease endpoints:

- `GET /api/write-lease`
- `POST /api/write-lease/acquire`
- `POST /api/write-lease/renew`
- `POST /api/write-lease/release`
- `POST /api/write-lease/force-release`
- `POST /api/write-lease/force-acquire`

These endpoints are gateway projections of service-owned lease operations.
The gateway must not maintain an independent production lease for the same
Power Supply Service Instance.

Force endpoints require `admin` role and are rejected for `viewer`, `operator`,
and `maintainer`.

Existing write endpoints keep the same URLs but require:

- authenticated Operator Identity
- role permission
- valid write ownership lease
- matching `expectedLeaseId` supplied by the browser request
- gateway config `allow_writes = true`
- service policy allowing local mutating operations

This list applies to gateway HTTP write endpoints only. It does not change the
authorization model for `psbctl` commands over the local Unix socket.

Command request bodies carry the lease precondition:

```json
{
  "expectedLeaseId": "lease-01J8Z4EXAMPLE"
}
```

Commands with additional parameters include `expectedLeaseId` beside those
parameters in the same JSON object.

`allow_writes` is a deployment kill switch, not a permission mechanism:

- if `allow_writes = false`, every gateway write fails even for an `admin`
  identity that holds a lease
- if `allow_writes = true`, writes still require role permission and lease
  ownership
- browser UI must distinguish deployment-disabled writes from unauthorized
  writes and lease-missing writes
- `allow_writes` is a static configuration setting and cannot be modified
  through the HTTP/browser API

## Service Identity Propagation

`psb_service_grpc` propagates gateway identity into gRPC metadata for mutating
RPCs:

- `x-psb-operator-id`
- `x-psb-operator-role`
- `x-psb-client-kind` (`gateway`)

`psb-svc` maps metadata into `ServiceRequestContext.clientIdentity`.

Audit identity format:

```text
gateway:bench-operator role=operator
```

This preserves source compatibility for `GrpcClient` users while making
gateway-originated commands distinguishable from `psbctl` commands.

## Browser UI

The static browser UI (`host/services/psb_gateway/static/index.html`) uses a
login-first, automatic-lease operator UX:

- **Login-first session header**: opens signed out and prompts for an operator
  credential (supplied as `x-psb-api-key`), validating identity via `GET /api/me`
  and displaying the active Operator Identity, credential type (`individual` vs.
  `shared`), assigned roles, and live session/lease status.
- **Automatic lease lifecycle**: normal browser workflows hide manual
  acquire/renew/release buttons and manage the service-owned Write Ownership
  Lease automatically:
  - acquires or joins the lease on sign-in (and before write attempts when
    eligible) via `POST /api/write-lease/acquire` with a per-tab `participantId`;
  - renews in the background while the session remains open via
    `POST /api/write-lease/renew` (`expectedLeaseId` + `participantId`);
  - sends a best-effort release via `POST /api/write-lease/release`
    (`keepalive: true` on `pagehide` or explicit Logout).
  - API/batch clients and administrative tools retain direct access to all
    `/api/write-lease/{acquire,renew,release,force-release,force-acquire}`
    endpoints.
- **Multi-tab Lease Participants and admin overrides**:
  - same-identity browser tabs share an active lease as Lease Participants
    without forcing a new lease generation;
  - closing a single tab leaves the lease active while other same-identity Lease
    Participants remain open, whereas explicit release acts on the operator's
    lease;
  - admin `force-acquire` transfers lease ownership (`forceAcquired = true` for
    that lease generation) without implicitly adding an admin browser tab to
    participant tracking, and a zero-participant force-acquired lease remains
    valid until explicit release, admin `force-release`, or TTL expiry.
- **Write-control gating and feedback**:
  - board and channel action buttons remain disabled unless the operator is
    signed in, actively participates in the current lease, and has no command in
    flight for that action;
  - every mutating command carries `expectedLeaseId` in its JSON request body;
  - status messaging clearly distinguishes signed-out sessions, read-only
    sessions when another operator holds the lease, lost lease ownership on
    renewal failure, deployment-disabled writes (`allow_writes = false`), and
    board offline or command failures.
- **Active override notifications**:
  - displays an active banner notification when a Local Override (`psbctl` /
    local Unix-socket write) occurs while the current browser operator holds the
    matching `leaseId` (sessions not holding the lease may observe Local
    Override events in history without receiving an active banner);
  - displays an active banner notification and refreshes lease state when an
    admin `force-release` or `force-acquire` displaces the current operator's
    lease.

## Error Handling

Gateway response status rules:

- `401`: missing or invalid API key
- `403`: authenticated but role/config/lease policy rejects the request
- `409`: lease conflict, command rejected due current hardware/service state,
  or failed precondition such as stale/mismatched `expectedLeaseId`. The
  gateway uses `409` rather than `412` for lease preconditions to stay aligned
  with command conflict handling.
- `404`: requested board/group/channel/endpoint does not exist
- `501`: endpoint intentionally unsupported or deferred
- `503`: `psb-svc` is unreachable

All errors use the existing JSON shape:

```json
{"ok": false, "error": "message"}
```

## Audit

Gateway-to-service identity propagation extends command audit attribution
without introducing a separate persistent audit database.

Required audit behavior:

- Mutating requests from `psb-gateway` include Operator Identity in gRPC
  metadata.
- `psb-svc` command audit lines include the propagated identity.
- Local Unix-socket mutating commands accepted while a remote gateway lease is
  active are recorded as local override audit records, including local client
  identity, active remote `leaseId`, active remote lease owner, command target,
  result, timestamp, and reason if provided.
- Gateway does not log API keys.
- Lease acquire/release events are service events or service audit records.
  Gateway-local logs may duplicate them for HTTP troubleshooting, but they are
  not authoritative audit records.
- Admin force-release and force-acquire events are service audit records.
  They include the affected `leaseId`.
- Gateways watching the service event stream must surface Admin Lease Override
  records as active browser notifications to the previous lease holder's active
  Lease Participants.
- Gateways watching the service event stream must surface Local Override
  records as active browser notifications to the affected remote lease holder
  when that browser session is connected.

Persistent command audit retention and query APIs remain deferred.

## Security Notes

Operator authentication and write ownership leases establish command attribution
and write coordination, while outer network hardening remains a deployment
responsibility.

Production deployments still need:

- TLS termination or mTLS
- secret provisioning and rotation
- rate limiting
- CSRF protection if cookie-based sessions are introduced (header-based
  `x-psb-api-key` authentication does not use ambient browser cookies, so
  CSRF-specific controls remain deferred until cookie/session auth exists)
- hardened systemd user/group/file permissions
- persistent audit retention
- deployment-specific user management

## Deferred Scope

- Persistent sessions.
- Password login.
- OIDC/mTLS/reverse-proxy identity integration.
- Persistent audit database and audit query API.
- Per-board, per-Operator-Channel-Group, or per-domain write leases.
- Topology/config write endpoints through gateway.
- TLS packaging.
