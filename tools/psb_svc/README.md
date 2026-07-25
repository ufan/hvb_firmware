# psb-svc

`psb-svc` is a local gRPC Unix-socket daemon for PSB board monitoring.

`psb-svc`, `psb_demo_tui`, and `psb_demo_cli` all use the same topology TOML
schema from `psb_modbus_core`. The daemon keeps a daemon-friendly default path
(`/etc/psb/topology.toml`) instead of using the interactive app's default
(`~/.psb_demo_app/topology.toml`), but the file contents are interchangeable.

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

Use the `/etc/psb/topology.toml` copy for systemd deployments. It avoids
surprises from service-user home directories and file ownership while still
using the exact same topology schema as the TUI.
