# psb-svc

`psb-svc` is a local gRPC Unix-socket daemon for PSB board monitoring.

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
