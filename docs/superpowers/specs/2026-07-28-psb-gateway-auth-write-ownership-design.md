# PSB Gateway Auth And Write Ownership Design

Date: 2026-07-28

## Purpose

The current `psb-gateway` has a coarse production guard:

- reads require `x-psb-api-key`
- writes require `x-psb-api-key` and `allow_writes = true`
- `psb-svc` still applies its service write policy gate before hardware
  mutation

That is enough for proof and bench smoke tests, but not enough for an
end-user-facing production gateway. This spec defines the next production
slice: authenticated operator identity, role-based write permission,
time-limited write ownership, and audit attribution.

This spec extends:

- `docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`
- `docs/superpowers/specs/2026-07-27-psb-domain-integration-and-production-gateway-design.md`

## Decisions

- Keep `psb-svc` as the only process that owns boards and serial ports.
- Keep `psb_service_core` as the final transport-independent write-policy
  gate before hardware mutation.
- Add production gateway authentication and write ownership in the gateway
  layer first, then propagate identity into service command context.
- Do not expose calibration through the gateway under any role, lock, or local
  override.
- Use a service-instance-wide write ownership lease for the first production
  slice. Per-board or per-group leases are deferred.
- Keep `cpp-httplib` for this incremental slice only if it remains small. Run
  a Drogon decision gate before adding persistent sessions, WebSocket command
  workflows, or rich multi-user UI.
- Treat API keys as bootstrap credentials for this slice, not as the final
  human user-management model.

## Ubiquitous Language

- **Operator Identity**: authenticated human or integration client identity
  attached to gateway requests and propagated to service audit records.
- **Operator Role**: deployment-defined permission set assigned to an
  Operator Identity.
- **Write Ownership Lease**: a time-limited exclusive permission for one
  Operator Identity to issue mutating gateway commands.
- **Write Scope**: the target range controlled by a Write Ownership Lease.
  Slice 2 uses one full-service scope per gateway instance.
- **Command Audit Record**: stable audit record of mutating service commands,
  including identity, role, target, result, timestamp, and reason.

## Architecture

```text
Browser / client
  -> psb-gateway auth filter
  -> gateway operator context
  -> gateway role policy
  -> gateway write ownership lease
  -> local Unix gRPC client metadata
  -> psb-svc gRPC adapter
  -> psb_service_core ServiceRequestContext
  -> Service Write Policy Gate
  -> board runtime command lane
  -> Modbus board
```

The gateway owns browser-facing authentication, authorization, and lease
ergonomics. The service owns final hardware write policy and command audit
records. Both layers must reject unsafe writes independently:

- gateway rejects unauthenticated, unauthorized, or lease-conflicting writes
  before calling `psb-svc`
- `psb-svc` rejects writes when its deployment policy disables mutation or
  when the command is invalid for current hardware state

## Operator Identity

Slice 2 config defines a static operator table in `psb-gateway` config:

```toml
[[operator]]
id = "bench-operator"
display_name = "Bench Operator"
api_key = "change-me"
roles = ["operator"]

[[operator]]
id = "viewer"
display_name = "Read Only"
api_key = "view-only"
roles = ["viewer"]
```

Rules:

- `id` is the stable identity used in audit records.
- `display_name` is UI text only.
- `api_key` authenticates the caller for this slice.
- `roles` controls authorization.
- Duplicate `id` values are invalid config.
- Empty `api_key` values are invalid when gateway auth is required.
- API keys must not be logged.

This is intentionally static because the project does not yet have user
management, password storage, OAuth, or deployment-wide identity provider
requirements. Later production deployments may replace the static table with
OIDC, mTLS, reverse-proxy identity headers, or another site identity system.

## Roles And Permissions

Initial roles:

| Role | Read | Acquire Lease | Board Connect | Board Disconnect | Channel Output | Topology Write | Calibration |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `viewer` | yes | no | no | no | no | no | no |
| `operator` | yes | yes | yes | yes | yes | no | no |
| `maintainer` | yes | yes | yes | yes | yes | yes | no |
| `admin` | yes | yes | yes | yes | yes | yes | no |

Slice 2 implements:

- viewer read access
- operator write access for the already-implemented gateway write endpoints
- maintainer/admin roles parsed and surfaced, but topology writes may remain
  deferred until a later slice

Calibration remains permanently denied for every role.

## Write Ownership Lease

The gateway exposes a service-instance-wide lease:

- `GET /api/write-lease`
- `POST /api/write-lease/acquire`
- `POST /api/write-lease/renew`
- `POST /api/write-lease/release`

Lease fields:

```json
{
  "ok": true,
  "held": true,
  "ownerId": "bench-operator",
  "ownerDisplayName": "Bench Operator",
  "scope": "service",
  "expiresAtUnixMs": 1785212345000,
  "ttlMs": 30000
}
```

Rules:

- Reads do not require a lease.
- Mutating gateway commands require a valid lease held by the same Operator
  Identity.
- A lease has a default TTL of 30 seconds and a configurable maximum TTL.
- The owner may renew before expiry.
- The owner may release explicitly.
- Another operator may acquire only after expiry.
- `admin` may force-acquire in a later slice; Slice 2 does not implement
  force takeover.
- Gateway restart clears the lease.
- Lease state is in-memory for Slice 2. Persistent distributed locking is
  deferred.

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
gateway checks write lease owner
gateway calls psb-svc command API with identity metadata
psb-svc applies Service Write Policy Gate
psb-svc emits command audit record
gateway maps command result to HTTP response
```

## Gateway HTTP API

Authentication:

- Existing `x-psb-api-key` remains accepted.
- The gateway resolves the key to an Operator Identity.
- Unknown keys return `401`.
- Authenticated but unauthorized requests return `403`.

Identity endpoint:

- `GET /api/me`

Response:

```json
{
  "ok": true,
  "operator": {
    "id": "bench-operator",
    "displayName": "Bench Operator",
    "roles": ["operator"]
  }
}
```

Write lease endpoints:

- `GET /api/write-lease`
- `POST /api/write-lease/acquire`
- `POST /api/write-lease/renew`
- `POST /api/write-lease/release`

Existing write endpoints keep the same URLs but require:

- authenticated Operator Identity
- role permission
- valid write ownership lease
- gateway config `allow_writes = true`
- service policy allowing local mutating operations

## Service Identity Propagation

`psb_service_grpc` should propagate gateway identity into gRPC metadata for
mutating RPCs:

- `x-psb-operator-id`
- `x-psb-operator-role`
- `x-psb-client-kind`, initially `gateway`

`psb-svc` maps metadata into `ServiceRequestContext.clientIdentity`.

Initial audit identity format:

```text
gateway:bench-operator role=operator
```

This preserves source compatibility for current `GrpcClient` users while
making gateway-originated commands distinguishable from `psbctl` commands.

## Browser UI

The static browser UI should add:

- current Operator Identity and role display
- lease status display
- acquire/renew/release controls
- write buttons disabled unless:
  - local UI write mode is on
  - gateway says the current operator has write permission
  - current operator holds the lease
- clear command feedback for:
  - unauthenticated
  - unauthorized
  - lease held by another operator
  - service policy denied
  - board offline or command failed

The UI remains a demo/operator shell for this slice. Rich UI polish and
multi-user activity visualization are deferred to the Drogon/rich gateway
decision.

## Error Handling

Gateway response status rules:

- `401`: missing or invalid API key
- `403`: authenticated but role/config/lease policy rejects the request
- `409`: lease conflict, command rejected due current hardware/service state,
  or failed precondition
- `404`: requested board/group/channel/endpoint does not exist
- `501`: endpoint intentionally unsupported or deferred
- `503`: `psb-svc` is unreachable

All errors use the existing JSON shape:

```json
{"ok": false, "error": "message"}
```

## Audit

Slice 2 extends audit attribution but does not add a persistent audit database.

Required audit behavior:

- Mutating requests from `psb-gateway` include Operator Identity in gRPC
  metadata.
- `psb-svc` command audit lines include the propagated identity.
- Gateway does not log API keys.
- Lease acquire/release events may be gateway-local logs in Slice 2.

Persistent command audit retention and query APIs remain deferred.

## Security Notes

This slice improves command attribution and conflict control, but it is not the
complete Internet-exposed security story.

Production deployments still need:

- TLS termination or mTLS
- secret provisioning and rotation
- rate limiting
- CSRF protection if cookie sessions are introduced
- hardened systemd user/group/file permissions
- persistent audit retention
- deployment-specific user management

## Testing

Unit tests:

- operator config parser rejects duplicate IDs and empty keys
- auth resolves valid keys and rejects invalid keys
- role policy allows viewer reads and rejects viewer writes
- write lease acquire/renew/release/expiry behavior
- write command gate rejects writes without lease
- gRPC client sends operator metadata on mutating calls
- gRPC server maps metadata into command audit identity

Integration tests:

- gateway `GET /api/me`
- gateway lease acquire/release flow
- write endpoint returns `403` without lease
- write endpoint reaches service with lease
- command denial from service remains command-level error, not `503`

Hardware smoke:

- Firefly `/dev/ttyS4`
- use `/home/firefly/.psb_demo_app/topology.toml`
- run isolated packaged `psb-svc` with local mutating operations enabled
- run packaged `psb-gateway` with writes enabled
- acquire lease as operator
- call `connect` and `reconnect` for `hv-up`
- verify service health reports configured boards and online count
- do not issue channel output actions unless explicitly approved

## Deferrals

- Persistent sessions.
- Password login.
- OIDC/mTLS/reverse-proxy identity integration.
- Persistent audit database.
- Audit query API.
- Per-board, per-group, or per-domain write leases.
- Admin force-takeover.
- Topology/config write endpoints through gateway.
- Drogon migration implementation.
- TLS packaging.

## Implementation Status

Last updated: 2026-07-28

### Proposed

- Static operator identity config.
- Gateway auth context and role policy.
- Service-instance-wide write ownership lease.
- Gateway `/api/me` and `/api/write-lease/*` endpoints.
- Gateway write endpoints gated by role and lease.
- Gateway-to-service operator identity metadata.
- Audit attribution for gateway commands.

### Implemented

- Not yet implemented.
