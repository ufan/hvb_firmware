# OK3568-C Buildroot Appliance Deployment & Firmware Adaptation Reference

**Status:** Living reference (validated on `OK3568-C` / Linux `6.1.118` / Buildroot `2024.02`, 2026-12-21)
**Target Audience:** Jianwei Buildroot BSP / image maintainers and edge-appliance integrators

This document captures the architectural and operational decisions for deploying the Jianwei Power Supply System host stack onto an **OK3568-C (`aarch64`)** Buildroot appliance, serving as the blueprint for integrating PSB support into the official Jianwei Buildroot firmware image (`fs-overlay` or `BR2_EXTERNAL` package).

---

## 1. Target Platform Baseline

| Property | Validated Baseline |
| --- | --- |
| SoM / Carrier | FET3568-C SoM + OK3568-C carrier (`aarch64`) |
| Kernel / BSP | Linux `6.1.118`, `OK3568_C_buildroot_defconfig` |
| Userspace | Buildroot `2024.02`, glibc `2.41`, `systemd` init |
| Compiler / ABI | Buildroot Application SDK GCC `12.4.0` (`libstdc++.so.6.0.30`) |
| Primary Data Storage | NVMe SSD mounted at `/data` (`ext4`, `nofail,x-systemd.device-timeout=10s`) |
| Fallback Storage | Root eMMC (`/var/lib/psb`) |

---

## 2. Delivered Binary Scope & `PATH` Layout

### Included vs. Excluded Deliverables
| Binary | Included in Appliance Image? | Role |
| --- | --- | --- |
| `psb-svc` | **Yes** | Headless RS-485 bus owner, SQLite WAL telemetry store, Unix-socket gRPC daemon |
| `psb-gateway` | **Yes** | Stateless Drogon HTTP/SSE web gateway serving the embedded React UI |
| `psbctl` | **Yes** | Local operator gRPC CLI (`status`, channel control, safety `all-off`) |
| `psb-tui` | **Yes** | Standalone FTXUI terminal dashboard for direct local/SSH diagnostics |
| `psb-factory` | **No** | Excluded from dedicated appliance image (factory bring-up only) |
| `psb-calib` | **No** | Excluded (factory calibration bench only) |
| `psb-desktop` | **No** | Excluded (desktop WebView monitor only) |

### Binary Install Path & Buildroot `PATH`
- Stock Buildroot `2024.02` sets `PATH=/usr/bin:/usr/sbin` for both login and non-interactive SSH shells (`/usr/local/bin` is **not** on `PATH`).
- **Official Buildroot image recommendation**: Install PSB binaries directly into `/usr/bin/` (standard Buildroot package convention), or — if keeping `/usr/local/bin/` — include both:
  1. `/etc/profile.d/local-bin.sh` prepending `/usr/local/bin` to `PATH` for login shells, and
  2. `/usr/bin/{psb-svc,psb-gateway,psbctl,psb-tui}` symlinks so non-interactive SSH commands (`ssh <host> psbctl status`) work without sourcing `/etc/profile`.

---

## 3. Cross-Compilation & Dependency Strategy

### Stock Target Libraries vs. Missing `gRPC`
The Buildroot `2024.02` target rootfs and Application SDK sysroot already provide:
- `libstdc++.so.6`, `libssl.so.3`, `libcrypto.so.3` (OpenSSL `3.2.1`)
- `libsqlite3.so.0`, `libz.so.1` (`1.3.1`), `libuuid.so.1`
- `libprotobuf.so.32.0.12` (`3.21.12`) + host `$SDK/bin/protoc` (`3.21.12`)

**`libgrpc++` is not present** in the stock rootfs or SDK sysroot. Two clean Buildroot integration paths exist:

1. **Static `gRPC` link *(validated baseline, zero extra target `.so` files)***:
   - Build host `grpc_cpp_plugin` (`x86_64`) against `$SDK`'s host `libprotoc`/`libprotobuf`.
   - Cross-compile `gRPC v1.51.1` (matching SDK `protobuf 3.21.12`) with `BUILD_SHARED_LIBS=OFF`, `-DgRPC_BUILD_GRPC_CPP_PLUGIN=OFF`, SDK `OpenSSL`/`ZLIB`/`Protobuf`, and bundled `abseil`/`c-ares`/`re2` into an isolated staging prefix (never mutating the vendor SDK tree).
   - Cross-compile `host/` with:
     ```text
     -DBUILD_SERVICE=ON
     -DBUILD_DESKTOP_TUI=ON
     -DBUILD_FACTORY=OFF
     -DBUILD_FACTORY_TUI=OFF
     -DBUILD_DESKTOP_GUI=OFF
     -DBUILD_SDK_INSTALL=OFF
     -DBUILD_TESTING=OFF
     ```
   - Resulting `psb-svc`, `psb-gateway`, `psbctl`, and `psb-tui` binaries link **only** against stock `/usr/lib` libraries already in `rootfs.ext4`.
2. **Native Buildroot source package *(optional for full source-rebuilt rootfs)***:
   - Enable `BR2_PACKAGE_GRPC=y` in `rockchip_ok3568-c_defconfig` and add a `BR2_EXTERNAL` CMake package for `host/` when moving off the prebuilt `rootfs.ext4` workflow.

### Cross-Build Notes
- **CMake & offline cache**: Use a host `cmake` built with HTTPS/SSL support, and point `PSB_DEPS_CACHE_DIR` at the offline source cache (`modbuslib`, `tomlplusplus`, `cli11`, `ftxui`, `jsoncpp`, `drogon`, `catch2`) for reproducible offline builds.
- **Toolchain wrapper**: Include `$SDK/share/buildroot/toolchainfile.cmake`, append the static-gRPC prefix to both `CMAKE_FIND_ROOT_PATH` and `CMAKE_PREFIX_PATH` (required because Buildroot sets `CMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY`), set `Protobuf_PROTOC_EXECUTABLE="$SDK/bin/protoc"`, and define the imported `gRPC::grpc_cpp_plugin` executable target pointing to the host binary.
- **Long remote builds**: Use `systemd-run --user` (with `Linger=yes`) rather than `tmux` for scripted cross-builds on the build VM — it survives SSH disconnects, isolates build processes in a cgroup, and captures clean `journalctl` logs and exit codes.

---

## 4. Telemetry Storage Policy (`/data` SSD Primary + eMMC Fallback)

**Decision:** Do **not** write 1 Hz SQLite WAL telemetry directly to the root eMMC boot partition when a dedicated NVMe/SSD `/data` partition is available. Continuous WAL writes and checkpoints needlessly wear boot flash.

### Mountpoint-Safe Fallback Design
1. **`/etc/fstab` prerequisite**: Mount `/data` with `nofail,x-systemd.device-timeout=10s` so `systemd` creates `data.mount` and boots cleanly even if the SSD is disconnected or failed.
2. **Systemd ordering (`psb-svc.service`)**:
   - `After=network.target data.mount`
   - `Wants=data.mount` *(soft dependency — never `Requires=`, so `psb-svc` still starts in degraded eMMC-fallback mode if the SSD is absent).*
3. **Pre-start storage selector (`ExecStartPre=/usr/local/bin/psb-svc-prepare-storage.sh`)**:
   ```sh
   #!/bin/sh
   set -eu
   mkdir -p /run/psb
   if mountpoint -q /data && [ -w /data ]; then
       mkdir -p /data/psb
       ln -sfn /data/psb /run/psb/storage
       echo "psb-svc storage: using NVMe SSD (/data/psb)"
   else
       mkdir -p /var/lib/psb
       ln -sfn /var/lib/psb /run/psb/storage
       echo "psb-svc storage: WARNING /data not mounted; falling back to eMMC (/var/lib/psb)" >&2
   fi
   ```
4. **SQLite configuration (`/etc/psb/psb-svc.toml`)**:
   - Set `sqlite_path = "/run/psb/storage/telemetry.sqlite"`.
   - Because `/run/psb/storage` is a directory symlink, `telemetry.sqlite`, `telemetry.sqlite-wal`, and `telemetry.sqlite-shm` stay co-located on the selected filesystem, and `psb-svc` **never** accidentally writes into an unmounted `/data` mountpoint folder on the root eMMC.

---

## 5. Service, Network, Auth & Boot Configuration

Both services are **enabled on boot** (`WantedBy=multi-user.target`, `Restart=on-failure`, `RestartSec=2`).

### `psb-svc` (`/etc/psb/psb-svc.toml`)
```toml
instance_id = "ok3568"
topology_path = "/etc/psb/topology.toml"
poll_interval_ms = 1000
poll_failure_offline_threshold = 3
connect_timeout_ms = 3000
event_ring_capacity = 500
allow_local_mutating_operations = true
allow_remote_mutating_operations = true

[listen]
unix_socket = "/run/psb/psb-svc.sock"
socket_permissions = "0660"
require_local_auth = false

[storage]
sqlite_path = "/run/psb/storage/telemetry.sqlite"
raw_retention_days = 7
rollup_retention_days = 90
prune_interval_sec = 3600

[influx]
enabled = false

[auth]
require_api_key = false
```

### `psb-gateway` (`/etc/psb/psb-gateway.toml`)
```toml
listen_host = "0.0.0.0"
listen_port = 28080
require_api_key = false
allow_writes = true
allow_shared_write_lease = true

[upstream]
target = "unix:///run/psb/psb-svc.sock"
```

- **Port `28080` on `0.0.0.0`**: Dedicated LAN port for the embedded Web UI and REST/SSE API (`http://<board-ip>:28080/`), avoiding collisions with default HTTP/8080 services.
- **No-auth read/write default**: Intended for Jianwei's isolated lab/instrument LAN; can be switched to per-operator API keys (`require_api_key = true`, `[[operator]]` hashes) per [ADR 009](../adr/009-gateway-auth-and-write-ownership-lease.md) without recompiling.
- **Service account**: Current bench deployment runs with `User=root`, `Group=dialout`. For the official Buildroot image, consider provisioning a dedicated unprivileged `psb` user in group `dialout` via `BR2_ROOTFS_USERS_TABLES` (ensuring `/data/psb` and `/var/lib/psb` ownership matches).

---

## 6. RS-485 Serial Bus & `psb-tui` Coexistence

- **Configurable serial port**: Do **not** hardcode a specific `/dev/ttyS*` or `/dev/ttyUSB*` port in binaries or systemd units. Configure the active UART/USB-RS485 device path and baud rate (`115200`) exclusively in `/etc/psb/topology.toml` per carrier wiring.
- **Auto-direction RS-485 transceivers**: Isolated TTL-to-RS485 converters with hardware auto-direction control (such as the Waveshare TTL-to-RS485 (C)) operate over standard 8N1 Linux UARTs with no kernel DTS GPIO DE/RE changes required.
- **Shared topology for `psb-tui`**: Symlink `/root/.config/psb/topology.toml -> /etc/psb/topology.toml` (or set `XDG_CONFIG_HOME`) so `psb-tui` automatically shares the appliance's bus topology without duplicating config files.
- **Exclusive serial ownership**: Both `psb-svc` and `psb-tui` open the RS-485 serial port directly. Stop `psb-svc` before launching `psb-tui` interactively:
  ```bash
  systemctl stop psb-svc && psb-tui; systemctl start psb-svc
  ```

---

## 7. Buildroot `fs-overlay` Adaptation Checklist

To bake this deployment into the official OK3568-C Buildroot image (`buildroot/board/rockchip/rk3566_rk3568/fs-overlay-c/`):

| Overlay Path | Purpose |
| --- | --- |
| `usr/bin/{psb-svc,psb-gateway,psbctl,psb-tui}` | Cross-compiled AArch64 binaries (or `/usr/local/bin/*` + `etc/profile.d/local-bin.sh` + `/usr/bin/*` symlinks) |
| `usr/local/bin/psb-svc-prepare-storage.sh` | Mountpoint-safe `/data/psb` → `/var/lib/psb` storage selector (`0755`) |
| `etc/psb/psb-svc.toml` | Daemon config pointing `sqlite_path` to `/run/psb/storage/telemetry.sqlite` |
| `etc/psb/psb-gateway.toml` | LAN `0.0.0.0:28080` no-auth read/write gateway config |
| `etc/psb/topology.toml` | Site/carrier RS-485 bus & board topology (serial port configured per hardware wiring) |
| `root/.config/psb/topology.toml` | Symlink → `/etc/psb/topology.toml` for `psb-tui` |
| `etc/systemd/system/psb-svc.service` | Unit with `After=network.target data.mount`, `Wants=data.mount`, `ExecStartPre=.../psb-svc-prepare-storage.sh` |
| `etc/systemd/system/psb-gateway.service` | Unit with `After=network.target psb-svc.service`, `Wants=psb-svc.service` |
| `etc/systemd/system/multi-user.target.wants/psb-svc.service` | Symlink → `/etc/systemd/system/psb-svc.service` (boot-enabled) |
| `etc/systemd/system/multi-user.target.wants/psb-gateway.service` | Symlink → `/etc/systemd/system/psb-gateway.service` (boot-enabled) |
