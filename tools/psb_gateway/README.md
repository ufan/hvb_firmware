# psb-gateway

`psb-gateway` is the production HTTP/SSE gateway for standalone PSB browser
access. It does not own serial ports and does not talk Modbus. It connects to
`psb-svc` through the local Unix-domain gRPC socket.

The current implementation uses `cpp-httplib` as a Slice 1 proof dependency
for read-only HTTP/SSE projection. Before adding rich browser workflows or
remote write mutations, evaluate a production web framework, with Drogon as the
preferred candidate and Boost.Beast as the lower-level fallback.

Slice 1 is read-only:

- `GET /api/health`
- `GET /api/topology`
- `GET /api/snapshot`
- `GET /api/events`
- `GET /api/events/stream`

Production mode requires `x-psb-api-key`. Normal write paths return explicit
"deferred to write-enabled gateway slice" errors in Slice 1. Calibration paths
return permanent unsupported errors.
