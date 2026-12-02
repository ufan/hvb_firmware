# psb-gateway

`psb-gateway` is the production HTTP/SSE gateway for standalone PSB browser
access. It does not own serial ports and does not talk Modbus. It connects to
`psb-svc` through the local Unix-domain gRPC socket.

The current implementation uses Drogon as the HTTP gateway framework. Browser
users log in with the configured credential as a password; the page acquires and
renews the service write lease automatically while the session is active. API
and batch clients still authenticate with `x-psb-api-key` and may call the
explicit write-lease endpoints directly when they need deterministic control.

Read endpoints:

- `GET /api/health`
- `GET /api/topology`
- `GET /api/snapshot`
- `GET /api/events` (non-blocking unary replay via `?after=<seq>&limit=<n>`)
- `GET /api/events/stream` (non-blocking persistent SSE stream supporting `?after=<seq>`, `Last-Event-ID`, `: keepalive` heartbeats, and `?once=1` single-batch mode)

Production mode requires `x-psb-api-key` for API clients. Mutating endpoints are
disabled unless `allow_writes = true` is set in the gateway config.

Initial write endpoints:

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

`target-voltage` expects a JSON request body containing `targetVoltageRaw`.
Topology writes still return explicit "deferred to write-enabled gateway slice"
errors. Calibration paths return permanent unsupported errors.
