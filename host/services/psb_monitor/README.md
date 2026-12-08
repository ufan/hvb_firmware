# psb-monitor

Standalone single-binary C++17 web monitoring, control, and long-run burn-in recorder for Jianwei Power Supply System boards (`jw_hvb`, `jw_lvb`).

- **Zero gRPC/Protobuf dependency**: embeds `psb_service_core` + `psb_modbus_core` in-process.
- **SQLite WAL persistence**: local 1 Hz telemetry recording with 1-minute downsampling rollups, partial anomaly indexing, histograms, contiguous episode search, CSV export, and live `VACUUM INTO` snapshot downloads.
- **InfluxDB v2 store-and-forward**: durable `sample_id` cursor push sink to remote InfluxDB 2.7 (`POST /api/v2/write?precision=ms`) + OpenMetrics `/metrics`.

## Quick Start (Single Board)

```bash
psb-monitor \
  --port /dev/ttyUSB2 \
  --slave 1 \
  --board jw_hvb \
  --db ./psb_burnin.sqlite \
  --listen 0.0.0.0:8080
```

## Multi-Board Topology + InfluxDB Push

```bash
psb-monitor \
  --topology /etc/psb/topology.toml \
  --db /var/lib/psb/psb_burnin.sqlite \
  --listen 0.0.0.0:8080 \
  --influx-url http://192.168.101.200:8086 \
  --influx-org jianwei \
  --influx-bucket psb_burnin \
  --influx-token "$INFLUX_TOKEN"
```
