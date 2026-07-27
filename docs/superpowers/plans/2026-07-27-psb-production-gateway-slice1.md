# PSB Production Gateway Slice 1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the first production-grade slice from `docs/superpowers/specs/2026-07-27-psb-domain-integration-and-production-gateway-design.md`: service instance identity, instance-safe deployment paths, and a separate read-only C++ `psb-gateway` process exposing HTTP and SSE from the existing local gRPC service API.

**Architecture:** Keep `psb-svc` as the only hardware owner and keep `psb_service_core`/`psb_service_grpc` as the canonical service boundary. Add service instance identity to config, health, and snapshots so HV/LV instances can be distinguished by upper systems. Add a C++ `psb_gateway` executable that uses `GrpcClient` over the Unix socket, serves read-only HTTP/SSE, returns explicit "deferred to write-enabled gateway slice" errors for normal mutating commands, and returns permanent unsupported errors for calibration.

**Tech Stack:** C++17, CMake/Ninja, Catch2, CLI11, toml++, gRPC/protobuf, cpp-httplib, existing `psb_service_core`, `psb_service_grpc`, and `psb_modbus_core`.

**Gateway Library Boundary:** `cpp-httplib` is intentionally scoped to this
Slice 1 proof because the gateway only projects read-only JSON/SSE from the
local service API. It should not be treated as the final production web
framework decision. Before implementing rich browser workflows or remote write
mutations, run a gateway framework decision gate with Drogon as the preferred
candidate and Boost.Beast as the lower-level fallback.

---

## Scope Boundary

Included:

- service instance identity in config, service core, health response, and service snapshot
- protobuf schema extension with backward-compatible new fields
- `psb-svc@.service` instance unit and instance-safe config/socket defaults
- new C++ `psb-gateway` executable with read-only HTTP JSON endpoints
- SSE event stream endpoint backed by `SubscribeEvents`
- production-mode API-key check for HTTP/SSE reads
- explicit `405`/`501` responses for Slice-1-deferred normal write paths and
  permanently unsupported calibration paths
- deploy tarball updates for gateway binary, systemd unit, and static web assets
- local tests and Firefly hardware smoke instructions

Excluded:

- remote mutating commands, deferred to the next gateway implementation slice
- role/permission database
- operator ownership/lock model
- TLS termination
- Debian package generation
- RAUC/Mender OTA
- polished production browser UI
- Zenoh, ZeroMQ, and D-Bus adapters

## File Structure

- Modify `tools/psb_service_core/service_config.h/.cpp`
  - add `instanceId`, default `default`, TOML key `instance_id`
- Modify `tools/psb_service_core/service_runtime.h/.cpp`
  - carry instance identity into service snapshots
- Modify `tools/psb_service_core/service_snapshot.h/.cpp`
  - add `serviceInstanceId`
- Modify `tools/psb_service_core/tests/test_service_config.cpp`
  - verify default and TOML instance identity
- Modify `tools/psb_service_core/tests/test_service_snapshot.cpp`
  - verify service snapshot identity survives runtime projection
- Modify `tools/psb_service_grpc/proto/psb_service.proto`
  - add `instance_id` fields to `HealthResponse` and `ServiceSnapshot`
- Modify `tools/psb_service_grpc/grpc_mapping.cpp`
  - map instance identity
- Modify `tools/psb_service_grpc/tests/test_grpc_server.cpp`
  - assert health/snapshot identity
- Create `tools/psb_gateway/`
  - `CMakeLists.txt`: gateway executable and tests
  - `gateway_config.h/.cpp`: listen address, port, socket path, auth settings, static root
  - `gateway_json.h/.cpp`: protobuf-to-JSON projection
  - `gateway_server.h/.cpp`: HTTP/SSE server wrapper
  - `main.cpp`: CLI and process lifecycle
  - `psb-gateway.example.toml`: sample config
  - `psb-gateway.service`: standalone gateway unit
  - `README.md`: operator/deployment notes
  - `static/index.html`: minimal operator dashboard shell
  - `tests/test_gateway_config.cpp`
  - `tests/test_gateway_json.cpp`
  - `tests/test_gateway_server.cpp`
- Modify `tools/CMakeLists.txt`
  - fetch cpp-httplib and add `psb_gateway` when `BUILD_SERVICE=ON`
- Modify `tools/deploy_psb_svc_linux.sh`
  - build/package `psb-gateway`, static files, example config, and systemd units
- Modify `tools/psb_svc/psb-svc.service`
  - keep non-template unit for simple deployments
- Create `tools/psb_svc/psb-svc@.service`
  - instance-safe HV/LV unit

## Task 1: Add Service Instance Identity

**Files:**

- Modify: `tools/psb_service_core/service_config.h`
- Modify: `tools/psb_service_core/service_config.cpp`
- Modify: `tools/psb_service_core/tests/test_service_config.cpp`

- [ ] **Step 1: Write failing config tests**

Add this to `tools/psb_service_core/tests/test_service_config.cpp`:

```cpp
TEST_CASE("ServiceConfig - default instance identity is explicit", "[service_config]") {
    const auto cfg = psb::svc::ServiceConfig::defaults();
    CHECK(cfg.instanceId == "default");
}

TEST_CASE("ServiceConfig - loads instance identity from toml", "[service_config]") {
    const auto path = tempPath("psb_svc_instance_config.toml");
    {
        std::ofstream file(path);
        file << "instance_id = \"hv\"\n";
        file << "topology_path = \"/tmp/hv-topology.toml\"\n";
        file << "socket_path = \"/run/psb/hv/psb-svc.sock\"\n";
    }

    const auto loaded = psb::svc::ServiceConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->instanceId == "hv");
    CHECK(loaded->topologyPath == "/tmp/hv-topology.toml");
    CHECK(loaded->socketPath == "/run/psb/hv/psb-svc.sock");
}
```

- [ ] **Step 2: Run test to verify it fails**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests "[service_config]"
```

Expected: compile failure or test failure because `ServiceConfig::instanceId`
does not exist.

- [ ] **Step 3: Implement config field**

In `tools/psb_service_core/service_config.h`, add the field:

```cpp
std::string instanceId = "default";
```

In `tools/psb_service_core/service_config.cpp`, load it from TOML using the
same style as existing string fields:

```cpp
if (auto value = table["instance_id"].value<std::string>()) {
    cfg.instanceId = *value;
}
```

Reject empty identity by returning `std::nullopt`:

```cpp
if (cfg.instanceId.empty()) {
    return std::nullopt;
}
```

- [ ] **Step 4: Run test to verify it passes**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests "[service_config]"
```

Expected: all `[service_config]` tests pass.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core/service_config.h tools/psb_service_core/service_config.cpp tools/psb_service_core/tests/test_service_config.cpp
git commit -m "feat(psb-svc): add service instance identity config"
```

## Task 2: Publish Identity In Service API

**Files:**

- Modify: `tools/psb_service_core/service_snapshot.h`
- Modify: `tools/psb_service_core/service_snapshot.cpp`
- Modify: `tools/psb_service_core/service_runtime.cpp`
- Modify: `tools/psb_service_core/tests/test_service_snapshot.cpp`
- Modify: `tools/psb_service_grpc/proto/psb_service.proto`
- Modify: `tools/psb_service_grpc/grpc_mapping.cpp`
- Modify: `tools/psb_service_grpc/tests/test_grpc_server.cpp`

- [ ] **Step 1: Write failing snapshot and gRPC tests**

Add this assertion to the service snapshot test that creates a runtime from
`ServiceConfig`:

```cpp
cfg.instanceId = "lv";
const auto snapshot = runtime->snapshot();
CHECK(snapshot.serviceInstanceId == "lv");
```

Add this assertion to the gRPC health test:

```cpp
const auto health = client.health();
CHECK(health.instance_id() == "test");
```

Add this assertion to the gRPC snapshot test:

```cpp
const auto snapshot = client.snapshot();
CHECK(snapshot.instance_id() == "test");
```

- [ ] **Step 2: Run tests to verify they fail**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests psb_service_grpc_tests
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests "[service_snapshot]"
tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
```

Expected: compile failure because snapshot/protobuf identity fields do not
exist.

- [ ] **Step 3: Add fields and mappings**

In `tools/psb_service_core/service_snapshot.h`, add:

```cpp
std::string serviceInstanceId;
```

In `tools/psb_service_core/service_runtime.cpp`, set it when building the
service snapshot:

```cpp
snapshot.serviceInstanceId = m_config.instanceId;
```

In `tools/psb_service_grpc/proto/psb_service.proto`, append fields without
renumbering existing fields:

```protobuf
message HealthResponse {
  string status = 1;
  uint64 event_sequence = 2;
  uint64 topology_revision = 3;
  uint32 board_count = 4;
  uint32 online_board_count = 5;
  string service_api_version = 6;
  int32 service_api_major = 7;
  int32 service_api_minor = 8;
  int32 service_api_patch = 9;
  bool service_api_experimental = 10;
  string daemon_version = 11;
  string instance_id = 12;
}
```

Append to `ServiceSnapshot`:

```protobuf
string instance_id = 10;
```

In `tools/psb_service_grpc/grpc_mapping.cpp`, map:

```cpp
out->set_instance_id(snapshot.serviceInstanceId);
```

For `HealthResponse`, set:

```cpp
response.set_instance_id(runtime.config().instanceId);
```

If `ServiceRuntime` does not expose config, add a narrow accessor:

```cpp
const ServiceConfig& config() const noexcept { return m_config; }
```

- [ ] **Step 4: Run tests to verify they pass**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests psb_service_grpc_tests
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
```

Expected: all service-core and gRPC tests pass.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_service_core tools/psb_service_grpc
git commit -m "feat(psb-svc): publish service instance identity"
```

## Task 3: Add Instance-Safe systemd Unit

**Files:**

- Create: `tools/psb_svc/psb-svc@.service`
- Modify: `tools/psb_svc/psb-svc.example.toml`
- Modify: `tools/psb_svc/README.md`

- [ ] **Step 1: Create instance unit**

Create `tools/psb_svc/psb-svc@.service`:

```ini
[Unit]
Description=PSB headless board service instance %i
After=network.target

[Service]
Type=simple
User=psb
Group=psb
RuntimeDirectory=psb/%i
RuntimeDirectoryMode=0750
ExecStart=/usr/local/bin/psb-svc --config /etc/psb/%i/psb-svc.toml --socket /run/psb/%i/psb-svc.sock
Restart=on-failure
RestartSec=2

[Install]
WantedBy=multi-user.target
```

- [ ] **Step 2: Update example config**

Add this to `tools/psb_svc/psb-svc.example.toml`:

```toml
# Stable service instance identity exposed to clients.
# Examples: "default", "hv", "lv", "bench".
instance_id = "default"
```

- [ ] **Step 3: Document instance deployment**

Add this to `tools/psb_svc/README.md`:

```markdown
### Instance services

For production systems that split high-voltage and low-voltage domains, run
separate service instances:

```bash
sudo install -d -o psb -g psb -m 0750 /etc/psb/hv /etc/psb/lv
sudo cp /usr/local/share/psb/examples/psb-svc.example.toml /etc/psb/hv/psb-svc.toml
sudo cp /usr/local/share/psb/examples/topology.example.toml /etc/psb/hv/topology.toml
sudo systemctl enable --now psb-svc@hv.service
sudo systemctl enable --now psb-svc@lv.service
```

Each instance must use a distinct `instance_id`, topology file, socket path,
and physical board bus.
```

- [ ] **Step 4: Validate unit text**

Run:

```bash
systemd-analyze verify tools/psb_svc/psb-svc@.service
```

Expected: exits 0, or exits non-zero only if `systemd-analyze` is unavailable
on the development host. If unavailable, record that in the commit message body.

- [ ] **Step 5: Commit**

```bash
git add tools/psb_svc/psb-svc@.service tools/psb_svc/psb-svc.example.toml tools/psb_svc/README.md
git commit -m "feat(psb-svc): add instance systemd unit"
```

## Task 4: Add Gateway Config And JSON Projection

**Files:**

- Create: `tools/psb_gateway/CMakeLists.txt`
- Create: `tools/psb_gateway/gateway_config.h`
- Create: `tools/psb_gateway/gateway_config.cpp`
- Create: `tools/psb_gateway/gateway_json.h`
- Create: `tools/psb_gateway/gateway_json.cpp`
- Create: `tools/psb_gateway/tests/CMakeLists.txt`
- Create: `tools/psb_gateway/tests/test_gateway_config.cpp`
- Create: `tools/psb_gateway/tests/test_gateway_json.cpp`
- Modify: `tools/CMakeLists.txt`

- [ ] **Step 1: Add cpp-httplib and gateway CMake skeleton**

In `tools/CMakeLists.txt`, add this `FetchContent` block near the other
host-side dependencies:

```cmake
FetchContent_Declare(cpp_httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.18.5
)
FetchContent_MakeAvailable(cpp_httplib)
```

Inside `if(BUILD_SERVICE)`, add:

```cmake
add_subdirectory(psb_gateway)
```

Create `tools/psb_gateway/CMakeLists.txt`:

```cmake
add_library(psb_gateway_core STATIC
    gateway_config.cpp
    gateway_json.cpp
)

target_include_directories(psb_gateway_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(psb_gateway_core
    PUBLIC psb_service_grpc
    PUBLIC tomlplusplus::tomlplusplus
)
target_compile_features(psb_gateway_core PUBLIC cxx_std_17)
target_compile_options(psb_gateway_core PRIVATE -Wall -Wextra)

add_subdirectory(tests)
```

Create `tools/psb_gateway/tests/CMakeLists.txt`:

```cmake
add_executable(psb_gateway_tests
    test_gateway_config.cpp
    test_gateway_json.cpp
)

target_link_libraries(psb_gateway_tests PRIVATE
    psb_gateway_core
    Catch2::Catch2WithMain
)

target_compile_features(psb_gateway_tests PRIVATE cxx_std_17)
target_compile_options(psb_gateway_tests PRIVATE -Wall -Wextra)
```

- [ ] **Step 2: Write failing config tests**

Create `tools/psb_gateway/tests/test_gateway_config.cpp`:

```cpp
#include "gateway_config.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
}

TEST_CASE("GatewayConfig - defaults are local and read-only", "[gateway_config]") {
    const auto cfg = psb::gateway::GatewayConfig::defaults();
    CHECK(cfg.listenHost == "127.0.0.1");
    CHECK(cfg.listenPort == 8080);
    CHECK(cfg.serviceSocketPath == "/run/psb/psb-svc.sock");
    CHECK(cfg.requireApiKey == true);
    CHECK(cfg.allowWrites == false);
}

TEST_CASE("GatewayConfig - loads toml", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_config.toml");
    {
        std::ofstream file(path);
        file << "listen_host = \"0.0.0.0\"\n";
        file << "listen_port = 18080\n";
        file << "service_socket_path = \"/run/psb/hv/psb-svc.sock\"\n";
        file << "require_api_key = false\n";
    }

    const auto loaded = psb::gateway::GatewayConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->listenHost == "0.0.0.0");
    CHECK(loaded->listenPort == 18080);
    CHECK(loaded->serviceSocketPath == "/run/psb/hv/psb-svc.sock");
    CHECK(loaded->requireApiKey == false);
    CHECK(loaded->allowWrites == false);
}
```

- [ ] **Step 3: Write failing JSON tests**

Create `tools/psb_gateway/tests/test_gateway_json.cpp`:

```cpp
#include "gateway_json.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Gateway JSON - health projection includes versions and instance", "[gateway_json]") {
    psb::service::v1::HealthResponse health;
    health.set_status("ok");
    health.set_instance_id("hv");
    health.set_service_api_version("0.13.0-experimental");
    health.set_daemon_version("dev");
    health.set_board_count(2);
    health.set_online_board_count(1);

    const auto json = psb::gateway::healthToJson(health);

    CHECK(json.find("\"ok\":true") != std::string::npos);
    CHECK(json.find("\"instanceId\":\"hv\"") != std::string::npos);
    CHECK(json.find("\"serviceApiVersion\":\"0.13.0-experimental\"") != std::string::npos);
    CHECK(json.find("\"daemonVersion\":\"dev\"") != std::string::npos);
    CHECK(json.find("\"onlineBoardCount\":1") != std::string::npos);
}
```

- [ ] **Step 4: Implement config and JSON helpers**

Create `tools/psb_gateway/gateway_config.h`:

```cpp
#pragma once

#include <optional>
#include <string>

namespace psb::gateway {

struct GatewayConfig {
    std::string listenHost = "127.0.0.1";
    int listenPort = 8080;
    std::string serviceSocketPath = "/run/psb/psb-svc.sock";
    std::string staticRoot;
    bool requireApiKey = true;
    std::string apiKey;
    bool allowWrites = false;

    static GatewayConfig defaults();
    static std::optional<GatewayConfig> load(const std::string& path);
};

} // namespace psb::gateway
```

Create `tools/psb_gateway/gateway_json.h`:

```cpp
#pragma once

#include "psb_service.pb.h"

#include <string>

namespace psb::gateway {

std::string healthToJson(const psb::service::v1::HealthResponse& health);
std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology);
std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot);
std::string eventToJson(const psb::service::v1::ServiceEvent& event);
std::string errorToJson(bool ok, const std::string& error);

} // namespace psb::gateway
```

Implement `gateway_config.cpp` with `toml++` using the same key names as the
tests. Implement `gateway_json.cpp` with deterministic JSON escaping:

```cpp
std::string quote(const std::string& text) {
    std::ostringstream out;
    out << '"';
    for (const char ch : text) {
        if (ch == '\\' || ch == '"') {
            out << '\\';
        }
        if (ch == '\n') {
            out << "\\n";
        } else {
            out << ch;
        }
    }
    out << '"';
    return out.str();
}
```

- [ ] **Step 5: Run tests**

Run:

```bash
cmake --preset linux-debug -S tools -DBUILD_SERVICE=ON
cmake --build tools/build/linux-debug --target psb_gateway_tests
tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
```

Expected: gateway config and JSON tests pass.

- [ ] **Step 6: Commit**

```bash
git add tools/CMakeLists.txt tools/psb_gateway
git commit -m "feat(psb-gateway): add config and json projection"
```

## Task 5: Add Read-Only HTTP Gateway Server

**Files:**

- Create: `tools/psb_gateway/gateway_server.h`
- Create: `tools/psb_gateway/gateway_server.cpp`
- Create: `tools/psb_gateway/main.cpp`
- Modify: `tools/psb_gateway/CMakeLists.txt`
- Create: `tools/psb_gateway/tests/test_gateway_server.cpp`

- [ ] **Step 1: Write failing server tests**

Create `tools/psb_gateway/tests/test_gateway_server.cpp`:

```cpp
#include "gateway_server.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("GatewayServer - normal writes are deferred and calibration is permanently rejected", "[gateway_server]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.requireApiKey = false;
    cfg.allowWrites = false;

    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/boards/hv1/connect").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/boards/hv1/connect").body.find("deferred") != std::string::npos);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock").body.find("permanently unsupported") != std::string::npos);
    CHECK(psb::gateway::classifyUnsupportedPath("PUT", "/api/topology").status == 501);
}
```

- [ ] **Step 2: Implement server wrapper**

Create `tools/psb_gateway/gateway_server.h`:

```cpp
#pragma once

#include "gateway_config.h"

#include <string>

namespace psb::gateway {

struct StaticResponse {
    int status = 404;
    std::string body;
};

StaticResponse classifyUnsupportedPath(const std::string& method, const std::string& path);

class GatewayServer {
public:
    explicit GatewayServer(GatewayConfig config);
    bool start();
    void stop();

private:
    GatewayConfig m_config;
};

} // namespace psb::gateway
```

Implement `gateway_server.cpp` with `httplib::Server` routes:

```text
GET /api/health      -> GrpcClient::health(), healthToJson()
GET /api/topology    -> GrpcClient::topology(), topologyToJson()
GET /api/snapshot    -> GrpcClient::snapshot(), snapshotToJson()
GET /api/events      -> GrpcClient::events(after, limit, 300ms)
GET /api/events/stream -> SSE stream from GrpcClient::events polling loop
GET / or /index.html -> static index
POST/PUT/DELETE /api/* -> 501 normal writes deferred to gateway Slice 2
* /api/calibration* -> 501 calibration permanently unsupported
```

The auth rule for production mode:

```cpp
bool authorized(const httplib::Request& req, const GatewayConfig& cfg) {
    if (!cfg.requireApiKey) {
        return true;
    }
    const auto header = req.get_header_value("x-psb-api-key");
    return !cfg.apiKey.empty() && header == cfg.apiKey;
}
```

Return `401` JSON for unauthorized requests:

```json
{"ok":false,"error":"unauthorized"}
```

Return `503` JSON when gRPC throws or `psb-svc` is unreachable:

```json
{"ok":false,"error":"psb-svc unavailable"}
```

- [ ] **Step 3: Add executable entrypoint**

Create `tools/psb_gateway/main.cpp`:

```cpp
#include "gateway_config.h"
#include "gateway_server.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>
#include <csignal>
#include <iostream>
#include <thread>

namespace {
volatile std::sig_atomic_t g_stopRequested = 0;
void handleSignal(int) { g_stopRequested = 1; }
}

int main(int argc, char** argv) {
    CLI::App app{"psb-gateway HTTP gateway for psb-svc"};
    std::string configPath = "/etc/psb/psb-gateway.toml";
    std::string socketOverride;
    std::string listenOverride;
    int portOverride = 0;

    app.add_option("--config", configPath, "Gateway config TOML path");
    app.add_option("--socket", socketOverride, "Override psb-svc Unix socket path");
    app.add_option("--listen", listenOverride, "Override listen host");
    app.add_option("--port", portOverride, "Override listen port");
    app.set_version_flag("--version", std::string("psb-gateway ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    auto cfg = psb::gateway::GatewayConfig::load(configPath).value_or(psb::gateway::GatewayConfig::defaults());
    if (!socketOverride.empty()) cfg.serviceSocketPath = socketOverride;
    if (!listenOverride.empty()) cfg.listenHost = listenOverride;
    if (portOverride > 0) cfg.listenPort = portOverride;

    psb::gateway::GatewayServer server(*cfg);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to listen\n";
        return 1;
    }
    std::cout << "psb-gateway " << TOOL_VERSION_STRING << " listening\n";
    while (!g_stopRequested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    return 0;
}
```

Fix the intentional typo during implementation: construct
`GatewayServer server(cfg);`, not `GatewayServer server(*cfg);`, because
`cfg` is a value after `value_or`.

- [ ] **Step 4: Update CMake**

Append to `tools/psb_gateway/CMakeLists.txt`:

```cmake
target_sources(psb_gateway_core PRIVATE gateway_server.cpp)
target_link_libraries(psb_gateway_core PUBLIC httplib::httplib)

add_executable(psb-gateway main.cpp)
target_link_libraries(psb-gateway PRIVATE psb_gateway_core CLI11::CLI11)
target_compile_features(psb-gateway PRIVATE cxx_std_17)
target_compile_options(psb-gateway PRIVATE -Wall -Wextra)
set_target_properties(psb-gateway PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/../bin"
)
```

Add `test_gateway_server.cpp` to `psb_gateway_tests`.

- [ ] **Step 5: Build and run tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb-gateway psb_gateway_tests
tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
```

Expected: build succeeds and gateway tests pass.

- [ ] **Step 6: Commit**

```bash
git add tools/psb_gateway
git commit -m "feat(psb-gateway): add read-only http server"
```

## Task 6: Add Gateway Config, Static UI, And systemd Unit

**Files:**

- Create: `tools/psb_gateway/psb-gateway.example.toml`
- Create: `tools/psb_gateway/psb-gateway.service`
- Create: `tools/psb_gateway/static/index.html`
- Create: `tools/psb_gateway/README.md`

- [ ] **Step 1: Add example config**

Create `tools/psb_gateway/psb-gateway.example.toml`:

```toml
listen_host = "127.0.0.1"
listen_port = 8080
service_socket_path = "/run/psb/psb-svc.sock"
static_root = "/usr/local/share/psb/gateway/static"
require_api_key = true
api_key = "change-me"
allow_writes = false
```

- [ ] **Step 2: Add systemd unit**

Create `tools/psb_gateway/psb-gateway.service`:

```ini
[Unit]
Description=PSB production HTTP gateway
After=network.target psb-svc.service
Wants=psb-svc.service

[Service]
Type=simple
User=psb
Group=psb
ExecStart=/usr/local/bin/psb-gateway --config /etc/psb/psb-gateway.toml
Restart=on-failure
RestartSec=2

[Install]
WantedBy=multi-user.target
```

- [ ] **Step 3: Add minimal static UI**

Create `tools/psb_gateway/static/index.html`:

```html
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>PSB Gateway</title>
  <style>
    body { margin: 0; font-family: system-ui, sans-serif; background: #f4f6f8; color: #16202a; }
    header { padding: 14px 20px; background: #26313f; color: white; border-bottom: 3px solid #2aa876; }
    main { max-width: 1120px; margin: 0 auto; padding: 18px 20px; }
    pre { white-space: pre-wrap; background: white; border: 1px solid #d4dae3; padding: 12px; }
  </style>
</head>
<body>
  <header><strong>PSB Gateway</strong></header>
  <main>
    <pre id="out">Loading...</pre>
  </main>
  <script>
    async function refresh() {
      const res = await fetch('/api/snapshot', { headers: { 'x-psb-api-key': localStorage.psbApiKey || '' } });
      document.getElementById('out').textContent = JSON.stringify(await res.json(), null, 2);
    }
    refresh();
    setInterval(refresh, 2000);
  </script>
</body>
</html>
```

- [ ] **Step 4: Add README**

Create `tools/psb_gateway/README.md`:

```markdown
# psb-gateway

`psb-gateway` is the production HTTP/SSE gateway for standalone PSB browser
access. It does not own serial ports and does not talk Modbus. It connects to
`psb-svc` through the local Unix-domain gRPC socket.

Slice 1 is read-only:

- `GET /api/health`
- `GET /api/topology`
- `GET /api/snapshot`
- `GET /api/events`
- `GET /api/events/stream`

Production mode requires `x-psb-api-key`. Normal write paths return explicit
"deferred to write-enabled gateway slice" errors in Slice 1. Calibration paths
return permanent unsupported errors.
```

- [ ] **Step 5: Validate unit and commit**

Run:

```bash
systemd-analyze verify tools/psb_gateway/psb-gateway.service
```

Expected: exits 0, or record if `systemd-analyze` is unavailable.

Commit:

```bash
git add tools/psb_gateway/psb-gateway.example.toml tools/psb_gateway/psb-gateway.service tools/psb_gateway/static/index.html tools/psb_gateway/README.md
git commit -m "feat(psb-gateway): add deployment assets"
```

## Task 7: Package Gateway With psb-svc

**Files:**

- Modify: `tools/deploy_psb_svc_linux.sh`

- [ ] **Step 1: Update build targets**

Change:

```bash
cmake --build "$BUILD_DIR" --target psb-svc psbctl
```

to:

```bash
cmake --build "$BUILD_DIR" --target psb-svc psbctl psb-gateway
```

- [ ] **Step 2: Update staged directories**

Change the staging directory creation to:

```bash
mkdir -p "$STAGE/bin" \
         "$STAGE/share/psb/proto" \
         "$STAGE/share/psb/gateway/static" \
         "$STAGE/share/psb/examples" \
         "$STAGE/etc/psb" \
         "$STAGE/systemd"
```

- [ ] **Step 3: Copy gateway assets**

Add:

```bash
cp "$BIN_DIR/psb-gateway" "$STAGE/bin/"
cp "$TOOLS_DIR/psb_gateway/static/index.html" "$STAGE/share/psb/gateway/static/"
cp "$TOOLS_DIR/psb_gateway/psb-gateway.example.toml" "$STAGE/etc/psb/"
cp "$TOOLS_DIR/psb_gateway/psb-gateway.service" "$STAGE/systemd/"
cp "$TOOLS_DIR/psb_svc/psb-svc@.service" "$STAGE/systemd/"
```

- [ ] **Step 4: Verify tarball contents**

Run:

```bash
tools/deploy_psb_svc_linux.sh
tar -tzf tools/deploy/psb-svc-*-linux-*.tar.gz | sort | rg "psb-gateway|psb-svc@|gateway/static|psb_service.proto"
```

Expected output includes:

```text
bin/psb-gateway
systemd/psb-gateway.service
systemd/psb-svc@.service
share/psb/gateway/static/index.html
share/psb/proto/psb_service.proto
```

- [ ] **Step 5: Commit**

```bash
git add tools/deploy_psb_svc_linux.sh
git commit -m "feat(deploy): package psb gateway"
```

## Task 8: Local Integration Smoke

**Files:**

- Modify: `tools/psb_service_core/*` only when the smoke failure is caused by
  the new instance identity behavior
- Modify: `tools/psb_service_grpc/*` only when the smoke failure is caused by
  the new protobuf or client mapping
- Modify: `tools/psb_gateway/*` only when the smoke failure is caused by the
  gateway implementation
- Modify: `tools/deploy_psb_svc_linux.sh` only when the smoke failure is caused
  by packaging behavior

- [ ] **Step 1: Build service and gateway**

Run:

```bash
cmake --preset linux-debug -S tools -DBUILD_SERVICE=ON
cmake --build tools/build/linux-debug --target psb-svc psbctl psb-gateway psb_service_core_tests psb_service_grpc_tests psb_gateway_tests
```

Expected: all targets build.

- [ ] **Step 2: Run local tests**

Run:

```bash
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
tools/build/linux-debug/psbctl/tests/psbctl_tests
```

Expected: all tests pass. If `psbctl_tests` target does not exist in the
current build tree, run the available `psbctl` test executable shown by
`rg --files tools/build/linux-debug | rg 'psbctl.*tests'`.

- [ ] **Step 3: Start local daemon with example topology**

Run in one terminal:

```bash
tools/bin/psb-svc --config tools/psb_svc/psb-svc.example.toml --topology tools/psb_svc/topology.example.toml --socket /tmp/psb-svc.sock
```

Expected: daemon listens on `/tmp/psb-svc.sock` and stays running.

- [ ] **Step 4: Start gateway**

Run in another terminal:

```bash
tools/bin/psb-gateway --config tools/psb_gateway/psb-gateway.example.toml --socket /tmp/psb-svc.sock --listen 127.0.0.1 --port 18080
```

Expected: gateway listens on `127.0.0.1:18080` and stays running.

- [ ] **Step 5: Query HTTP endpoints**

Run:

```bash
curl -s -H 'x-psb-api-key: change-me' http://127.0.0.1:18080/api/health
curl -s -H 'x-psb-api-key: change-me' http://127.0.0.1:18080/api/snapshot
curl -s -X POST -H 'x-psb-api-key: change-me' http://127.0.0.1:18080/api/calibration/unlock
```

Expected:

- health returns JSON with `"ok":true`, `"instanceId"`, service API version,
  and daemon version
- snapshot returns JSON projected from `psb-svc`
- calibration POST returns an unsupported JSON error

- [ ] **Step 6: Commit any smoke-test fixes**

If the smoke test required code changes:

```bash
git add tools/psb_service_core tools/psb_service_grpc tools/psb_gateway tools/deploy_psb_svc_linux.sh tools/CMakeLists.txt
git commit -m "fix(psb-gateway): pass local smoke test"
```

If no changes were needed, do not create an empty commit.

## Task 9: Firefly ARM64 Hardware Smoke

**Files:**

- Modify only if failures expose packaging or ARM64 issues.

- [ ] **Step 1: Build package on Firefly**

Run:

```bash
ssh jw-firefly-sbc 'cd /home/firefly/psb-svc-test-66c5658/tools && git pull --ff-only && ./deploy_psb_svc_linux.sh'
```

Expected: ARM64 tarball contains `psb-svc`, `psbctl`, and `psb-gateway`.

- [ ] **Step 2: Start psb-svc against the attached board**

Run:

```bash
ssh jw-firefly-sbc 'mkdir -p /tmp/psb_gateway_live && cd /home/firefly/psb-svc-test-66c5658/tools && ./bin/psb-svc --config psb_svc/psb-svc.example.toml --topology /home/firefly/.psd_demo_tui/topology.toml --socket /tmp/psb_gateway_live/psb-svc.sock > /tmp/psb_gateway_live/psb-svc.log 2>&1 & echo $! > /tmp/psb_gateway_live/psb-svc.pid'
```

The Firefly hardware smoke uses `/home/firefly/.psd_demo_tui/topology.toml`.
That topology must point the jw_hvb board to `/dev/ttyS4`.

- [ ] **Step 3: Start gateway on Firefly**

Run:

```bash
ssh jw-firefly-sbc 'cd /home/firefly/psb-svc-test-66c5658/tools && ./bin/psb-gateway --config psb_gateway/psb-gateway.example.toml --socket /tmp/psb_gateway_live/psb-svc.sock --listen 0.0.0.0 --port 8080 > /tmp/psb_gateway_live/psb-gateway.log 2>&1 & echo $! > /tmp/psb_gateway_live/psb-gateway.pid'
```

- [ ] **Step 4: Verify service and gateway**

Run:

```bash
ssh jw-firefly-sbc 'cd /home/firefly/psb-svc-test-66c5658/tools && ./bin/psbctl --socket /tmp/psb_gateway_live/psb-svc.sock --json health'
ssh jw-firefly-sbc 'curl -s -H "x-psb-api-key: change-me" http://127.0.0.1:8080/api/health'
ssh jw-firefly-sbc 'curl -s -H "x-psb-api-key: change-me" http://127.0.0.1:8080/api/snapshot'
```

Expected:

- `psbctl health` shows `onlineBoardCount` matching the attached `/dev/ttyS4`
  board state
- gateway health mirrors service instance, daemon version, and service API
  version
- gateway snapshot shows board/channel state without the gateway opening the
  serial device

- [ ] **Step 5: Commit ARM64 fixes**

If Firefly exposes build/package/runtime issues:

```bash
git add tools/psb_service_core tools/psb_service_grpc tools/psb_gateway tools/deploy_psb_svc_linux.sh tools/CMakeLists.txt
git commit -m "fix(psb-gateway): pass firefly arm64 smoke"
```

If no changes were needed, do not create an empty commit.

## Task 10: Update Implementation Status

**Files:**

- Modify: `docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`
- Modify: `docs/superpowers/specs/2026-07-27-psb-domain-integration-and-production-gateway-design.md`

- [ ] **Step 1: Update service-layer status**

In `docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md`,
move production gateway from deferred/partial wording to partial implemented:

```markdown
- Production gateway slice 1: separate read-only `psb-gateway` process,
  HTTP/SSE projection over the local gRPC API, API-key-protected production
  reads, and Linux tarball packaging.
```

- [ ] **Step 2: Update gateway spec status**

Append to
`docs/superpowers/specs/2026-07-27-psb-domain-integration-and-production-gateway-design.md`:

```markdown
## Implementation Status

Last updated: 2026-07-27

### Implemented

- Service instance identity is published through config, health, and snapshots.
- `psb-gateway` runs as a separate HTTP/SSE process above `psb-svc`.
- Gateway read APIs and the initial board connect/reconnect/disconnect plus
  channel output write APIs are implemented.
- Gateway writes remain disabled unless `allow_writes = true` is configured.
- Linux tarball packages gateway binary, static UI, example config, and systemd
  unit.

### Deferred

- Remaining remote mutating commands, including topology/config writes.
- Role and permission schema.
- Operator ownership and lock model.
- TLS termination.
- Debian packaging.
- Production browser UI polish.
```

- [ ] **Step 3: Commit docs**

```bash
git add docs/superpowers/specs/2026-07-24-psb-svc-service-layer-design.md docs/superpowers/specs/2026-07-27-psb-domain-integration-and-production-gateway-design.md
git commit -m "docs(psb-gateway): update implementation status"
```

## Final Verification

Run:

```bash
git status --short
cmake --build tools/build/linux-debug --target psb_service_core_tests psb_service_grpc_tests psb_gateway_tests psb-svc psbctl psb-gateway
tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
tools/deploy_psb_svc_linux.sh
```

Expected:

- only unrelated pre-existing untracked files remain
- all service/gateway tests pass
- Linux tarball includes service, client, gateway, protobuf, configs, units, and
  static gateway assets

Record whether Firefly ARM64 hardware smoke passed, failed, or was skipped.
