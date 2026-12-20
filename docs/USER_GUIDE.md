# Jianwei Power Supply System — User Guide

Quick-start and operational reference for the Jianwei Power Supply System host applications (`jw_hvb` high-voltage and `jw_lvb` low-voltage controller boards over Modbus RTU / RS-485).

---

## 1. Deliverables Overview

| Tier | Deliverable | Purpose | Platforms |
|---|---|---|---|
| **Tier 1** | `psb-calib`, `psb-factory` | Guided factory production calibration TUI + single-page A4 PDF exporter (`psb-calib`), plus expert calibration REPL & scriptable one-shot CLI verbs (`psb-factory`) | Linux, Windows |
| **Tier 2** | `psb-desktop` | Standalone desktop webview dashboard (zero listening ports) with local SQLite WAL history, histograms, and anomaly detection | Linux (WebKit2GTK), Windows (WebView2) |
| **Tier 2** | `psb-tui` | Standalone interactive terminal dashboard (FTXUI) and topology/group configuration wizard | Linux, Windows |
| **Tier 3** | `psb-svc`, `psb-gateway`, `psbctl` | Central headless daemon owning RS-485 serial buses, Drogon HTTP/SSE gateway, and local Unix-socket operator CLI | Linux |

---

## 2. Linux Serial Port Permissions

On Debian/Ubuntu and most Linux distributions, `/dev/ttyUSB*` and `/dev/ttyACM*` serial adapters require `dialout` group membership:

```sh
sudo usermod -aG dialout "$USER"
```

Log out and back in for the new group membership to take effect.

---

## 3. Desktop Bundle Quick Start (`psb-desktop`, `psb-tui`, `psb-calib`, `psb-factory`)

### 3.1 Desktop GUI (`psb-desktop`)

Launch zero-config (or specify `--config` / `--port`):

```sh
./bin/psb-desktop
./bin/psb-desktop --config config/topology.example.toml
./bin/psb-desktop --port /dev/ttyUSB0 --slave 1
```

On Windows, extract the ZIP archive and launch `psb-desktop.exe` (or run from PowerShell with `--port COM3`).

### 3.2 Terminal Dashboard (`psb-tui`)

`psb-tui` opens an interactive launch selector (**Single Board** quick-connect or **Multi-Board Topology** wizard, where you can load any `topology.toml` file):

```sh
./bin/psb-tui
./bin/psb-tui --version
```

### 3.3 Guided Production Calibration Wizard (`psb-calib`)

For batch factory calibration and QC stamping on `jw_hvb` and `jw_lvb` boards (requires no manual formulas; uses bundled `fonts/NotoSansSC-*.otf` for single-page A4 PDF certificates):

```sh
./bin/psb-calib
./bin/psb-calib --port /dev/ttyACM2 --slave 1 --dmm scpi://192.168.101.9:5025 --probe
./bin/psb-calib --export-sample-pdf sample.pdf --sample-board hvb
```

### 3.4 Expert Factory CLI & Calibration REPL (`psb-factory`)

`psb-factory` dispatches automatically by subcommand:

- **One-shot CLI mode** (`psb-factory <verb>...` or `psb-factory cli ...`):
  ```sh
  ./bin/psb-factory ports
  ./bin/psb-factory -p /dev/ttyUSB0 -b 115200 -i 1 info
  ./bin/psb-factory -p /dev/ttyUSB0 status
  ./bin/psb-factory -p /dev/ttyUSB0 set-voltage 0 5000
  ./bin/psb-factory -p /dev/ttyUSB0 on 0
  ./bin/psb-factory -p /dev/ttyUSB0 off 0
  ```
- **Interactive calibration REPL** (`psb-factory -p <port>` or `psb-factory repl -p <port>`):
  ```sh
  ./bin/psb-factory -p /dev/ttyUSB0 -b 115200 -i 1
  factory> cal unlock
  factory> cal ch 0
  factory> cal sweep 0 60000 5000 500
  factory> cal fit
  factory> cal verify
  factory> cal disable
  factory> cal commit
  factory> cal exit-cal
  ```

> **HV Safety Note:** `cal disable`, `cal safe`, and `cal exit-cal` always step DAC codes down smoothly and disable calibration output before exiting. Never run a full-chip flash erase on factory-calibrated boards (Bank 2 NVS holds per-channel calibration coefficients).

---

## 4. Service Bundle Quick Start (`psb-svc`, `psb-gateway`, `psbctl`)

### 4.1 Runtime Dependency on Ubuntu 24.04

`psb-svc`, `psb-gateway`, and `psbctl` dynamically link the system C++ gRPC/Protobuf runtime. On clean Ubuntu 24.04 x86_64/ARM64 deployment hosts:

```sh
sudo apt-get update && sudo apt-get install -y libgrpc++1.51t64
```

### 4.2 Install Binaries, Configs, and Systemd Units

```sh
sudo install -m 0755 bin/psb-svc bin/psbctl bin/psb-gateway bin/psb-factory /usr/local/bin/
sudo mkdir -p /etc/psb
sudo install -m 0644 config/psb-svc.example.toml /etc/psb/psb-svc.toml
sudo install -m 0644 config/psb-gateway.example.toml /etc/psb/psb-gateway.toml
sudo install -m 0644 config/topology.example.toml /etc/psb/topology.toml
sudo install -m 0644 systemd/psb-svc.service systemd/psb-svc@.service systemd/psb-gateway.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now psb-svc psb-gateway
```

Verify daemon health and topology locally:

```sh
psbctl health
psbctl topology
psbctl status
```

---

## 5. Additional Documentation

In the source repository under `docs/guide/`:
- `psb-calib-guide.md` (`zh/psb-calib-guide.zh.md`) — Factory operator SOP for `psb-calib` (`JW_HVB_CAL_FIXTURE`, HDM3065 LAN/USB setup, PASS/FAIL A4 PDF stamping)
- `calibration-theory.md` (`zh/calibration-theory.zh.md`) — Calibration math, `LO → GND1` circuit physics, `HDM3065` specs, and NVS persistence
- `psb-factory-reference.md` (`zh/psb-factory-reference.zh.md`) — Expert `psb-factory repl/cli` command reference and `tools/factory/*.py` automation scripts
- `psb-tui-guide.md` — Interactive TUI layout and wizards
- `psb-monitor-guide.md` — `psb-desktop` & `psb-svc`/`psb-gateway` operational guide (telemetry charts, SQLite retention, histograms, and InfluxDB v2 push sink)
- `operating-mode-guide.md` — Normal vs. Automatic modes, protection, and recovery policies
- `modbus-reference.md` — Complete Modbus RTU register specification
