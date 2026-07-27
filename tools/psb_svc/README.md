# psb-svc

`psb-svc` is the headless Power Supply Service daemon. It owns configured PSB
board connections and exposes a machine-oriented service abstraction for local
automation, middleware, and future system-level applications.

`psb-svc`, `psb_demo_tui`, and `psb_demo_cli` all use the same topology TOML
schema from `psb_modbus_core`. The daemon keeps a daemon-friendly default path
(`/etc/psb/topology.toml`) instead of using the interactive app's default
(`~/.psb_demo_app/topology.toml`), but the file contents are interchangeable.

The current packaged adapter is gRPC over a Unix domain socket. The service
core is intended to stay transport-independent so future D-Bus, Zenoh, ZeroMQ,
or secured remote adapters can reuse the same runtime ownership and policy
logic.

Mutating operations are disabled by default. To allow local Unix-socket
operator commands such as `psbctl connect <board>`,
`psbctl reconnect <board>`, `psbctl disconnect <board>`, and
`psbctl mode <board> <normal|automatic>`, and
`psbctl target <board> <channel> <raw>`, and
`psbctl output <board> <channel> <enable|disable|kill>`, and
`psbctl fault <board> <channel> <active|history>`, and
`psbctl config <board> <save|load|factory-reset> [--channel <index>]`, and
`psbctl topology replace <file>`, `psbctl topology rename-*`, and
`psbctl topology add-*`/`remove-*`, and `psbctl topology save`, set:

    allow_local_mutating_operations = true

Keep `allow_remote_mutating_operations = false` unless a future secured remote
adapter defines explicit authentication and authorization.

Install outline:

    sudo install -m 0755 bin/psb-svc /usr/local/bin/psb-svc
    sudo install -m 0755 bin/psbctl /usr/local/bin/psbctl
    sudo mkdir -p /etc/psb
    sudo install -m 0644 etc/psb/psb-svc.example.toml /etc/psb/psb-svc.toml
    sudo install -m 0644 etc/psb/topology.example.toml /etc/psb/topology.toml
    sudo install -m 0644 systemd/psb-svc.service /etc/systemd/system/psb-svc.service
    sudo systemctl daemon-reload
    sudo systemctl enable --now psb-svc
    psbctl health

### Instance services

For production systems that split high-voltage and low-voltage domains, run
separate service instances:

    sudo install -d -o psb -g psb -m 0750 /etc/psb/hv /etc/psb/lv
    sudo cp /usr/local/share/psb/examples/psb-svc.example.toml /etc/psb/hv/psb-svc.toml
    sudo cp /usr/local/share/psb/examples/topology.example.toml /etc/psb/hv/topology.toml
    sudo systemctl enable --now psb-svc@hv.service
    sudo systemctl enable --now psb-svc@lv.service

Each instance must use a distinct `instance_id`, topology file, socket path,
and physical board bus.

## Topology workflow

Recommended workflow:

1. Build or edit the topology in `psb_demo_tui` using the Topology and Group
   wizards. The default interactive path is `~/.psb_demo_app/topology.toml`.
2. Install that same topology content for the daemon:

       sudo install -m 0644 ~/.psb_demo_app/topology.toml /etc/psb/topology.toml

3. Keep `/etc/psb/psb-svc.toml` pointed at that installed topology:

       topology_path = "/etc/psb/topology.toml"

4. Restart the daemon and check the loaded topology:

       sudo systemctl restart psb-svc
       psbctl topology
       psbctl health

For development or bench testing, skip the copy step and point the daemon
directly at any topology file:

    psb-svc --topology ~/.psb_demo_app/topology.toml --socket /tmp/psb-svc.sock
    psbctl --socket /tmp/psb-svc.sock topology

With local mutating operations enabled, a running daemon can atomically replace
its topology from the same TOML schema:

    psbctl --socket /tmp/psb-svc.sock topology replace ~/.psb_demo_app/topology.toml

The replacement is validated before it is applied. On success the daemon
increments the topology revision, stops removed board runtimes, creates the new
runtime entries, reconnects boards when the service is already running, and
persists the new topology to the daemon's configured `topology_path`. Use
`--no-persist` to test a runtime-only replacement.

The daemon also supports explicit identity rename operations:

    psbctl --socket /tmp/psb-svc.sock topology rename-board bench supply
    psbctl --socket /tmp/psb-svc.sock topology rename-group load bias
    psbctl --socket /tmp/psb-svc.sock topology rename-channel bias main aux

These commands use the same topology validation rules as replacement. Board
renames also update group channel references before the new topology revision
is published.

The initial add/remove CRUD commands are:

    psbctl --socket /tmp/psb-svc.sock topology add-board factory /dev/ttyACM2 1 supply
    psbctl --socket /tmp/psb-svc.sock topology add-group load
    psbctl --socket /tmp/psb-svc.sock topology add-channel load supply 0 main
    psbctl --socket /tmp/psb-svc.sock topology remove-channel load main
    psbctl --socket /tmp/psb-svc.sock topology remove-group load
    psbctl --socket /tmp/psb-svc.sock topology remove-board supply

Removing a board also removes any group-channel references to that board before
the transaction is validated and published.

Use the `/etc/psb/topology.toml` copy for systemd deployments. It avoids
surprises from service-user home directories and file ownership while still
using the exact same topology schema as the TUI.

If a topology command was applied with `--no-persist`, save the current runtime
topology later with:

    psbctl --socket /tmp/psb-svc.sock topology save

Mutating commands emit `psb-svc-audit kind=command ...` lines on daemon stdout
for journald capture. The audit line includes `client=` populated from the
gRPC peer string when the adapter provides one.

## Browser demo

`tools/psb_web_demo` provides a read-only Node.js dashboard for lab use. It
does not speak gRPC directly; instead it calls local `psbctl --json` read
commands and serves the parsed result over HTTP.

The read-only `psbctl` commands support JSON output for scripting and the web
demo:

    psbctl --socket /tmp/psb-svc.sock --json health
    psbctl --socket /tmp/psb-svc.sock --json topology
    psbctl --socket /tmp/psb-svc.sock --json status
    psbctl --socket /tmp/psb-svc.sock --json events --after 0 --limit 50

Plain `psbctl health` also prints the daemon version and service API version,
for example `daemon_version: dev` and `service_api: 0.13.0-experimental`, so
an operator can quickly check client and daemon compatibility without parsing
JSON.
