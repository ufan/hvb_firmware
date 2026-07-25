# psb-svc Read-Only Daemon Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build Milestone 1 from `docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`: a read-only local `psb-svc` daemon with cached snapshots, event stream, baseline gRPC Unix socket adapter, `psbctl`, systemd unit, and Linux deploy tarball.

**Architecture:** Add a transport-independent `psb_service_core` library that owns daemon config, topology loading, board runtime snapshots, and event ring. Add `psb_service_grpc` as the baseline service communication adapter plus two executables, `psb-svc` and `psbctl`, without changing existing direct-serial CLI/TUI/factory tools. Keep v1 read-only: no raw Modbus, no calibration, no board writes, no topology mutation.

**Tech Stack:** C++17, CMake/Ninja, Catch2, CLI11, toml++, gRPC/protobuf, existing `psb_modbus_core`.

---

## Scope Boundary

This plan implements only Milestone 1.

Included:
- load `/etc/psb/psb-svc.toml` and `/etc/psb/topology.toml`, with CLI overrides for tests/dev
- read-only board runtime snapshots
- offline/online board lifecycle state
- bounded sequence-numbered event ring
- gRPC service over Unix domain socket
- `psbctl health`, `topology`, `status`, `watch`
- systemd unit and deploy tarball

Excluded:
- mutating/control RPCs
- topology CRUD
- raw Modbus RPCs
- calibration/factory flows
- TCP/TLS/auth
- adapting existing `psb_demo_cli` or `psb_demo_tui` to service mode

## Current Status and Design Update

Milestone 1 has been implemented on `main` and live-tested with multiple boards
on one serial bus. The design has since been clarified:

- `psb_service_core` is the stable Power Supply Service API boundary for
  service adapters and in-process integrators.
- gRPC over Unix domain socket is the required baseline communication adapter,
  not the only architectural path.
- Future adapters, such as D-Bus, Zenoh, ZeroMQ, TCP/gRPC, or HTTP/WebSocket,
  must reuse `psb_service_core`.
- Calibration remains outside psb-svc entirely. It is local direct tooling
  only, not a local psb-svc API and never a remote API.
- Future write operations must pass through a service-core policy gate before
  touching hardware.

Use the task list below as the historical Milestone 1 build record. The next
work should be a Milestone 1.5 hardening plan, not a second implementation of
the read-only daemon.

## Milestone 1.5 Follow-Up Plan

**Goal:** Harden the implemented daemon into a reliable adapter-facing service
core before adding operational writes.

**Files:**
- Modify: `tools/psb_service_core/*`
- Modify: `tools/psb_service_grpc/*`
- Modify: `docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`
- Test: `tools/psb_service_core/tests/*`
- Test: new `tools/psb_service_grpc/tests/*`

- [x] **Task A: Service-core API version metadata**
  - Add source-level service-core API version constants or metadata.
  - Expose them without depending on gRPC/protobuf.
  - Add tests that assert the expected version string/major/minor values.

- [x] **Task B: Adapter-facing service-core boundary tests**
  - Add tests that exercise read-only service-core APIs without transport code.
  - Confirm snapshots and event replay can be consumed by an adapter facade.
  - Confirm no calibration operations are exposed by service-core APIs.

- [x] **Task C: gRPC adapter integration tests**
  - Start the Unix-socket server in a test process/thread.
  - Verify `Health`, `GetTopology`, `GetSnapshot`, unknown board/group errors,
    and `SubscribeEvents` replay/out-of-range behavior.

- [x] **Task D: Mock board runtime tests**
  - Introduce a fake or virtual board/session seam for service-core tests.
  - Verify online connect, polling cache refresh, poll failure, and
    stale/offline transition without real hardware.

- [x] **Task E: Write-policy design before Milestone 2**
  - Define the service-core authorization/policy context used by all future
    mutating APIs.
  - Keep adapter identity mapping transport-specific, but make the final allow
    or deny decision core-owned.
  - Add denial tests before adding any operational write command.

## File Structure

- Create `tools/psb_service_core/`
  - `CMakeLists.txt`: library + tests
  - `service_config.h/.cpp`: daemon config paths, TOML load, defaults
  - `service_event.h/.cpp`: event types, event ring, sequence handling
  - `service_snapshot.h`: domain snapshot structs
  - `board_runtime.h/.cpp`: one board runtime, connection state, polling facade
  - `service_runtime.h/.cpp`: topology load, board runtime collection, snapshot/event API
  - `tests/`: Catch2 tests for config, events, snapshots/runtime without real hardware
- Create `tools/psb_service_grpc/`
  - `CMakeLists.txt`: protobuf/gRPC generation and adapter library
  - `proto/psb_service.proto`: v1 API/messages
  - `grpc_server.h/.cpp`: server wrapper for `psb-svc`
  - `grpc_client.h/.cpp`: small client wrapper for `psbctl`
  - `grpc_mapping.h/.cpp`: domain/protobuf conversion
- Create `tools/psb_svc/`
  - `CMakeLists.txt`
  - `main.cpp`: daemon entrypoint
  - `psb-svc.example.toml`
  - `topology.example.toml`
  - `psb-svc.service`
  - `README.md`
- Create `tools/psbctl/`
  - `CMakeLists.txt`
  - `main.cpp`: CLI client
- Create `tools/deploy_psb_svc_linux.sh`
- Modify `tools/CMakeLists.txt`
  - add `BUILD_SERVICE` option
  - find protobuf/gRPC when service is enabled
  - add new subdirectories

## Task 1: Service Config

**Files:**
- Create: `tools/psb_service_core/CMakeLists.txt`
- Create: `tools/psb_service_core/service_config.h`
- Create: `tools/psb_service_core/service_config.cpp`
- Create: `tools/psb_service_core/tests/CMakeLists.txt`
- Create: `tools/psb_service_core/tests/test_service_config.cpp`
- Modify: `tools/CMakeLists.txt`

- [ ] **Step 1: Add service-core CMake skeleton**

Create `tools/psb_service_core/CMakeLists.txt`:

```cmake
add_library(psb_service_core STATIC
    service_config.cpp
)

target_include_directories(psb_service_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(psb_service_core
    PUBLIC psb_modbus_core
    PUBLIC tomlplusplus::tomlplusplus
)

target_compile_features(psb_service_core PUBLIC cxx_std_17)
target_compile_options(psb_service_core PRIVATE -Wall -Wextra)

add_subdirectory(tests)
```

Create `tools/psb_service_core/tests/CMakeLists.txt`:

```cmake
add_executable(psb_service_core_tests
    test_service_config.cpp
)

target_link_libraries(psb_service_core_tests PRIVATE
    psb_service_core
    Catch2::Catch2WithMain
)

target_compile_features(psb_service_core_tests PRIVATE cxx_std_17)
target_compile_options(psb_service_core_tests PRIVATE -Wall -Wextra)
```

Modify `tools/CMakeLists.txt` by adding `BUILD_SERVICE` near the existing top-level options, then add `psb_service_core` after `add_subdirectory(psb_modbus_core)`:

```cmake
option(BUILD_SERVICE "Build psb-svc headless service and psbctl" OFF)

add_subdirectory(psb_modbus_core)

if(BUILD_SERVICE)
    add_subdirectory(psb_service_core)
endif()
```

- [ ] **Step 2: Write failing config tests**

Create `tools/psb_service_core/tests/test_service_config.cpp`:

```cpp
#include "service_config.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
}

TEST_CASE("ServiceConfig - defaults match system service paths", "[service_config]") {
    const auto cfg = psb::svc::ServiceConfig::defaults();

    CHECK(cfg.configPath == "/etc/psb/psb-svc.toml");
    CHECK(cfg.topologyPath == "/etc/psb/topology.toml");
    CHECK(cfg.socketPath == "/run/psb/psb-svc.sock");
    CHECK(cfg.pollIntervalMs == 1000);
    CHECK(cfg.connectTimeoutMs == 3000);
    CHECK(cfg.eventRingCapacity == 500);
}

TEST_CASE("ServiceConfig - missing config file uses defaults", "[service_config]") {
    const auto path = tempPath("psb_svc_missing_config.toml");
    std::filesystem::remove(path);

    auto loaded = psb::svc::ServiceConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->configPath == path);
    CHECK(loaded->topologyPath == "/etc/psb/topology.toml");
    CHECK(loaded->socketPath == "/run/psb/psb-svc.sock");
}

TEST_CASE("ServiceConfig - TOML overrides paths and timings", "[service_config]") {
    const auto path = tempPath("psb_svc_config.toml");
    std::ofstream out(path);
    out << "topology_path = '/tmp/topology.toml'\n";
    out << "socket_path = '/tmp/psb-svc.sock'\n";
    out << "poll_interval_ms = 250\n";
    out << "connect_timeout_ms = 1200\n";
    out << "event_ring_capacity = 42\n";
    out.close();

    auto loaded = psb::svc::ServiceConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->configPath == path);
    CHECK(loaded->topologyPath == "/tmp/topology.toml");
    CHECK(loaded->socketPath == "/tmp/psb-svc.sock");
    CHECK(loaded->pollIntervalMs == 250);
    CHECK(loaded->connectTimeoutMs == 1200);
    CHECK(loaded->eventRingCapacity == 42);
}

TEST_CASE("ServiceConfig - malformed TOML returns nullopt", "[service_config]") {
    const auto path = tempPath("psb_svc_bad_config.toml");
    std::ofstream(path) << "not = [valid\n";

    auto loaded = psb::svc::ServiceConfig::load(path);

    CHECK_FALSE(loaded.has_value());
}
```

- [ ] **Step 3: Verify tests fail**

Run:

```bash
cmake -S tools -B tools/build-service -G Ninja -DBUILD_SERVICE=ON
cmake --build tools/build-service --target psb_service_core_tests -j
```

Expected: compile failure because `service_config.h` does not exist.

- [ ] **Step 4: Implement config loader**

Create `tools/psb_service_core/service_config.h`:

```cpp
#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace psb::svc {

struct ServiceConfig {
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyPath = "/etc/psb/topology.toml";
    std::string socketPath = "/run/psb/psb-svc.sock";
    int pollIntervalMs = 1000;
    int connectTimeoutMs = 3000;
    size_t eventRingCapacity = 500;

    static ServiceConfig defaults();
    static std::optional<ServiceConfig> load(const std::string& path);
};

} // namespace psb::svc
```

Create `tools/psb_service_core/service_config.cpp`:

```cpp
#include "service_config.h"

#include <filesystem>
#include <toml++/toml.hpp>

namespace psb::svc {

ServiceConfig ServiceConfig::defaults() {
    return {};
}

std::optional<ServiceConfig> ServiceConfig::load(const std::string& path) {
    ServiceConfig cfg = ServiceConfig::defaults();
    cfg.configPath = path;

    if (!std::filesystem::exists(path)) {
        return cfg;
    }

    try {
        auto tbl = toml::parse_file(path);
        cfg.topologyPath = tbl["topology_path"].value_or(cfg.topologyPath);
        cfg.socketPath = tbl["socket_path"].value_or(cfg.socketPath);
        cfg.pollIntervalMs = tbl["poll_interval_ms"].value_or(cfg.pollIntervalMs);
        cfg.connectTimeoutMs = tbl["connect_timeout_ms"].value_or(cfg.connectTimeoutMs);
        cfg.eventRingCapacity = static_cast<size_t>(
            tbl["event_ring_capacity"].value_or(static_cast<int64_t>(cfg.eventRingCapacity)));
        if (cfg.pollIntervalMs < 100) cfg.pollIntervalMs = 100;
        if (cfg.connectTimeoutMs < 100) cfg.connectTimeoutMs = 100;
        if (cfg.eventRingCapacity < 1) cfg.eventRingCapacity = 1;
        return cfg;
    } catch (const toml::parse_error&) {
        return std::nullopt;
    }
}

} // namespace psb::svc
```

- [ ] **Step 5: Verify config tests pass**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
./tools/build-service/psb_service_core/tests/psb_service_core_tests "[service_config]"
```

Expected: all `[service_config]` tests pass.

- [ ] **Step 6: Commit**

```bash
git add tools/CMakeLists.txt tools/psb_service_core
git commit -m "feat(psb_service_core): add service config"
```

## Task 2: Event Ring

**Files:**
- Create: `tools/psb_service_core/service_event.h`
- Create: `tools/psb_service_core/service_event.cpp`
- Create: `tools/psb_service_core/tests/test_service_event.cpp`
- Modify: `tools/psb_service_core/CMakeLists.txt`
- Modify: `tools/psb_service_core/tests/CMakeLists.txt`

- [ ] **Step 1: Write failing event tests**

Create `tools/psb_service_core/tests/test_service_event.cpp`:

```cpp
#include "service_event.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("EventRing - append assigns monotonic sequence", "[service_event]") {
    psb::svc::EventRing ring(10);

    const auto a = ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "started");
    const auto b = ring.append(psb::svc::ServiceEventKind::TopologyLoaded, "topology", "loaded");

    CHECK(a.sequence == 1);
    CHECK(b.sequence == 2);
    CHECK(ring.latestSequence() == 2);
}

TEST_CASE("EventRing - replay after sequence returns later records", "[service_event]") {
    psb::svc::EventRing ring(10);
    ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "started");
    ring.append(psb::svc::ServiceEventKind::BoardOnline, "board1", "online");

    auto replay = ring.replayAfter(1);

    REQUIRE(replay.status == psb::svc::EventReplayStatus::Ok);
    REQUIRE(replay.events.size() == 1);
    CHECK(replay.events[0].sequence == 2);
    CHECK(replay.events[0].source == "board1");
}

TEST_CASE("EventRing - bounded retention reports out of range", "[service_event]") {
    psb::svc::EventRing ring(2);
    ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "1");
    ring.append(psb::svc::ServiceEventKind::BoardOnline, "board1", "2");
    ring.append(psb::svc::ServiceEventKind::BoardOffline, "board1", "3");

    auto replay = ring.replayAfter(0);

    CHECK(ring.oldestSequence() == 2);
    CHECK(replay.status == psb::svc::EventReplayStatus::OutOfRange);
    CHECK(replay.events.empty());
}
```

- [ ] **Step 2: Wire test and verify failure**

Modify `tools/psb_service_core/tests/CMakeLists.txt`:

```cmake
add_executable(psb_service_core_tests
    test_service_config.cpp
    test_service_event.cpp
)
```

Modify `tools/psb_service_core/CMakeLists.txt`:

```cmake
add_library(psb_service_core STATIC
    service_config.cpp
    service_event.cpp
)
```

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
```

Expected: compile failure because `service_event.h` does not exist.

- [ ] **Step 3: Implement event ring**

Create `tools/psb_service_core/service_event.h`:

```cpp
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace psb::svc {

enum class ServiceEventKind {
    ServiceStarted,
    ServiceStopping,
    TopologyLoaded,
    BoardConnecting,
    BoardOnline,
    BoardOffline,
    BoardSnapshotUpdated,
    GroupSnapshotUpdated,
    MessageRecord,
};

struct ServiceEvent {
    uint64_t sequence = 0;
    ServiceEventKind kind = ServiceEventKind::ServiceStarted;
    std::string source;
    std::string text;
    std::chrono::system_clock::time_point timestamp{};
};

enum class EventReplayStatus {
    Ok,
    OutOfRange,
};

struct EventReplay {
    EventReplayStatus status = EventReplayStatus::Ok;
    std::vector<ServiceEvent> events;
};

class EventRing {
public:
    explicit EventRing(size_t capacity);

    ServiceEvent append(ServiceEventKind kind, std::string source, std::string text);
    EventReplay replayAfter(uint64_t afterSequence) const;
    uint64_t latestSequence() const;
    uint64_t oldestSequence() const;
    size_t capacity() const;

private:
    size_t m_capacity;
    uint64_t m_nextSequence = 1;
    std::vector<ServiceEvent> m_events;
    mutable std::mutex m_mutex;
};

} // namespace psb::svc
```

Create `tools/psb_service_core/service_event.cpp`:

```cpp
#include "service_event.h"

#include <algorithm>
#include <utility>

namespace psb::svc {

EventRing::EventRing(size_t capacity)
    : m_capacity(std::max<size_t>(1, capacity)) {}

ServiceEvent EventRing::append(ServiceEventKind kind, std::string source, std::string text) {
    std::lock_guard<std::mutex> lock(m_mutex);
    ServiceEvent event;
    event.sequence = m_nextSequence++;
    event.kind = kind;
    event.source = std::move(source);
    event.text = std::move(text);
    event.timestamp = std::chrono::system_clock::now();
    m_events.push_back(event);
    if (m_events.size() > m_capacity) {
        m_events.erase(m_events.begin());
    }
    return event;
}

EventReplay EventRing::replayAfter(uint64_t afterSequence) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_events.empty() && afterSequence < m_events.front().sequence - 1) {
        return {EventReplayStatus::OutOfRange, {}};
    }

    EventReplay replay;
    for (const auto& event : m_events) {
        if (event.sequence > afterSequence) {
            replay.events.push_back(event);
        }
    }
    return replay;
}

uint64_t EventRing::latestSequence() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_nextSequence - 1;
}

uint64_t EventRing::oldestSequence() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_events.empty() ? 0 : m_events.front().sequence;
}

size_t EventRing::capacity() const {
    return m_capacity;
}

} // namespace psb::svc
```

- [ ] **Step 4: Verify event tests pass**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
./tools/build-service/psb_service_core/tests/psb_service_core_tests "[service_event]"
```

Expected: all `[service_event]` tests pass.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core
git commit -m "feat(psb_service_core): add service event ring"
```

## Task 3: Snapshot Types and Topology Projection

**Files:**
- Create: `tools/psb_service_core/service_snapshot.h`
- Create: `tools/psb_service_core/service_snapshot.cpp`
- Create: `tools/psb_service_core/tests/test_service_snapshot.cpp`
- Modify: `tools/psb_service_core/CMakeLists.txt`
- Modify: `tools/psb_service_core/tests/CMakeLists.txt`

- [ ] **Step 1: Write failing snapshot tests**

Create `tools/psb_service_core/tests/test_service_snapshot.cpp`:

```cpp
#include "service_snapshot.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Snapshots - topology projection uses names as IDs", "[service_snapshot]") {
    psb::TopologyConfig topo;
    psb::BusConfig bus;
    bus.name = "bench";
    bus.port = "/dev/ttyACM2";
    psb::BoardConfig board;
    board.nickname = "hvb-left";
    board.slaveId = 1;
    board.channelAliases = {"bias", "guard"};
    bus.boards.push_back(board);
    topo.buses.push_back(bus);
    psb::GroupConfig group;
    group.name = "detectors";
    group.channels.push_back({"hvb-left", 0, "D0"});
    topo.groups.push_back(group);

    auto snapshot = psb::svc::makeTopologySnapshot(topo, 7);

    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.revision == 7);
    CHECK(snapshot.boards[0].boardId == "hvb-left");
    CHECK(snapshot.boards[0].channelNames[0] == "bias");
    REQUIRE(snapshot.groups.size() == 1);
    CHECK(snapshot.groups[0].groupId == "detectors");
    CHECK(snapshot.groups[0].channels[0].groupChannelId == "detectors/D0");
}

TEST_CASE("Snapshots - empty channel alias falls back to CHn", "[service_snapshot]") {
    psb::TopologyConfig topo = psb::TopologyConfig::singleBoard("/dev/ttyACM2", 115200, 1, "board1");
    topo.buses[0].boards[0].channelAliases = {"", "named"};

    auto snapshot = psb::svc::makeTopologySnapshot(topo, 1);

    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].channelName(0) == "CH0");
    CHECK(snapshot.boards[0].channelName(1) == "named");
    CHECK(snapshot.boards[0].channelName(2) == "CH2");
}
```

- [ ] **Step 2: Wire test and verify failure**

Add `service_snapshot.cpp` to `psb_service_core` sources and `test_service_snapshot.cpp` to `psb_service_core_tests`.

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
```

Expected: compile failure because `service_snapshot.h` does not exist.

- [ ] **Step 3: Implement snapshot projection**

Create `tools/psb_service_core/service_snapshot.h`:

```cpp
#pragma once

#include "topology_config.h"
#include "types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace psb::svc {

enum class BoardConnectionState {
    Offline,
    Connecting,
    Online,
};

struct TopologyBoardSnapshot {
    std::string busName;
    std::string boardId;
    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    std::vector<std::string> channelNames;

    std::string channelName(int channelIndex) const;
};

struct TopologyGroupChannelSnapshot {
    std::string groupChannelId;
    std::string alias;
    std::string boardId;
    int channelIndex = 0;
};

struct TopologyGroupSnapshot {
    std::string groupId;
    std::vector<TopologyGroupChannelSnapshot> channels;
};

struct TopologySnapshot {
    uint64_t revision = 0;
    std::vector<TopologyBoardSnapshot> boards;
    std::vector<TopologyGroupSnapshot> groups;
};

struct ChannelSnapshot {
    std::string boardId;
    int channelIndex = 0;
    std::string name;
    uint16_t capabilityFlags = 0;
    ChannelInfo live;
    ChannelConfig config;
    ChannelCalConfig calibration;
    bool online = false;
    std::chrono::system_clock::time_point updatedAt{};
};

struct BoardSnapshot {
    std::string boardId;
    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    BoardConnectionState state = BoardConnectionState::Offline;
    std::string lastError;
    SystemInfo systemInfo;
    SystemConfig systemConfig;
    std::vector<ChannelSnapshot> channels;
    std::chrono::system_clock::time_point updatedAt{};
};

struct ServiceSnapshot {
    std::chrono::system_clock::time_point startedAt{};
    std::string configPath;
    std::string topologyPath;
    uint64_t topologyRevision = 0;
    uint64_t eventSequence = 0;
    uint64_t oldestEventSequence = 0;
    size_t eventRingCapacity = 0;
    TopologySnapshot topology;
    std::vector<BoardSnapshot> boards;
};

TopologySnapshot makeTopologySnapshot(const TopologyConfig& topology, uint64_t revision);

} // namespace psb::svc
```

Create `tools/psb_service_core/service_snapshot.cpp`:

```cpp
#include "service_snapshot.h"

namespace psb::svc {

std::string TopologyBoardSnapshot::channelName(int channelIndex) const {
    if (channelIndex >= 0 &&
        channelIndex < static_cast<int>(channelNames.size()) &&
        !channelNames[channelIndex].empty()) {
        return channelNames[channelIndex];
    }
    return psb::defaultChannelAlias(channelIndex);
}

TopologySnapshot makeTopologySnapshot(const TopologyConfig& topology, uint64_t revision) {
    TopologySnapshot snapshot;
    snapshot.revision = revision;

    for (const auto& bus : topology.buses) {
        for (const auto& board : bus.boards) {
            TopologyBoardSnapshot out;
            out.busName = bus.name;
            out.boardId = board.nickname;
            out.port = bus.port;
            out.baudRate = bus.baudRate;
            out.slaveId = board.slaveId;
            out.channelNames = board.channelAliases;
            snapshot.boards.push_back(out);
        }
    }

    for (const auto& group : topology.groups) {
        TopologyGroupSnapshot out;
        out.groupId = group.name;
        for (const auto& ch : group.channels) {
            TopologyGroupChannelSnapshot gout;
            gout.alias = ch.alias.empty() ? psb::defaultChannelAlias(ch.channelIndex) : ch.alias;
            gout.groupChannelId = group.name + "/" + gout.alias;
            gout.boardId = ch.boardNickname;
            gout.channelIndex = ch.channelIndex;
            out.channels.push_back(gout);
        }
        snapshot.groups.push_back(out);
    }

    return snapshot;
}

} // namespace psb::svc
```

- [ ] **Step 4: Verify snapshot tests pass**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
./tools/build-service/psb_service_core/tests/psb_service_core_tests "[service_snapshot]"
```

Expected: all `[service_snapshot]` tests pass.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core
git commit -m "feat(psb_service_core): add service snapshots"
```

## Task 4: Read-Only Runtime Core

**Files:**
- Create: `tools/psb_service_core/board_runtime.h`
- Create: `tools/psb_service_core/board_runtime.cpp`
- Create: `tools/psb_service_core/service_runtime.h`
- Create: `tools/psb_service_core/service_runtime.cpp`
- Create: `tools/psb_service_core/tests/test_service_runtime.cpp`
- Modify: `tools/psb_service_core/CMakeLists.txt`
- Modify: `tools/psb_service_core/tests/CMakeLists.txt`

- [ ] **Step 1: Write failing runtime tests for missing/malformed topology**

Create `tools/psb_service_core/tests/test_service_runtime.cpp`:

```cpp
#include "service_runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
}

TEST_CASE("ServiceRuntime - missing topology starts with empty topology and warning event", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_missing_topology.toml");
    std::filesystem::remove(cfg.topologyPath);

    auto runtime = psb::svc::ServiceRuntime::create(cfg);

    REQUIRE(runtime.has_value());
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topology.boards.empty());
    CHECK(snapshot.boards.empty());
    auto replay = (*runtime)->events().replayAfter(0);
    REQUIRE(replay.status == psb::svc::EventReplayStatus::Ok);
    REQUIRE_FALSE(replay.events.empty());
    CHECK(replay.events.back().kind == psb::svc::ServiceEventKind::TopologyLoaded);
}

TEST_CASE("ServiceRuntime - malformed topology is startup config error", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_bad_topology.toml");
    std::ofstream(cfg.topologyPath) << "[[bus]\n";

    auto runtime = psb::svc::ServiceRuntime::create(cfg);

    CHECK_FALSE(runtime.has_value());
}

TEST_CASE("ServiceRuntime - valid topology creates offline board snapshots before connect", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_topology.toml");

    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench-hvb");
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtime = psb::svc::ServiceRuntime::create(cfg);

    REQUIRE(runtime.has_value());
    auto snapshot = (*runtime)->snapshot();
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].boardId == "bench-hvb");
    CHECK(snapshot.boards[0].state == psb::svc::BoardConnectionState::Offline);
}
```

- [ ] **Step 2: Wire runtime sources/tests and verify failure**

Add `board_runtime.cpp` and `service_runtime.cpp` to `psb_service_core`.
Add `test_service_runtime.cpp` to `psb_service_core_tests`.

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
```

Expected: compile failure because `service_runtime.h` does not exist.

- [ ] **Step 3: Implement runtime create/snapshot without board I/O**

Create `tools/psb_service_core/board_runtime.h`:

```cpp
#pragma once

#include "service_snapshot.h"

#include <mutex>
#include <string>

namespace psb::svc {

class BoardRuntime {
public:
    explicit BoardRuntime(TopologyBoardSnapshot topology);

    const std::string& boardId() const;
    BoardSnapshot snapshot() const;
    void markConnecting();
    void markOffline(std::string error);

private:
    mutable std::mutex m_mutex;
    BoardSnapshot m_snapshot;
};

} // namespace psb::svc
```

Create `tools/psb_service_core/board_runtime.cpp`:

```cpp
#include "board_runtime.h"

#include <utility>

namespace psb::svc {

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology) {
    m_snapshot.boardId = topology.boardId;
    m_snapshot.port = topology.port;
    m_snapshot.baudRate = topology.baudRate;
    m_snapshot.slaveId = topology.slaveId;
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

const std::string& BoardRuntime::boardId() const {
    return m_snapshot.boardId;
}

BoardSnapshot BoardRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void BoardRuntime::markConnecting() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Connecting;
    m_snapshot.lastError.clear();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::markOffline(std::string error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.lastError = std::move(error);
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

} // namespace psb::svc
```

Create `tools/psb_service_core/service_runtime.h`:

```cpp
#pragma once

#include "board_runtime.h"
#include "service_config.h"
#include "service_event.h"
#include "service_snapshot.h"

#include <memory>
#include <optional>
#include <vector>

namespace psb::svc {

class ServiceRuntime {
public:
    static std::optional<std::unique_ptr<ServiceRuntime>> create(const ServiceConfig& config);

    ServiceSnapshot snapshot() const;
    EventRing& events();
    const EventRing& events() const;

private:
    explicit ServiceRuntime(ServiceConfig config);

    ServiceConfig m_config;
    std::chrono::system_clock::time_point m_startedAt;
    uint64_t m_topologyRevision = 1;
    TopologySnapshot m_topology;
    std::vector<std::unique_ptr<BoardRuntime>> m_boards;
    EventRing m_events;
};

} // namespace psb::svc
```

Create `tools/psb_service_core/service_runtime.cpp`:

```cpp
#include "service_runtime.h"

#include <filesystem>

namespace psb::svc {

ServiceRuntime::ServiceRuntime(ServiceConfig config)
    : m_config(std::move(config)),
      m_startedAt(std::chrono::system_clock::now()),
      m_events(m_config.eventRingCapacity) {}

std::optional<std::unique_ptr<ServiceRuntime>> ServiceRuntime::create(const ServiceConfig& config) {
    auto runtime = std::unique_ptr<ServiceRuntime>(new ServiceRuntime(config));
    TopologyConfig topology;

    if (std::filesystem::exists(config.topologyPath)) {
        auto loaded = TopologyConfig::load(config.topologyPath);
        if (!loaded.has_value()) {
            return std::nullopt;
        }
        topology = *loaded;
    }

    runtime->m_topology = makeTopologySnapshot(topology, runtime->m_topologyRevision);
    for (const auto& board : runtime->m_topology.boards) {
        runtime->m_boards.push_back(std::make_unique<BoardRuntime>(board));
    }

    runtime->m_events.append(ServiceEventKind::ServiceStarted, "psb-svc", "service started");
    runtime->m_events.append(ServiceEventKind::TopologyLoaded,
                             config.topologyPath,
                             std::to_string(runtime->m_topology.boards.size()) + " board(s)");
    return runtime;
}

ServiceSnapshot ServiceRuntime::snapshot() const {
    ServiceSnapshot out;
    out.startedAt = m_startedAt;
    out.configPath = m_config.configPath;
    out.topologyPath = m_config.topologyPath;
    out.topologyRevision = m_topologyRevision;
    out.eventSequence = m_events.latestSequence();
    out.oldestEventSequence = m_events.oldestSequence();
    out.eventRingCapacity = m_events.capacity();
    out.topology = m_topology;
    for (const auto& board : m_boards) {
        out.boards.push_back(board->snapshot());
    }
    return out;
}

EventRing& ServiceRuntime::events() {
    return m_events;
}

const EventRing& ServiceRuntime::events() const {
    return m_events;
}

} // namespace psb::svc
```

- [ ] **Step 4: Verify runtime tests pass**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
./tools/build-service/psb_service_core/tests/psb_service_core_tests "[service_runtime]"
```

Expected: all `[service_runtime]` tests pass.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core
git commit -m "feat(psb_service_core): add read-only service runtime"
```

## Task 5: gRPC Build and Proto

**Files:**
- Create: `tools/psb_service_grpc/CMakeLists.txt`
- Create: `tools/psb_service_grpc/proto/psb_service.proto`
- Create: `tools/psb_service_grpc/grpc_mapping.h`
- Create: `tools/psb_service_grpc/grpc_mapping.cpp`
- Modify: `tools/CMakeLists.txt`

- [ ] **Step 1: Add gRPC dependency gate**

Modify `tools/CMakeLists.txt` near other options:

```cmake
option(BUILD_SERVICE "Build psb-svc headless service and psbctl" OFF)
```

Move any earlier duplicate `BUILD_SERVICE` option to this top options block.

Add after the Qt block:

```cmake
if(BUILD_SERVICE)
    find_package(Protobuf REQUIRED)
    find_package(gRPC REQUIRED)
endif()
```

Add after `add_subdirectory(psb_service_core)`:

```cmake
if(BUILD_SERVICE)
    add_subdirectory(psb_service_grpc)
endif()
```

- [ ] **Step 2: Add proto**

Create `tools/psb_service_grpc/proto/psb_service.proto`:

```protobuf
syntax = "proto3";

package psb.service.v1;

service PsbService {
  rpc Health(HealthRequest) returns (HealthResponse);
  rpc GetTopology(GetTopologyRequest) returns (TopologySnapshot);
  rpc GetSnapshot(GetSnapshotRequest) returns (ServiceSnapshot);
  rpc GetBoard(GetBoardRequest) returns (BoardSnapshot);
  rpc GetGroup(GetGroupRequest) returns (GroupSnapshot);
  rpc SubscribeEvents(SubscribeEventsRequest) returns (stream ServiceEvent);
}

message HealthRequest {}
message GetTopologyRequest {}
message GetSnapshotRequest {}
message GetBoardRequest { string board_id = 1; }
message GetGroupRequest { string group_id = 1; }
message SubscribeEventsRequest { uint64 after_sequence = 1; }

message HealthResponse {
  string status = 1;
  uint64 event_sequence = 2;
  uint64 topology_revision = 3;
  uint32 board_count = 4;
  uint32 online_board_count = 5;
}

message TopologySnapshot {
  uint64 revision = 1;
  repeated TopologyBoard boards = 2;
  repeated TopologyGroup groups = 3;
}

message TopologyBoard {
  string bus_name = 1;
  string board_id = 2;
  string port = 3;
  int32 baud_rate = 4;
  int32 slave_id = 5;
  repeated string channel_names = 6;
}

message TopologyGroup {
  string group_id = 1;
  repeated TopologyGroupChannel channels = 2;
}

message TopologyGroupChannel {
  string group_channel_id = 1;
  string alias = 2;
  string board_id = 3;
  int32 channel_index = 4;
}

enum BoardConnectionState {
  BOARD_CONNECTION_STATE_UNSPECIFIED = 0;
  BOARD_CONNECTION_STATE_OFFLINE = 1;
  BOARD_CONNECTION_STATE_CONNECTING = 2;
  BOARD_CONNECTION_STATE_ONLINE = 3;
}

message BoardSnapshot {
  string board_id = 1;
  string port = 2;
  int32 baud_rate = 3;
  int32 slave_id = 4;
  BoardConnectionState state = 5;
  string last_error = 6;
  int32 protocol_major = 7;
  int32 protocol_minor = 8;
  int32 variant_id = 9;
  int32 hw_revision = 10;
  uint32 firmware_version = 11;
  repeated ChannelSnapshot channels = 12;
}

message ChannelSnapshot {
  string board_id = 1;
  int32 channel_index = 2;
  string name = 3;
  uint32 capability_flags = 4;
  bool online = 5;
  int32 measured_voltage_raw = 6;
  int32 measured_current_raw = 7;
  int32 target_voltage_raw = 8;
  uint32 status_flags = 9;
}

message GroupSnapshot {
  string group_id = 1;
  repeated GroupChannelSnapshot channels = 2;
}

message GroupChannelSnapshot {
  string group_channel_id = 1;
  string alias = 2;
  string board_id = 3;
  int32 channel_index = 4;
  bool backing_online = 5;
  ChannelSnapshot projected_channel = 6;
}

message ServiceSnapshot {
  string config_path = 1;
  string topology_path = 2;
  uint64 topology_revision = 3;
  uint64 event_sequence = 4;
  uint64 oldest_event_sequence = 5;
  uint64 event_ring_capacity = 6;
  TopologySnapshot topology = 7;
  repeated BoardSnapshot boards = 8;
  repeated GroupSnapshot groups = 9;
}

enum ServiceEventKind {
  SERVICE_EVENT_KIND_UNSPECIFIED = 0;
  SERVICE_EVENT_KIND_SERVICE_STARTED = 1;
  SERVICE_EVENT_KIND_SERVICE_STOPPING = 2;
  SERVICE_EVENT_KIND_TOPOLOGY_LOADED = 3;
  SERVICE_EVENT_KIND_BOARD_CONNECTING = 4;
  SERVICE_EVENT_KIND_BOARD_ONLINE = 5;
  SERVICE_EVENT_KIND_BOARD_OFFLINE = 6;
  SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED = 7;
  SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED = 8;
  SERVICE_EVENT_KIND_MESSAGE_RECORD = 9;
}

message ServiceEvent {
  uint64 sequence = 1;
  ServiceEventKind kind = 2;
  string source = 3;
  string text = 4;
}
```

- [ ] **Step 3: Add generated-code CMake**

Create `tools/psb_service_grpc/CMakeLists.txt`:

```cmake
set(PSB_SERVICE_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/proto/psb_service.proto")
set(PSB_SERVICE_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${PSB_SERVICE_PROTO_GEN_DIR}")

add_custom_command(
    OUTPUT
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.h"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
        "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.h"
    COMMAND protobuf::protoc
    ARGS
        --grpc_out "${PSB_SERVICE_PROTO_GEN_DIR}"
        --cpp_out "${PSB_SERVICE_PROTO_GEN_DIR}"
        -I "${CMAKE_CURRENT_SOURCE_DIR}/proto"
        --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
        "${PSB_SERVICE_PROTO}"
    DEPENDS "${PSB_SERVICE_PROTO}"
)

add_library(psb_service_grpc STATIC
    grpc_mapping.cpp
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
)

target_include_directories(psb_service_grpc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${PSB_SERVICE_PROTO_GEN_DIR}
)

target_link_libraries(psb_service_grpc
    PUBLIC psb_service_core
    PUBLIC gRPC::grpc++
    PUBLIC protobuf::libprotobuf
)

target_compile_features(psb_service_grpc PUBLIC cxx_std_17)
target_compile_options(psb_service_grpc PRIVATE -Wall -Wextra)
```

- [ ] **Step 4: Add minimal mapping declarations**

Create `tools/psb_service_grpc/grpc_mapping.h`:

```cpp
#pragma once

#include "psb_service.pb.h"
#include "service_event.h"
#include "service_snapshot.h"

namespace psb::svc::grpcmap {

psb::service::v1::ServiceEventKind toProto(ServiceEventKind kind);
psb::service::v1::BoardConnectionState toProto(BoardConnectionState state);
psb::service::v1::TopologySnapshot toProto(const TopologySnapshot& snapshot);
psb::service::v1::ChannelSnapshot toProto(const ChannelSnapshot& snapshot);
psb::service::v1::BoardSnapshot toProto(const BoardSnapshot& snapshot);
psb::service::v1::GroupSnapshot toProto(const TopologyGroupSnapshot& snapshot,
                                        const ServiceSnapshot& serviceSnapshot);
psb::service::v1::ServiceSnapshot toProto(const ServiceSnapshot& snapshot);
psb::service::v1::ServiceEvent toProto(const ServiceEvent& event);

} // namespace psb::svc::grpcmap
```

Create `tools/psb_service_grpc/grpc_mapping.cpp` with the minimal implementation:

```cpp
#include "grpc_mapping.h"

namespace psb::svc::grpcmap {

psb::service::v1::ServiceEventKind toProto(ServiceEventKind kind) {
    switch (kind) {
        case ServiceEventKind::ServiceStarted: return psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STARTED;
        case ServiceEventKind::ServiceStopping: return psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STOPPING;
        case ServiceEventKind::TopologyLoaded: return psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED;
        case ServiceEventKind::BoardConnecting: return psb::service::v1::SERVICE_EVENT_KIND_BOARD_CONNECTING;
        case ServiceEventKind::BoardOnline: return psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE;
        case ServiceEventKind::BoardOffline: return psb::service::v1::SERVICE_EVENT_KIND_BOARD_OFFLINE;
        case ServiceEventKind::BoardSnapshotUpdated: return psb::service::v1::SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED;
        case ServiceEventKind::GroupSnapshotUpdated: return psb::service::v1::SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED;
        case ServiceEventKind::MessageRecord: return psb::service::v1::SERVICE_EVENT_KIND_MESSAGE_RECORD;
    }
    return psb::service::v1::SERVICE_EVENT_KIND_UNSPECIFIED;
}

psb::service::v1::BoardConnectionState toProto(BoardConnectionState state) {
    switch (state) {
        case BoardConnectionState::Offline: return psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE;
        case BoardConnectionState::Connecting: return psb::service::v1::BOARD_CONNECTION_STATE_CONNECTING;
        case BoardConnectionState::Online: return psb::service::v1::BOARD_CONNECTION_STATE_ONLINE;
    }
    return psb::service::v1::BOARD_CONNECTION_STATE_UNSPECIFIED;
}

psb::service::v1::TopologySnapshot toProto(const TopologySnapshot& snapshot) {
    psb::service::v1::TopologySnapshot out;
    out.set_revision(snapshot.revision);
    for (const auto& board : snapshot.boards) {
        auto* b = out.add_boards();
        b->set_bus_name(board.busName);
        b->set_board_id(board.boardId);
        b->set_port(board.port);
        b->set_baud_rate(board.baudRate);
        b->set_slave_id(board.slaveId);
        for (const auto& name : board.channelNames) b->add_channel_names(name);
    }
    for (const auto& group : snapshot.groups) {
        auto* g = out.add_groups();
        g->set_group_id(group.groupId);
        for (const auto& channel : group.channels) {
            auto* c = g->add_channels();
            c->set_group_channel_id(channel.groupChannelId);
            c->set_alias(channel.alias);
            c->set_board_id(channel.boardId);
            c->set_channel_index(channel.channelIndex);
        }
    }
    return out;
}

psb::service::v1::ChannelSnapshot toProto(const ChannelSnapshot& snapshot) {
    psb::service::v1::ChannelSnapshot out;
    out.set_board_id(snapshot.boardId);
    out.set_channel_index(snapshot.channelIndex);
    out.set_name(snapshot.name);
    out.set_capability_flags(snapshot.capabilityFlags);
    out.set_online(snapshot.online);
    out.set_measured_voltage_raw(snapshot.live.voltageRaw);
    out.set_measured_current_raw(snapshot.live.currentRaw);
    out.set_target_voltage_raw(snapshot.live.operationalTargetVoltageRaw);
    out.set_status_flags(snapshot.live.status);
    return out;
}

psb::service::v1::BoardSnapshot toProto(const BoardSnapshot& snapshot) {
    psb::service::v1::BoardSnapshot out;
    out.set_board_id(snapshot.boardId);
    out.set_port(snapshot.port);
    out.set_baud_rate(snapshot.baudRate);
    out.set_slave_id(snapshot.slaveId);
    out.set_state(toProto(snapshot.state));
    out.set_last_error(snapshot.lastError);
    out.set_protocol_major(snapshot.systemInfo.protoMajor);
    out.set_protocol_minor(snapshot.systemInfo.protoMinor);
    out.set_variant_id(snapshot.systemInfo.variantId);
    out.set_hw_revision(snapshot.systemInfo.boardHwRevision);
    out.set_firmware_version(snapshot.systemInfo.fwVersion);
    for (const auto& channel : snapshot.channels) {
        *out.add_channels() = toProto(channel);
    }
    return out;
}

psb::service::v1::GroupSnapshot toProto(const TopologyGroupSnapshot& snapshot,
                                        const ServiceSnapshot& serviceSnapshot) {
    psb::service::v1::GroupSnapshot out;
    out.set_group_id(snapshot.groupId);
    for (const auto& channel : snapshot.channels) {
        auto* c = out.add_channels();
        c->set_group_channel_id(channel.groupChannelId);
        c->set_alias(channel.alias);
        c->set_board_id(channel.boardId);
        c->set_channel_index(channel.channelIndex);
        for (const auto& board : serviceSnapshot.boards) {
            if (board.boardId != channel.boardId) continue;
            for (const auto& candidate : board.channels) {
                if (candidate.channelIndex == channel.channelIndex) {
                    c->set_backing_online(candidate.online);
                    *c->mutable_projected_channel() = toProto(candidate);
                }
            }
        }
    }
    return out;
}

psb::service::v1::ServiceSnapshot toProto(const ServiceSnapshot& snapshot) {
    psb::service::v1::ServiceSnapshot out;
    out.set_config_path(snapshot.configPath);
    out.set_topology_path(snapshot.topologyPath);
    out.set_topology_revision(snapshot.topologyRevision);
    out.set_event_sequence(snapshot.eventSequence);
    out.set_oldest_event_sequence(snapshot.oldestEventSequence);
    out.set_event_ring_capacity(snapshot.eventRingCapacity);
    *out.mutable_topology() = toProto(snapshot.topology);
    for (const auto& board : snapshot.boards) {
        *out.add_boards() = toProto(board);
    }
    for (const auto& group : snapshot.topology.groups) {
        *out.add_groups() = toProto(group, snapshot);
    }
    return out;
}

psb::service::v1::ServiceEvent toProto(const ServiceEvent& event) {
    psb::service::v1::ServiceEvent out;
    out.set_sequence(event.sequence);
    out.set_kind(toProto(event.kind));
    out.set_source(event.source);
    out.set_text(event.text);
    return out;
}

} // namespace psb::svc::grpcmap
```

- [ ] **Step 5: Verify gRPC dependency/build**

Run:

```bash
cmake -S tools -B tools/build-service -G Ninja -DBUILD_SERVICE=ON
cmake --build tools/build-service --target psb_service_grpc -j
```

Expected: target builds if protobuf/gRPC development packages are installed. If CMake cannot find gRPC/protobuf, stop and record the missing package error in the final response; do not replace gRPC with another transport in this plan.

- [ ] **Step 6: Commit**

```bash
git add tools/CMakeLists.txt tools/psb_service_grpc
git commit -m "feat(psb_service_grpc): add read-only service proto"
```

## Task 6: gRPC Server Adapter

**Files:**
- Create: `tools/psb_service_grpc/grpc_server.h`
- Create: `tools/psb_service_grpc/grpc_server.cpp`
- Modify: `tools/psb_service_grpc/CMakeLists.txt`

- [ ] **Step 1: Add server source to CMake**

Modify `tools/psb_service_grpc/CMakeLists.txt`:

```cmake
add_library(psb_service_grpc STATIC
    grpc_mapping.cpp
    grpc_server.cpp
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.pb.cc"
    "${PSB_SERVICE_PROTO_GEN_DIR}/psb_service.grpc.pb.cc"
)
```

- [ ] **Step 2: Implement read-only service implementation**

Create `tools/psb_service_grpc/grpc_server.h`:

```cpp
#pragma once

#include "service_runtime.h"

#include <memory>
#include <string>

namespace psb::svc {

class GrpcServer {
public:
    GrpcServer(ServiceRuntime& runtime, std::string socketPath);
    ~GrpcServer();

    bool start();
    void wait();
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace psb::svc
```

Create `tools/psb_service_grpc/grpc_server.cpp`:

```cpp
#include "grpc_server.h"

#include "grpc_mapping.h"
#include "psb_service.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <utility>

namespace psb::svc {

namespace {

class PsbServiceImpl final : public psb::service::v1::PsbService::Service {
public:
    explicit PsbServiceImpl(ServiceRuntime& runtime) : m_runtime(runtime) {}

    grpc::Status Health(grpc::ServerContext*,
                        const psb::service::v1::HealthRequest*,
                        psb::service::v1::HealthResponse* response) override {
        auto snapshot = m_runtime.snapshot();
        uint32_t online = 0;
        for (const auto& board : snapshot.boards) {
            if (board.state == BoardConnectionState::Online) ++online;
        }
        response->set_status("ok");
        response->set_event_sequence(snapshot.eventSequence);
        response->set_topology_revision(snapshot.topologyRevision);
        response->set_board_count(static_cast<uint32_t>(snapshot.boards.size()));
        response->set_online_board_count(online);
        return grpc::Status::OK;
    }

    grpc::Status GetTopology(grpc::ServerContext*,
                             const psb::service::v1::GetTopologyRequest*,
                             psb::service::v1::TopologySnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot().topology);
        return grpc::Status::OK;
    }

    grpc::Status GetSnapshot(grpc::ServerContext*,
                             const psb::service::v1::GetSnapshotRequest*,
                             psb::service::v1::ServiceSnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot());
        return grpc::Status::OK;
    }

    grpc::Status GetBoard(grpc::ServerContext*,
                          const psb::service::v1::GetBoardRequest* request,
                          psb::service::v1::BoardSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& board : snapshot.boards) {
            if (board.boardId == request->board_id()) {
                *response = grpcmap::toProto(board);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "board not found");
    }

    grpc::Status GetGroup(grpc::ServerContext*,
                          const psb::service::v1::GetGroupRequest* request,
                          psb::service::v1::GroupSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& group : snapshot.topology.groups) {
            if (group.groupId == request->group_id()) {
                *response = grpcmap::toProto(group, snapshot);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "group not found");
    }

    grpc::Status SubscribeEvents(grpc::ServerContext* context,
                                 const psb::service::v1::SubscribeEventsRequest* request,
                                 grpc::ServerWriter<psb::service::v1::ServiceEvent>* writer) override {
        auto replay = m_runtime.events().replayAfter(request->after_sequence());
        if (replay.status == EventReplayStatus::OutOfRange) {
            return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
        }
        uint64_t last = request->after_sequence();
        for (const auto& event : replay.events) {
            writer->Write(grpcmap::toProto(event));
            last = event.sequence;
        }
        while (!context->IsCancelled()) {
            auto newer = m_runtime.events().replayAfter(last);
            for (const auto& event : newer.events) {
                writer->Write(grpcmap::toProto(event));
                last = event.sequence;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        return grpc::Status::OK;
    }

private:
    ServiceRuntime& m_runtime;
};

} // namespace

struct GrpcServer::Impl {
    ServiceRuntime& runtime;
    std::string socketPath;
    PsbServiceImpl service;
    std::unique_ptr<grpc::Server> server;

    Impl(ServiceRuntime& runtime_, std::string socketPath_)
        : runtime(runtime_), socketPath(std::move(socketPath_)), service(runtime) {}
};

GrpcServer::GrpcServer(ServiceRuntime& runtime, std::string socketPath)
    : m_impl(std::make_unique<Impl>(runtime, std::move(socketPath))) {}

GrpcServer::~GrpcServer() = default;

bool GrpcServer::start() {
    std::filesystem::remove(m_impl->socketPath);
    grpc::ServerBuilder builder;
    builder.AddListeningPort("unix:" + m_impl->socketPath, grpc::InsecureServerCredentials());
    builder.RegisterService(&m_impl->service);
    m_impl->server = builder.BuildAndStart();
    return m_impl->server != nullptr;
}

void GrpcServer::wait() {
    if (m_impl->server) {
        m_impl->server->Wait();
    }
}

void GrpcServer::stop() {
    if (m_impl->server) {
        m_impl->server->Shutdown();
    }
}

} // namespace psb::svc
```

- [ ] **Step 3: Build server adapter**

Run:

```bash
cmake --build tools/build-service --target psb_service_grpc -j
```

Expected: build succeeds.

- [ ] **Step 4: Commit**

```bash
git add tools/psb_service_grpc
git commit -m "feat(psb_service_grpc): add unix socket server"
```

## Task 7: Daemon Executable

**Files:**
- Create: `tools/psb_svc/CMakeLists.txt`
- Create: `tools/psb_svc/main.cpp`
- Create: `tools/psb_svc/psb-svc.example.toml`
- Create: `tools/psb_svc/topology.example.toml`
- Modify: `tools/CMakeLists.txt`

- [ ] **Step 1: Add executable CMake**

Create `tools/psb_svc/CMakeLists.txt`:

```cmake
add_executable(psb-svc
    main.cpp
)

tool_version(psb-svc)

target_link_libraries(psb-svc PRIVATE
    psb_service_core
    psb_service_grpc
    CLI11::CLI11
)

target_compile_features(psb-svc PRIVATE cxx_std_17)
target_compile_options(psb-svc PRIVATE -Wall -Wextra)

set_target_properties(psb-svc PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
```

Modify `tools/CMakeLists.txt` inside `if(BUILD_SERVICE)` after `add_subdirectory(psb_service_grpc)`:

```cmake
add_subdirectory(psb_svc)
```

- [ ] **Step 2: Add daemon entrypoint**

Create `tools/psb_svc/main.cpp`:

```cpp
#include "grpc_server.h"
#include "service_config.h"
#include "service_runtime.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <csignal>
#include <iostream>
#include <memory>
#include <string>

namespace {
psb::svc::GrpcServer* g_server = nullptr;

void handleSignal(int) {
    if (g_server) {
        g_server->stop();
    }
}
}

int main(int argc, char** argv) {
    CLI::App app{"psb-svc headless board service"};
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyOverride;
    std::string socketOverride;

    app.add_option("--config", configPath, "Service config TOML path");
    app.add_option("--topology", topologyOverride, "Override topology TOML path");
    app.add_option("--socket", socketOverride, "Override Unix socket path");
    app.set_version_flag("--version", std::string("psb-svc ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    auto cfg = psb::svc::ServiceConfig::load(configPath);
    if (!cfg.has_value()) {
        std::cerr << "Error: failed to parse service config: " << configPath << "\n";
        return 2;
    }
    if (!topologyOverride.empty()) cfg->topologyPath = topologyOverride;
    if (!socketOverride.empty()) cfg->socketPath = socketOverride;

    auto runtime = psb::svc::ServiceRuntime::create(*cfg);
    if (!runtime.has_value()) {
        std::cerr << "Error: failed to load topology: " << cfg->topologyPath << "\n";
        return 2;
    }

    psb::svc::GrpcServer server(**runtime, cfg->socketPath);
    g_server = &server;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to listen on " << cfg->socketPath << "\n";
        return 1;
    }

    std::cout << "psb-svc " << TOOL_VERSION_STRING << " listening on " << cfg->socketPath << "\n";
    server.wait();
    std::cout << "psb-svc stopping\n";
    return 0;
}
```

- [ ] **Step 3: Add example configs**

Create `tools/psb_svc/psb-svc.example.toml`:

```toml
topology_path = "/etc/psb/topology.toml"
socket_path = "/run/psb/psb-svc.sock"
poll_interval_ms = 1000
connect_timeout_ms = 3000
event_ring_capacity = 500
```

Create `tools/psb_svc/topology.example.toml`:

```toml
[[bus]]
name = "bench"
port = "/dev/ttyACM2"
baud_rate = 115200

[[bus.board]]
nickname = "board1"
slave_id = 1
```

- [ ] **Step 4: Build daemon**

Run:

```bash
cmake --build tools/build-service --target psb-svc -j
./tools/bin/psb-svc --version
```

Expected: build succeeds and version command prints `psb-svc ...`.

- [ ] **Step 5: Commit**

```bash
git add tools/CMakeLists.txt tools/psb_svc
git commit -m "feat(psb-svc): add read-only daemon"
```

## Task 8: psbctl Client

**Files:**
- Create: `tools/psb_service_grpc/grpc_client.h`
- Create: `tools/psb_service_grpc/grpc_client.cpp`
- Create: `tools/psbctl/CMakeLists.txt`
- Create: `tools/psbctl/main.cpp`
- Modify: `tools/psb_service_grpc/CMakeLists.txt`
- Modify: `tools/CMakeLists.txt`

- [ ] **Step 1: Add client wrapper**

Create `tools/psb_service_grpc/grpc_client.h`:

```cpp
#pragma once

#include "psb_service.grpc.pb.h"

#include <memory>
#include <string>

namespace psb::svc {

class GrpcClient {
public:
    explicit GrpcClient(const std::string& socketPath);

    psb::service::v1::HealthResponse health();
    psb::service::v1::TopologySnapshot topology();
    psb::service::v1::ServiceSnapshot snapshot();
    int watch(uint64_t afterSequence);

private:
    std::unique_ptr<psb::service::v1::PsbService::Stub> m_stub;
};

} // namespace psb::svc
```

Create `tools/psb_service_grpc/grpc_client.cpp`:

```cpp
#include "grpc_client.h"

#include <grpcpp/grpcpp.h>

#include <iostream>
#include <stdexcept>

namespace psb::svc {

GrpcClient::GrpcClient(const std::string& socketPath) {
    auto channel = grpc::CreateChannel("unix:" + socketPath, grpc::InsecureChannelCredentials());
    m_stub = psb::service::v1::PsbService::NewStub(channel);
}

psb::service::v1::HealthResponse GrpcClient::health() {
    grpc::ClientContext ctx;
    psb::service::v1::HealthRequest req;
    psb::service::v1::HealthResponse resp;
    auto status = m_stub->Health(&ctx, req, &resp);
    if (!status.ok()) throw std::runtime_error(status.error_message());
    return resp;
}

psb::service::v1::TopologySnapshot GrpcClient::topology() {
    grpc::ClientContext ctx;
    psb::service::v1::GetTopologyRequest req;
    psb::service::v1::TopologySnapshot resp;
    auto status = m_stub->GetTopology(&ctx, req, &resp);
    if (!status.ok()) throw std::runtime_error(status.error_message());
    return resp;
}

psb::service::v1::ServiceSnapshot GrpcClient::snapshot() {
    grpc::ClientContext ctx;
    psb::service::v1::GetSnapshotRequest req;
    psb::service::v1::ServiceSnapshot resp;
    auto status = m_stub->GetSnapshot(&ctx, req, &resp);
    if (!status.ok()) throw std::runtime_error(status.error_message());
    return resp;
}

int GrpcClient::watch(uint64_t afterSequence) {
    grpc::ClientContext ctx;
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = m_stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        std::cout << event.sequence() << " " << event.source() << " " << event.text() << "\n";
    }
    auto status = reader->Finish();
    return status.ok() ? 0 : 1;
}

} // namespace psb::svc
```

Add `grpc_client.cpp` to `psb_service_grpc` sources.

- [ ] **Step 2: Add psbctl executable**

Create `tools/psbctl/CMakeLists.txt`:

```cmake
add_executable(psbctl
    main.cpp
)

tool_version(psbctl)

target_link_libraries(psbctl PRIVATE
    psb_service_grpc
    CLI11::CLI11
)

target_compile_features(psbctl PRIVATE cxx_std_17)
target_compile_options(psbctl PRIVATE -Wall -Wextra)

set_target_properties(psbctl PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
```

Modify `tools/CMakeLists.txt` inside `if(BUILD_SERVICE)`:

```cmake
add_subdirectory(psbctl)
```

- [ ] **Step 3: Implement psbctl commands**

Create `tools/psbctl/main.cpp`:

```cpp
#include "grpc_client.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    CLI::App app{"psb-svc client"};
    std::string socketPath = "/run/psb/psb-svc.sock";
    uint64_t after = 0;

    app.add_option("--socket", socketPath, "psb-svc Unix socket path");
    app.set_version_flag("--version", std::string("psbctl ") + TOOL_VERSION_STRING);

    auto* health = app.add_subcommand("health", "Show daemon health");
    auto* topology = app.add_subcommand("topology", "Show topology");
    auto* status = app.add_subcommand("status", "Show service snapshot");
    auto* watch = app.add_subcommand("watch", "Watch service events");
    watch->add_option("--after", after, "Replay events after sequence");
    app.require_subcommand(1);

    CLI11_PARSE(app, argc, argv);

    try {
        psb::svc::GrpcClient client(socketPath);
        if (*health) {
            auto h = client.health();
            std::cout << "status: " << h.status() << "\n";
            std::cout << "boards: " << h.online_board_count() << "/" << h.board_count() << " online\n";
            std::cout << "topology_revision: " << h.topology_revision() << "\n";
            std::cout << "event_sequence: " << h.event_sequence() << "\n";
            return 0;
        }
        if (*topology) {
            auto t = client.topology();
            std::cout << "topology revision " << t.revision() << "\n";
            for (const auto& b : t.boards()) {
                std::cout << "board " << b.board_id() << " " << b.port()
                          << " slave=" << b.slave_id() << "\n";
            }
            for (const auto& g : t.groups()) {
                std::cout << "group " << g.group_id() << "\n";
            }
            return 0;
        }
        if (*status) {
            auto s = client.snapshot();
            std::cout << "event_sequence: " << s.event_sequence() << "\n";
            for (const auto& b : s.boards()) {
                std::cout << "board " << b.board_id() << " state=" << b.state()
                          << " error='" << b.last_error() << "'\n";
            }
            return 0;
        }
        if (*watch) {
            return client.watch(after);
        }
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "psbctl: " << e.what() << "\n";
        return 1;
    }
}
```

- [ ] **Step 4: Build client**

Run:

```bash
cmake --build tools/build-service --target psbctl -j
./tools/bin/psbctl --version
```

Expected: build succeeds and version command prints `psbctl ...`.

- [ ] **Step 5: Manual smoke with temporary socket**

Create a temporary topology:

```bash
cat >/tmp/psb-svc-topology.toml <<'EOF'
[[bus]]
name = "bench"
port = "/dev/does-not-exist"
baud_rate = 115200

[[bus.board]]
nickname = "board1"
slave_id = 1
EOF
```

Run daemon in one terminal:

```bash
tools/bin/psb-svc --topology /tmp/psb-svc-topology.toml --socket /tmp/psb-svc.sock
```

Run client in another terminal:

```bash
tools/bin/psbctl --socket /tmp/psb-svc.sock health
tools/bin/psbctl --socket /tmp/psb-svc.sock topology
tools/bin/psbctl --socket /tmp/psb-svc.sock status
```

Expected:
- `health` reports `status: ok`, `boards: 0/1 online`
- `topology` lists `board1`
- `status` lists `board1 state=1` or equivalent offline enum value

- [ ] **Step 6: Commit**

```bash
git add tools/CMakeLists.txt tools/psb_service_grpc tools/psbctl
git commit -m "feat(psbctl): add read-only service client"
```

## Task 9: Runtime Auto-Connect and Poll Loop

**Files:**
- Modify: `tools/psb_service_core/board_runtime.h`
- Modify: `tools/psb_service_core/board_runtime.cpp`
- Modify: `tools/psb_service_core/service_runtime.h`
- Modify: `tools/psb_service_core/service_runtime.cpp`
- Modify: `tools/psb_service_core/tests/test_service_runtime.cpp`

- [ ] **Step 1: Add test for connect failure becoming offline event**

Append to `tools/psb_service_core/tests/test_service_runtime.cpp`:

```cpp
TEST_CASE("ServiceRuntime - auto-connect failure marks board offline and emits event", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_offline_topology.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "missing-board");
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());
    (*runtime)->start();

    auto snapshot = (*runtime)->snapshot();
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].state == psb::svc::BoardConnectionState::Offline);
    CHECK_FALSE(snapshot.boards[0].lastError.empty());

    auto replay = (*runtime)->events().replayAfter(0);
    bool sawOffline = false;
    for (const auto& event : replay.events) {
        sawOffline = sawOffline || event.kind == psb::svc::ServiceEventKind::BoardOffline;
    }
    CHECK(sawOffline);
    (*runtime)->stop();
}
```

- [ ] **Step 2: Verify test fails**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests -j
```

Expected: compile failure because `ServiceRuntime::start()` and `stop()` do not exist.

- [ ] **Step 3: Add start/stop, connect attempt, and poll loop**

Modify `tools/psb_service_core/board_runtime.h` by adding the event sink type, lifecycle methods, and private runtime state to `BoardRuntime`:

```cpp
#include "service_event.h"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace psb {
class PsbModbusClient;
}

namespace psb::svc {

using BoardEventSink = std::function<void(ServiceEventKind, const std::string&, const std::string&)>;

bool connect(int timeoutMs);
void setEventSink(BoardEventSink sink);
void startPolling(int pollIntervalMs);
void pollOnce();
void stop();

// private:
std::unique_ptr<psb::PsbModbusClient> m_client;
std::thread m_pollThread;
std::atomic<bool> m_polling{false};
BoardEventSink m_eventSink;

} // namespace psb::svc
```

Modify `tools/psb_service_core/board_runtime.cpp` with a minimal real-client attempt:

```cpp
#include "psb_modbus_client.h"

#include <atomic>
#include <functional>
#include <thread>
```

Implement:

```cpp
void BoardRuntime::setEventSink(BoardEventSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_eventSink = std::move(sink);
}

bool BoardRuntime::connect(int timeoutMs) {
    markConnecting();
    auto client = std::make_unique<psb::PsbModbusClient>();
    if (!client->connect(m_snapshot.port, m_snapshot.baudRate, m_snapshot.slaveId, timeoutMs)) {
        const auto err = client->lastError();
        markOffline(err.empty() ? "connect failed" : err);
        return false;
    }
    auto info = client->readSystemInfo();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_client = std::move(client);
        m_snapshot.state = BoardConnectionState::Online;
        m_snapshot.lastError.clear();
        m_snapshot.systemInfo = info;
        m_snapshot.systemConfig = m_client->readSystemConfig();
        m_snapshot.channels.clear();
        for (int ch = 0; ch < info.supportedChannels; ++ch) {
            ChannelSnapshot channel;
            channel.boardId = m_snapshot.boardId;
            channel.channelIndex = ch;
            channel.name = "CH" + std::to_string(ch);
            channel.live = m_client->readChannelInfo(ch);
            channel.capabilityFlags = channel.live.chCapFlags;
            channel.config = m_client->readChannelConfig(ch, channel.capabilityFlags);
            channel.calibration = m_client->readChannelCalConfig(ch, channel.capabilityFlags);
            channel.online = true;
            channel.updatedAt = std::chrono::system_clock::now();
            m_snapshot.channels.push_back(channel);
        }
        m_snapshot.updatedAt = std::chrono::system_clock::now();
    }
    return true;
}

void BoardRuntime::startPolling(int pollIntervalMs) {
    if (pollIntervalMs < 100) pollIntervalMs = 100;
    m_polling = true;
    m_pollThread = std::thread([this, pollIntervalMs] {
        while (m_polling) {
            pollOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(pollIntervalMs));
        }
    });
}

void BoardRuntime::pollOnce() {
    BoardEventSink sink;
    std::string boardId;
    bool updated = false;
    bool wentOffline = false;
    std::string error;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_client || m_snapshot.state != BoardConnectionState::Online) {
            return;
        }
        boardId = m_snapshot.boardId;
        sink = m_eventSink;
        if (!m_client->readSystemStatus(m_snapshot.systemInfo, 300)) {
            m_snapshot.state = BoardConnectionState::Offline;
            m_snapshot.lastError = m_client->lastError();
            wentOffline = true;
            error = m_snapshot.lastError;
        } else {
            for (auto& channel : m_snapshot.channels) {
                if (m_client->readChannelStatus(channel.channelIndex, channel.capabilityFlags, channel.live, 300)) {
                    channel.online = true;
                    channel.updatedAt = std::chrono::system_clock::now();
                } else {
                    channel.online = false;
                }
            }
            m_snapshot.updatedAt = std::chrono::system_clock::now();
            updated = true;
        }
    }

    if (sink && wentOffline) {
        sink(ServiceEventKind::BoardOffline, boardId, error.empty() ? "poll failed" : error);
    } else if (sink && updated) {
        sink(ServiceEventKind::BoardSnapshotUpdated, boardId, "snapshot updated");
    }
}

void BoardRuntime::stop() {
    m_polling = false;
    if (m_pollThread.joinable()) {
        m_pollThread.join();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_client) {
        m_client->disconnect();
        m_client.reset();
    }
    m_snapshot.state = BoardConnectionState::Offline;
}
```

Modify `tools/psb_service_core/service_runtime.h`:

```cpp
void start();
void stop();
```

Modify `tools/psb_service_core/service_runtime.cpp`:

```cpp
void ServiceRuntime::start() {
    for (auto& board : m_boards) {
        board->setEventSink([this](ServiceEventKind kind, const std::string& source, const std::string& text) {
            m_events.append(kind, source, text);
        });
        m_events.append(ServiceEventKind::BoardConnecting, board->boardId(), "connecting");
        if (board->connect(m_config.connectTimeoutMs)) {
            m_events.append(ServiceEventKind::BoardOnline, board->boardId(), "online");
            board->startPolling(m_config.pollIntervalMs);
        } else {
            auto snap = board->snapshot();
            m_events.append(ServiceEventKind::BoardOffline, board->boardId(), snap.lastError);
        }
    }
}

void ServiceRuntime::stop() {
    for (auto& board : m_boards) {
        board->stop();
    }
    m_events.append(ServiceEventKind::ServiceStopping, "psb-svc", "service stopping");
}
```

In `tools/psb_svc/main.cpp`, call:

```cpp
(**runtime).start();
```

before starting the gRPC server, and:

```cpp
(**runtime).stop();
```

after `server.wait()`.

- [ ] **Step 4: Verify tests and daemon build**

Run:

```bash
cmake --build tools/build-service --target psb_service_core_tests psb-svc psbctl -j
./tools/build-service/psb_service_core/tests/psb_service_core_tests "[service_runtime]"
```

Expected: tests pass; daemon/client build.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core tools/psb_svc
git commit -m "feat(psb_service_core): auto-connect configured boards"
```

## Task 10: systemd and Deploy Package

**Files:**
- Create: `tools/psb_svc/psb-svc.service`
- Create: `tools/psb_svc/README.md`
- Create: `tools/deploy_psb_svc_linux.sh`

- [ ] **Step 1: Add systemd unit**

Create `tools/psb_svc/psb-svc.service`:

```ini
[Unit]
Description=PSB headless board service
After=network.target

[Service]
Type=simple
User=psb
Group=psb
RuntimeDirectory=psb
RuntimeDirectoryMode=0750
ExecStart=/usr/local/bin/psb-svc --config /etc/psb/psb-svc.toml
Restart=on-failure
RestartSec=2

[Install]
WantedBy=multi-user.target
```

- [ ] **Step 2: Add install README**

Create `tools/psb_svc/README.md`:

```markdown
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
```

- [ ] **Step 3: Add deploy script**

Create `tools/deploy_psb_svc_linux.sh`:

```bash
#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
TOOLS_DIR="$SCRIPT_DIR"
BUILD_DIR="${TOOLS_DIR}/build/linux-release"
BIN_DIR="${TOOLS_DIR}/bin"
DEPLOY_DIR="${TOOLS_DIR}/deploy"
ARCH="linux-x86_64"

resolve_version() {
    git -C "$SCRIPT_DIR" describe --tags --match "psb-svc-v*" --always --dirty 2>/dev/null || echo "dev"
}

VERSION="$(resolve_version)"
PKG="psb-svc-${VERSION}-${ARCH}"
STAGE="${DEPLOY_DIR}/${PKG}"
TARBALL="${DEPLOY_DIR}/${PKG}.tar.gz"

echo "=== psb-svc Linux package ==="
echo "    Version : $VERSION"
echo "    Build   : $BUILD_DIR"
echo "    Output  : $TARBALL"

cmake --preset linux-release -S "$TOOLS_DIR" -DBUILD_SERVICE=ON
cmake --build "$BUILD_DIR" --target psb-svc psbctl

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/share/psb/proto" "$STAGE/etc/psb" "$STAGE/systemd"
cp "$BIN_DIR/psb-svc" "$STAGE/bin/"
cp "$BIN_DIR/psbctl" "$STAGE/bin/"
cp "$TOOLS_DIR/psb_service_grpc/proto/psb_service.proto" "$STAGE/share/psb/proto/"
cp "$TOOLS_DIR/psb_svc/psb-svc.example.toml" "$STAGE/etc/psb/"
cp "$TOOLS_DIR/psb_svc/topology.example.toml" "$STAGE/etc/psb/"
cp "$TOOLS_DIR/psb_svc/psb-svc.service" "$STAGE/systemd/"
cp "$TOOLS_DIR/psb_svc/README.md" "$STAGE/"

tar -czf "$TARBALL" -C "$DEPLOY_DIR" "$PKG"
echo "Created: $TARBALL"
tar -tzf "$TARBALL" | sed 's/^/  /'
```

Run:

```bash
chmod +x tools/deploy_psb_svc_linux.sh
```

- [ ] **Step 4: Build package**

Run:

```bash
./tools/deploy_psb_svc_linux.sh
```

Expected: tarball under `tools/deploy/` containing `bin/psb-svc`, `bin/psbctl`, proto, example configs, systemd unit, README.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_svc tools/deploy_psb_svc_linux.sh
git commit -m "feat(deploy): package psb-svc for linux"
```

## Task 11: Final Verification

**Files:**
- No new files unless fixing issues found by verification.

- [ ] **Step 1: Run unit tests**

Run:

```bash
cmake -S tools -B tools/build-service -G Ninja -DBUILD_SERVICE=ON
cmake -S tools -B tools/build -G Ninja
cmake --build tools/build --target psb_tests -j
cmake --build tools/build-service --target psb_service_core_tests -j
./tools/build/psb_modbus_core/tests/psb_tests
./tools/build-service/psb_service_core/tests/psb_service_core_tests
```

Expected:
- `psb_tests` passes
- `psb_service_core_tests` passes

- [ ] **Step 2: Run daemon/client smoke test**

Run:

```bash
rm -f /tmp/psb-svc.sock
cat >/tmp/psb-svc-topology.toml <<'EOF'
[[bus]]
name = "bench"
port = "/dev/does-not-exist"
baud_rate = 115200

[[bus.board]]
nickname = "board1"
slave_id = 1
EOF

tools/bin/psb-svc --topology /tmp/psb-svc-topology.toml --socket /tmp/psb-svc.sock &
svc_pid=$!
sleep 1
tools/bin/psbctl --socket /tmp/psb-svc.sock health
tools/bin/psbctl --socket /tmp/psb-svc.sock topology
tools/bin/psbctl --socket /tmp/psb-svc.sock status
kill "$svc_pid"
wait "$svc_pid" || true
```

Expected:
- health/status/topology commands return successfully
- service exits after SIGTERM

- [ ] **Step 3: Run deploy script**

Run:

```bash
./tools/deploy_psb_svc_linux.sh
```

Expected: package created and file list printed.

- [ ] **Step 4: Check worktree**

Run:

```bash
git status --short
```

Expected: only ignored/generated deploy artifacts and pre-existing unrelated untracked files remain.

- [ ] **Step 5: Commit verification fixes when present**

If verification required fixes:

```bash
git add <fixed-files>
git commit -m "fix(psb-svc): address read-only daemon verification issues"
```

If no fixes were needed, do not create an empty commit.
