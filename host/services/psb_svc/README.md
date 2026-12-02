# psb-svc

`psb-svc` is the headless Power Supply Service daemon. It owns configured PSB
board connections and exposes a machine-oriented service abstraction for local
automation, middleware, `psb-gateway`, and system-level applications.

`psb-svc`, `psb_demo_tui`, and `psb_demo_cli` share the `TopologyConfig` TOML
schema from `psb_modbus_core`. The daemon defaults to `/etc/psb/topology.toml`
instead of the interactive app's `~/.psb_demo_app/topology.toml`, while keeping
identical file contents.

The baseline communication adapter is gRPC over a Unix domain socket
(`/run/psb/psb-svc.sock`). `psb_service_core` remains transport-independent so
future D-Bus, Zenoh, ZeroMQ, or secured remote adapters can reuse the same
runtime ownership and policy logic.

Mutating operations are disabled by default. To enable local Unix-socket
mutating commands in `/etc/psb/psb-svc.toml`, set:

```toml
allow_local_mutating_operations = true
```

Keep `allow_remote_mutating_operations = false` unless a secured remote adapter
defines explicit authentication and authorization. Standalone remote/browser
access runs through `psb-gateway` over the local Unix gRPC socket (see
`host/services/psb_gateway/README.md`).

## Packaging & Deployment

Build and stage the Linux service tarball (`host/deploy/psb-svc-<version>-linux-<arch>.tar.gz`):

```sh
./host/deploy_psb_svc_linux.sh
```

Tarball layout:

- `bin/psb-svc` — headless Power Supply Service daemon
- `bin/psbctl` — local Unix-socket CLI client
- `bin/psb-gateway` — Drogon HTTP/SSE gateway process
- `share/psb/proto/psb_service.proto` — canonical protobuf service contract
- `share/psb/gateway/static/index.html` — standalone gateway browser UI
- `share/psb/examples/` — supplementary example directory
- `etc/psb/psb-svc.example.toml` — example daemon config
- `etc/psb/topology.example.toml` — example shared topology config
- `etc/psb/psb-gateway.example.toml` — example gateway & operator config
- `systemd/psb-svc.service` — single-instance systemd unit
- `systemd/psb-svc@.service` — multi-instance systemd template (`hv`, `lv`, …)
- `systemd/psb-gateway.service` — gateway systemd unit
- `README.md` — deployment & operational reference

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
sudo install -m 0755 bin/psb-svc /usr/local/bin/psb-svc
sudo install -m 0755 bin/psbctl /usr/local/bin/psbctl
sudo mkdir -p /etc/psb
sudo install -m 0644 etc/psb/psb-svc.example.toml /etc/psb/psb-svc.toml
sudo install -m 0644 etc/psb/topology.example.toml /etc/psb/topology.toml
sudo install -m 0644 systemd/psb-svc.service /etc/systemd/system/psb-svc.service
sudo systemctl daemon-reload
sudo systemctl enable --now psb-svc
psbctl health
```

### Instance services

For production systems that split high-voltage and low-voltage domains, run
separate service instances via `psb-svc@.service`:

```sh
sudo install -d -o psb -g psb -m 0750 /etc/psb/hv /etc/psb/lv
sudo install -m 0644 systemd/psb-svc@.service /etc/systemd/system/psb-svc@.service
sudo cp etc/psb/psb-svc.example.toml /etc/psb/hv/psb-svc.toml
sudo cp etc/psb/topology.example.toml /etc/psb/hv/topology.toml
sudo systemctl daemon-reload
sudo systemctl enable --now psb-svc@hv.service
sudo systemctl enable --now psb-svc@lv.service
```

Each instance must use a distinct `instance_id`, topology file, socket path,
and physical RS-485 bus.

## `psbctl` CLI Reference

`psbctl` communicates exclusively with `psb-svc` over its Unix-domain gRPC
socket; it never opens serial ports directly.

Global options:

- `--socket <path>` — `psb-svc` Unix socket path (default: `/run/psb/psb-svc.sock`)
- `--json` — emit machine-readable JSON for read-only commands (`health`, `topology`, `status`, `events`)
- `--version` — print `psbctl` version
- `--help` — show CLI usage

### Read-only commands

- `psbctl health` — show daemon status, online/total board counts, topology revision, event sequence, `daemon_version`, and `service_api` version
- `psbctl topology` — show loaded boards, buses, and Operator Channel Groups
- `psbctl status` — show cached `ServiceSnapshot` (boards, channels, groups)
- `psbctl events [--after <seq>] [--limit <n>] [--timeout-ms <ms>]` — unary bounded fetch of retained service events (`--after` default `0`, `--limit` default `50`, `--timeout-ms` default `300`)
- `psbctl watch [--after <seq>]` — stream live service events continuously (replaying retained events after `<seq>` when non-zero)

### Operational write commands

Require `allow_local_mutating_operations = true` in `psb-svc.toml`:

- `psbctl connect <board>` — connect a configured board
- `psbctl reconnect <board>` — reconnect a configured board
- `psbctl disconnect <board>` — disconnect a configured board
- `psbctl mode <board> <normal|automatic>` — set board operating mode (calibration mode is never exposed)
- `psbctl target <board> <channel> <raw>` — set configured target voltage (raw protocol LSB, e.g. `×100 mV` on `jw_hvb`)
- `psbctl output <board> <channel> <enable|disable|kill>` — send channel output action (`enable`, graceful `disable`, or immediate `kill`)
- `psbctl fault <board> <channel> <active|history>` — clear active fault block or clear fault history
- `psbctl config <board> <save|load|factory-reset> [--channel <index>]` — run parameter persistence action at system scope (when `--channel` is omitted) or channel scope

### Topology write commands

Require `allow_local_mutating_operations = true`. Commands that accept
`--no-persist` apply changes to the live runtime only unless persisted
immediately or saved later via `psbctl topology save`:

- `psbctl topology replace <file> [--no-persist]` — atomically validate and replace daemon topology from a TOML file
- `psbctl topology save` — persist the current runtime topology to the daemon's configured `topology_path` without incrementing topology revision
- `psbctl topology add-board <bus> <port> <slave> <board> [--baud <rate>] [--no-persist]` — add a board (default `--baud 115200`)
- `psbctl topology remove-board <board> [--no-persist]` — remove a board and prune any group-channel references to it
- `psbctl topology rename-board <old> <new> [--no-persist]` — rename a board and update group-channel references atomically
- `psbctl topology add-group <group> [--no-persist]` — add an Operator Channel Group
- `psbctl topology remove-group <group> [--no-persist]` — remove an Operator Channel Group
- `psbctl topology rename-group <old> <new> [--no-persist]` — rename an Operator Channel Group
- `psbctl topology add-channel <group> <board> <channel> <alias> [--no-persist]` — add a board channel (`<channel>` index) to `<group>` under `<alias>`
- `psbctl topology remove-channel <group> <alias> [--no-persist]` — remove `<alias>` from `<group>`
- `psbctl topology rename-channel <group> <old> <new> [--no-persist]` — rename a channel alias within `<group>`

## Topology workflow

Recommended workflow:

1. Build or edit the topology in `psb_demo_tui` using the Topology and Group
   wizards. The default interactive path is `~/.psb_demo_app/topology.toml`.
2. Install that same topology content for the daemon:

   ```sh
   sudo install -m 0644 ~/.psb_demo_app/topology.toml /etc/psb/topology.toml
   ```

3. Keep `/etc/psb/psb-svc.toml` pointed at that installed topology:

   ```toml
   topology_path = "/etc/psb/topology.toml"
   ```

4. Restart the daemon and check the loaded topology:

   ```sh
   sudo systemctl restart psb-svc
   psbctl topology
   psbctl health
   ```

For development or bench testing, skip the copy step and point the daemon
directly at any topology file:

```sh
psb-svc --topology ~/.psb_demo_app/topology.toml --socket /tmp/psb-svc.sock
psbctl --socket /tmp/psb-svc.sock topology
```

With local mutating operations enabled, a running daemon can atomically replace
or edit its topology online:

```sh
psbctl --socket /tmp/psb-svc.sock topology replace ~/.psb_demo_app/topology.toml
psbctl --socket /tmp/psb-svc.sock topology add-board factory /dev/ttyACM2 1 supply
psbctl --socket /tmp/psb-svc.sock topology rename-board supply bench
psbctl --socket /tmp/psb-svc.sock topology add-group bias
psbctl --socket /tmp/psb-svc.sock topology add-channel bias bench 0 main
psbctl --socket /tmp/psb-svc.sock topology save
```

Topology replacements and CRUD edits are validated before application. On
success, `psb-svc` increments the topology revision, stops removed board
runtimes, creates and connects added board runtimes, updates group references on
board renames/removals, and persists the updated TOML unless `--no-persist` was
passed.

Use `/etc/psb/topology.toml` for systemd deployments to avoid service-user home
directory permission issues while sharing the exact same schema as the TUI.

Mutating commands emit structured `psb-svc-audit kind=command ...` lines on
daemon stdout for journald capture, including `client=` populated from gRPC
metadata or transport peer context.

## Browser demo

`tools/psb_web_demo` provides a lightweight read-only Node.js lab dashboard
backed by `psbctl --json` read commands (`health`, `topology`, `status`,
`events`), distinct from the production Drogon `psb-gateway` process in
`host/services/psb_gateway/`.
