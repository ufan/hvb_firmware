# psb-gateway

`psb-gateway` is the production HTTP/SSE gateway for standalone PSB browser
access. It does not own serial ports and does not talk Modbus. It connects to
`psb-svc` through the local Unix-domain gRPC socket.

The current implementation uses `cpp-httplib` as a Slice 1 proof dependency
for read-only HTTP/SSE projection. Before adding rich browser workflows or
remote write mutations, evaluate a production web framework, with Drogon as the
preferred candidate and Boost.Beast as the lower-level fallback.

Read endpoints:

- `GET /api/health`
- `GET /api/topology`
- `GET /api/snapshot`
- `GET /api/events`
- `GET /api/events/stream`

Production mode requires `x-psb-api-key`. Mutating endpoints are disabled unless
`allow_writes = true` is set in the gateway config.

Initial write endpoints:

- `POST /api/boards/<board>/connect`
- `POST /api/boards/<board>/reconnect`
- `POST /api/boards/<board>/disconnect`
- `POST /api/boards/<board>/channels/<index>/output/enable`
- `POST /api/boards/<board>/channels/<index>/output/disable`
- `POST /api/boards/<board>/channels/<index>/output/kill`
- `POST /api/boards/<board>/channels/<index>/output/zero`

Topology/config writes still return explicit "deferred to write-enabled gateway
slice" errors. Calibration paths return permanent unsupported errors.
