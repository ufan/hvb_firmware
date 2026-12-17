# psb-svc

`psb-svc` is the Tier 3 headless, HTTP-free Power Supply Service daemon. It
owns configured PSB board RS-485 connections, SQLite WAL telemetry persistence
(`Psb::Store`), optional async InfluxDB v2 push, and exposes a machine-oriented
gRPC service abstraction (`psb.service.v1.PsbService`) for local automation,
middleware, `psb-gateway`, `psbctl`, and system-level applications (see
[ADR 007](../../../docs/adr/007-psb-svc-service-layer-architecture.md) and
[ADR 010](../../../docs/adr/010-four-tier-host-architecture-and-sdk.md)).

`psb-svc`, `psb-desktop`, `psb-tui`, and `psb-factory` (`psb-factory cli`) share
the same `TopologyConfig` TOML schema from `Psb::Core` (`host/libs/psb_core/`).
The daemon defaults to `/etc/psb/topology.toml` instead of the interactive
user config path (`~/.config/psb/topology.toml`), while keeping identical file
contents.

The baseline communication adapter is gRPC over a Unix domain socket
(`/run/psb/psb-svc.sock`), with optional TLS/mTLS TCP gRPC (`[listen]` in
`psb-svc.toml`). `Psb::Core` (`ServiceRuntime`) remains transport-independent
so `psb-desktop`, external `find_package(Psb)` integrators, and future
transport adapters reuse the exact same runtime ownership and policy logic.

Mutating operations are disabled by default. To enable local Unix-socket
mutating commands in `/etc/psb/psb-svc.toml`, set:

```toml
allow_local_mutating_operations = true
```

Keep `allow_remote_mutating_operations = false` unless a secured remote adapter
defines explicit authentication and authorization. Standalone remote/browser
access runs through `psb-gateway` over the local Unix gRPC socket (see
[`host/services/psb_gateway/README.md`](../psb_gateway/README.md) and
[`docs/guide/psb-monitor-guide.md`](../../../docs/guide/psb-monitor-guide.md)).

## Packaging & Deployment

Build and stage the Linux service tarball (`host/deploy/psb-service-<version>-linux-x86_64.tar.gz`):

```sh
./host/package_release.sh --platform linux
```

Tarball layout:

- `bin/psb-svc` — headless HTTP-free Power Supply Service daemon
- `bin/psbctl` — UDS/TLS gRPC operator CLI client
- `bin/psb-gateway` — stateless Drogon HTTP/REST + SSE + `/metrics` gateway (embeds `host/web/` UI)
- `bin/psb-factory` — Tier 1 factory CLI/calibration REPL (for local maintenance)
- `config/psb-svc.example.toml` — example daemon config (`[listen]`, `[storage]`, `[influx]`, `[auth]`)
- `config/topology.example.toml` — example shared topology config
- `config/psb-gateway.example.toml` — example gateway & operator RBAC config
- `systemd/psb-svc.service` — single-instance systemd unit
- `systemd/psb-svc@.service` — multi-instance systemd template (`hv`, `lv`, …)
- `systemd/psb-gateway.service` — gateway systemd unit
- `docs/USER_GUIDE.md` — quick-start operational guide

> **Target runtime prerequisite (Ubuntu 24.04):** Prebuilt `psb-svc`, `psbctl`,
> and `psb-gateway` binaries dynamically link the system C++ gRPC runtime. On
> clean Ubuntu 24.04 x86_64/ARM64 hosts without build tools installed, install
> `libgrpc++1.51t64` before starting the services:
>
> ```sh
> sudo apt-get update && sudo apt-get install -y libgrpc++1.51t64
> ```

Single-instance install outline:

```sh
sudo install -m 0755 bin/psb-svc bin/psbctl bin/psb-gateway bin/psb-factory /usr/local/bin/
sudo mkdir -p /etc/psb
sudo install -m 0644 config/psb-svc.example.toml /etc/psb/psb-svc.toml
sudo install -m 0644 config/psb-gateway.example.toml /etc/psb/psb-gateway.toml
sudo install -m 0644 config/topology.example.toml /etc/psb/topology.toml
sudo install -m 0644 systemd/psb-svc.service systemd/psb-gateway.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now psb-svc psb-gateway
psbctl health
```

### Instance services

For production systems that split high-voltage and low-voltage domains, run
separate service instances via `psb-svc@.service`:

```sh
sudo install -d -o psb -g psb -m 0750 /etc/psb/hv /etc/psb/lv
sudo install -m 0644 systemd/psb-svc@.service /etc/systemd/system/psb-svc@.service
sudo cp config/psb-svc.example.toml /etc/psb/hv/psb-svc.toml
sudo cp config/topology.example.toml /etc/psb/hv/topology.toml
sudo systemctl daemon-reload
sudo systemctl enable --now psb-svc@hv.service
sudo systemctl enable --now psb-svc@lv.service
```

Each instance must use a distinct `instance_id`, topology file, SQLite DB path,
socket path, and physical RS-485 bus.

## `psbctl` CLI Reference

`psbctl` communicates exclusively with `psb-svc` over gRPC (Unix domain socket
or remote TCP/TLS); it never opens serial ports directly.

Global options:

- `--socket <path>` — `psb-svc` Unix socket path (default: `/run/psb/psb-svc.sock`)
- `--target <uri>` — explicit gRPC target URI (e.g. `unix:///run/psb/psb-svc.sock` or `host:50051`; overrides `--socket`; also reads `PSB_TARGET`)
- `--api-key <key>` — operator API key sent as `x-psb-api-key` metadata (also reads `PSB_API_KEY`)
- `--tls` / `--tls-ca <pem>` — enable TLS and supply custom root CA PEM for TCP targets
- `--json` — emit machine-readable JSON output
- `--version` — print `psbctl` version
- `--help` — show CLI usage

### Read-only & diagnostics commands

- `psbctl health` — show daemon status, online/total board counts, topology revision, event sequence, `daemon_version`, and `service_api` version
- `psbctl topology` — show loaded boards, buses, and Operator Channel Groups
- `psbctl status` — show cached `ServiceSnapshot` (boards, channels, groups, `ext_env`)
- `psbctl events [--after <seq>] [--limit <n>] [--timeout-ms <ms>]` — unary bounded fetch of retained service events
- `psbctl watch [--after <seq>]` — stream live service events continuously
- `psbctl serial ports` / `psbctl serial scan <port> [--baud <rate>] [--start <id>] [--end <id>]` — serial port discovery & bus scan
- `psbctl storage status` / `psbctl storage retention [--raw-days <d>] [--rollup-days <d>]` / `psbctl storage prune [--no-compact]` — SQLite & InfluxDB v2 storage status and retention controls
- `psbctl export csv <board> <channel> [--from <ms>] [--to <ms>] [--out <file>]` — export channel telemetry CSV
- `psbctl export sqlite <file>` — export consistent SQLite backup file
- `psbctl export topology [--out <file>]` — export daemon topology TOML

### Operational write commands

Require `allow_local_mutating_operations = true` in `psb-svc.toml` (except
`all-off`, which is write-lease exempt so emergency shutdown is never blocked):

- `psbctl connect <board>` / `reconnect <board>` / `disconnect <board>`
- `psbctl mode <board> <normal|automatic>` — set board operating mode (calibration mode is never exposed)
- `psbctl startup-policy <board> <0|load-nvs|1|factory-reset>` — set board startup channel policy
- `psbctl aliases <board> <alias0> [alias1...] [--no-persist]` — update board channel aliases
- `psbctl ext-env-interval <board> <0..3600>` — set external environment poll interval (`0` = paused)
- `psbctl target <board> <channel> <raw>` — set configured target voltage (raw protocol LSB, e.g. `×100 mV` on `jw_hvb`)
- `psbctl output <board> <channel> <enable|disable|kill>` — send channel output action
- `psbctl all-off [--immediate] [--board <board>] [--group <group>]` — lease-exempt emergency disable of all online outputs
- `psbctl ramp <board> <channel> <up-step> <up-int> <down-step> <down-int>` — configure channel ramp parameters
- `psbctl protection <board> <channel> <disabled|flag|apply> <none|enable|disable|kill|force-zero> <threshold> [--safe-band-pct <p>] [--derate-step-raw <v>]` — configure current protection
- `psbctl recovery <board> <channel> <manual|auto-retry|auto-derate|never> [--delay <s>] [--max-count <n>] [--window <s>]` — configure fault recovery policy
- `psbctl fault <board> <channel> <active|history>` — clear active fault block or fault history
- `psbctl config <board> <save|load|factory-reset> [--channel <index>]` — run parameter persistence action at system or channel scope

### Topology write commands

Require `allow_local_mutating_operations = true`. Commands accepting `--no-persist`
apply changes to the live runtime only unless persisted immediately or saved
later via `psbctl topology save`:

- `psbctl topology replace <file> [--no-persist]` — atomically validate and replace daemon topology from a TOML file
- `psbctl topology save` — persist current runtime topology to `topology_path`
- `psbctl topology add-board <bus> <port> <slave> <board> [--baud <rate>] [--no-persist]`
- `psbctl topology remove-board <board> [--no-persist]`
- `psbctl topology rename-board <old> <new> [--no-persist]`
- `psbctl topology add-group <group> [--no-persist]`
- `psbctl topology remove-group <group> [--no-persist]`
- `psbctl topology rename-group <old> <new> [--no-persist]`
- `psbctl topology add-channel <group> <board> <channel> <alias> [--no-persist]`
- `psbctl topology remove-channel <group> <alias> [--no-persist]`
- `psbctl topology rename-channel <group> <old> <new> [--no-persist]`

## Topology workflow

Recommended workflow:

1. Build or edit the topology in `psb-desktop` (Connections tab), `psb-tui`
   (Topology/Group wizards), or `psbctl topology ...`.
2. Install that topology file for the systemd service:

   ```sh
   sudo install -m 0644 ~/.config/psb/topology.toml /etc/psb/topology.toml
   ```

3. Keep `/etc/psb/psb-svc.toml` pointed at `/etc/psb/topology.toml`, restart
   `psb-svc`, and verify with `psbctl topology` and `psbctl health`.

For bench testing, point `psb-svc --topology <path> --socket /tmp/psb-svc.sock`
directly at any topology file (or use `--port /dev/ttyACM0 --slave-id 1` for
single-board quick start).

Mutating commands emit structured `psb-svc-audit kind=command ...` records (and
optional JSONL audit log via `--audit-log`) including operator/client identity.

## Web & Desktop Monitoring

- **Central / multi-user browser dashboard**: run **`psb-gateway`** (`host/services/psb_gateway/`) against `psb-svc` — serves the embedded `host/web/` (`Preact` + `uPlot`) UI, SSE streams, and `/metrics`.
- **Single-user zero-port desktop monitor**: run **`psb-desktop`** (`host/desktop/psb_desktop/`) directly against local RS-485 hardware (no daemon or listening TCP ports).
