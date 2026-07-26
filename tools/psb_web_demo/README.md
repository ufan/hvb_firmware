# psb-web-demo

`psb-web-demo` is a read-only HTTP bridge for trying `psb-svc` from a browser.
It serves a small dashboard and fixed JSON endpoints backed by local
`psbctl --json` commands.

It intentionally does not expose write/control actions. Use it only as a demo
surface on a trusted lab network.

## Run

```bash
cd tools/psb_web_demo
PSBCTL=/path/to/psbctl \
PSB_SOCKET=/tmp/psb-svc.sock \
HOST=0.0.0.0 \
PORT=8080 \
node server.js
```

Open:

```text
http://<host>:8080/
```

## API

- `GET /api/health`
- `GET /api/topology`
- `GET /api/status`
- `GET /api/events`
- `GET /api/summary`

Each response includes the raw `psbctl --json` output and the parsed object for
browser display. The dashboard shows service health, daemon version, and API
version, board firmware/protocol identity, board system telemetry, channel live
readings, topology, and group-channel projections. It also shows recent service
events from the retained event ring.
