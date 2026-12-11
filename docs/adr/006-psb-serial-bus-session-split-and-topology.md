# ADR 006: `PsbSerialBus` / `PsbBoardSession` Split and Shared Topology Schema

Date: 2026-07-20
Status: Accepted (Implemented; `psb_modbus_core` later consolidated into `host/libs/psb_core/` (`Psb::Core`) per [ADR 010](010-four-tier-host-architecture-and-sdk.md))

## Problem

An earlier single-board `PsbModbusClient` coupled physical serial-port ownership
with a single Modbus slave ID, preventing one client or service process from
addressing multiple PSB boards on an RS-485 multi-drop line or managing boards
across multiple serial adapters. Opening the same serial device from two
independent client instances either fails with an exclusive-port lock error or
corrupts RS-485 traffic through concurrent master frames.

## Decisions

### 1. Split `PsbSerialBus` from `PsbBoardSession`

`psb_modbus_core` separates physical port ownership from per-board protocol
state:

- **`PsbSerialBus`** (`host/libs/psb_modbus_core/psb_serial_bus.h`) owns one physical
  serial port (`connect`, `disconnect`, `readInputRegs`, `readHoldingRegs`,
  `writeRegs`), attributes raw frame callbacks by `slaveId`, and provides a
  slave-indexed `attachTestArrays` seam for hardware-free testing.
- **`PsbBoardSession`** (`host/libs/psb_modbus_core/psb_board_session.h`) represents
  one Modbus slave ID on a `PsbSerialBus`. It owns per-board protocol state
  (such as cached `currentUnitExp` and capability-gated register batching) and
  routes every Modbus transaction through its parent `PsbSerialBus`.

Mutex-wrapping a shared handle inside `PsbModbusClient` and spawning a separate
OS process per bus were rejected: RS-485 bus serialization belongs at the
structural bus/session boundary without cross-process IPC overhead.

### 2. Single-Worker-Per-Bus Serialization Rule

`PsbSerialBus` is intentionally **not** internally mutex-locked. RS-485 is
inherently single-master/single-writer; callers enforce thread safety
structurally by driving each `PsbSerialBus` from at most one worker thread at a
time. In `psb_demo_tui`, each configured bus owns one `BusWorker` thread:
boards on separate serial adapters poll concurrently, while boards sharing an
RS-485 bus are serialized naturally on that bus's worker queue. Live topology
edits (`applyNewBoardsLive()` / `removeGoneBoardsLive()`) attach or drain boards
on their owning `BusWorker` without cross-thread port access.

### 3. `PsbModbusClient` Single-Board Facade

`PsbModbusClient` (`host/libs/psb_modbus_core/psb_modbus_client.h`) retains its
single-board public surface as a thin facade owning one `PsbSerialBus` plus one
`PsbBoardSession`. Single-board callers (`psb_demo_gui`, `psb_demo_cli`,
`psb_factory_tool`) run through the exact same bus/session implementation
without maintaining parallel Modbus code paths.

### 4. Shared `TopologyConfig` TOML Schema

`TopologyConfig` (`host/libs/psb_modbus_core/topology_config.h`, parsed via
`toml++`) is the canonical connection and grouping schema shared across
`psb_demo_tui`, `psb_demo_cli`, `psb-svc`, `psbctl`, and `psb-gateway`:

```cpp
struct BoardConfig {
    std::string nickname;
    int slaveId = 1;
    std::vector<std::string> channelAliases; // sparse; "" = unset
};
struct BusConfig {
    std::string name;
    std::string port;
    int baudRate = 115200;
    std::vector<BoardConfig> boards;
};
struct GroupChannelRef {
    std::string boardNickname;
    int channelIndex = 0;
    std::string alias;
};
struct GroupConfig {
    std::string name;
    std::vector<GroupChannelRef> channels;
};
struct TopologyConfig {
    std::vector<BusConfig> buses;
    std::vector<GroupConfig> groups;

    static std::optional<TopologyConfig> load(const std::string& path);
    bool save(const std::string& path) const;
    static bool exists(const std::string& path);
    static TopologyConfig singleBoard(const std::string& port, int baud,
                                      int slaveId, const std::string& nickname = "board1");
    static std::string defaultPath();            // ~/.psb_demo_app/topology.toml
    static std::string lastSingleConnectPath();  // ~/.psb_demo_app/last_single.toml
    int totalBoardCount() const;
};
```

```toml
[[bus]]
name = "bus1"
port = "/dev/ttyUSB0"
baud_rate = 115200

  [[bus.board]]
  nickname = "hvb-bench"
  slave_id = 1
  channel_aliases = ["drift", "mesh"]

[[group]]
name = "detector-bias"

  [[group.channel]]
  board = "hvb-bench"
  channel = 0
  alias = "drift"
```

- **Unique board nicknames**: Every board requires a unique `nickname`, which
  serves as its stable external identifier across UI switchers, Operator Channel
  Groups (`[[group]]`), and service APIs even if ports or slave IDs change.
- **No static variant fields**: Hardware variant, protocol version, hardware
  revision, and channel capabilities are never persisted in `topology.toml`;
  they are discovered live via `readSystemInfo()` upon connection.

### 5. Separation of Topology, Quick-Connect State, and Runtime Preferences

Three distinct configuration concerns stay in separate files so none overwrites
another:

- **Authored topology**: `TopologyConfig::defaultPath()`
  (`~/.psb_demo_app/topology.toml` for interactive tools; `/etc/psb/topology.toml`
  for `psb-svc`). `TopologyConfig::load()` returns `std::optional<TopologyConfig>`,
  with `TopologyConfig::exists()` distinguishing missing vs. malformed files.
- **Single-board quick-connect state**: `TopologyConfig::lastSingleConnectPath()`
  (`~/.psb_demo_app/last_single.toml`), used exclusively by `psb_demo_tui`'s
  Single Board quick-connect modal so quick-connect never clobbers a multi-board
  topology.
- **App runtime preferences**: `AppPreferences`
  (`host/libs/psb_modbus_core/app_preferences.h`, `~/.psb_demo_app/preferences.toml`)
  stores TUI runtime tuning (`timeoutMs`, `pollIntervalS`) outside hardware
  topology files.

`psb_demo_tui` always launches into interactive mode selection (accepting only
`--version` and `--help` on the command line), while `psb_demo_cli` accepts
CLI11 flags (`-p,--port`, `-b,--baud`, `-i,--id`, `-t,--timeout`,
`-T,--topology`, `--board`, `--save`) to address one target board per command.

## Non-Goals

- Multi-board UI in `psb_demo_gui` or `psb_factory_tool`.
- Orchestrating multiple boards within a single `psb_demo_cli` invocation.
- Modbus TCP transport (serial RTU only at the `psb_modbus_core` layer).
- Cross-board atomic transactions (writes to distinct boards execute
  independently).
