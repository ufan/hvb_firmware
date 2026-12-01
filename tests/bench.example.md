# Local Bench & Test Target Inventory (Template)

Copy this file to `tests/bench.local.md` (gitignored) and record the physical probes, serial ports, PSB boards, and SSH test machines attached to your workstation or lab network.

---

## 1. Local Workstation (`L2` Bench HIL)

- **SWD Debug Probes**:
  - Primary: `<e.g. SEGGER J-Link PLUS (-r jlink)>`
  - Secondary: `<e.g. CMSIS-DAP / Raspberry Pi Debug Probe (-r openocd), UART shell on /dev/ttyACM*>`
- **RS-485 Serial Adapters**:
  - `<e.g. /dev/ttyUSB0 or /dev/ttyACM2 @ 115200 8N1>`
- **Local Topology File**: `<e.g. ~/.psb_demo_app/topology.toml>`

### Attached Boards

| Nickname | Variant & HW Rev | RS-485 Port | Slave ID | SWD Connected? | Calibrated (Preserve Bank 2 NVS)? | Load / Safety Notes |
| --- | --- | --- | --- | --- | --- | --- |
| `<hvb-bench>` | `jw_hvb` (rev A, 2ch) | `/dev/ttyUSB0` | `1` | Yes (`jlink`) | Yes — **never `--erase`** | Open-circuit / dummy load; safe for `--Mode ci` |
| `<lvb-bench>` | `jw_lvb` (10ch) | `/dev/ttyUSB0` | `2` | No | Yes | Powers downstream rails — **do not toggle outputs without confirmation** |

---

## 2. Remote SSH Integration Targets (`L3` Appliance / IPC)

| SSH Host Alias | Architecture & OS | Role | Attached RS-485 Bus / Topology | Notes |
| --- | --- | --- | --- | --- |
| `<edge-sbc-host>` | `aarch64` Linux | Standalone / edge appliance (`psb-svc` + `psb-gateway` ARM64 tarball) | `<e.g. /dev/ttyS4, ~/.psb_demo_app/topology.toml>` | Check running `systemctl status psb-svc` before opening serial port |
| `<ipc-host>` | `x86_64` Ubuntu | Instrument IPC (`psb-svc` + `psb-gateway` x86_64 tarball / Muon service integration) | `<e.g. /dev/ttyUSB0 or remote mock>` | SSH key configured in `~/.ssh/config` |
