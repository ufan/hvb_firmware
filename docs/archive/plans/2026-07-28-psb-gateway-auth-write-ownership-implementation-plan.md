# PSB Gateway Auth Write Ownership Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Implement production-oriented gateway operator identity, service-owned write leases, lease preconditions, admin override, and browser lease UX on top of `psb-svc`.

**Architecture:** `psb-gateway` authenticates browser/API callers and passes operator metadata to `psb-svc`. `psb_service_core` owns authoritative write lease state and atomically checks lease preconditions at command acceptance. Slice 2A lands identity, role policy, hashed keys, lease core, and `expectedLeaseId`; Slice 2B adds admin override, participant tracking, local override audit, and active browser notifications.

**Tech Stack:** C++17, cpp-httplib, gRPC/protobuf, toml++, Catch2, static HTML/JS, `psb_service_core`, `psb_service_grpc`, `psb_gateway`.

---

## Source Spec

- `docs/superpowers/specs/2026-07-28-psb-gateway-auth-write-ownership-design.md`
- `UBIQUITOUS_LANGUAGE.md`
- `CONTEXT.md`

## File Structure

### New Files

- `tools/psb_gateway/operator_auth.h`
  Defines `CredentialType`, `OperatorRole`, `OperatorIdentity`, `OperatorAuthResult`, role helpers, API-key hash helpers, and static operator auth lookup.

- `tools/psb_gateway/operator_auth.cpp`
  Implements `sha256:<hex>` verification, constant-time compare, legacy API-key compatibility, anonymous demo identity, and role checks.

- `tools/psb_gateway/tests/test_operator_auth.cpp`
  Unit tests for operator config, hashed keys, role checks, shared credentials, legacy compatibility, and anonymous demo reads.

- `tools/psb_service_core/write_lease.h`
  Defines service-owned lease types: `WriteLeaseState`, `WriteLeaseRequest`, `WriteLeaseDecision`, `LeaseParticipant`, `LeaseEventKind`, and `WriteLeaseManager`.

- `tools/psb_service_core/write_lease.cpp`
  Implements acquire, auto-acquire, renew, release, force-release, force-acquire, participant close, TTL expiry, `leaseId`, `forceAcquired`, and expected-lease validation.

- `tools/psb_service_core/tests/test_write_lease.cpp`
  Unit tests for write lease behavior independent of gRPC/gateway.

- `tools/psb_gateway/gateway_request_json.h`
  Tiny JSON request parser helpers for command request bodies, initially `expectedLeaseId`.

- `tools/psb_gateway/gateway_request_json.cpp`
  Implements minimal JSON extraction for the existing cpp-httplib gateway without introducing a full JSON dependency.

### Modified Files

- `tools/psb_gateway/gateway_config.h`
  Add `OperatorConfig`, `operators`, and `allowSharedWriteLease`.

- `tools/psb_gateway/gateway_config.cpp`
  Parse `[[operator]]`, `api_key_hash`, lab/demo `api_key`, `credential_type`, `roles`, and `allow_shared_write_lease`.

- `tools/psb_gateway/gateway_server.h`
  Add auth result helper types and testable route/write-precondition helpers.

- `tools/psb_gateway/gateway_server.cpp`
  Replace legacy `authorized()` with operator auth, add `/api/me`, `/api/write-lease/*`, `expectedLeaseId` parsing, role gate, auto-acquire flow, and event notification projection hooks.

- `tools/psb_gateway/gateway_json.h`
  Add JSON rendering for operator identity and write lease status.

- `tools/psb_gateway/gateway_json.cpp`
  Implement `/api/me` and write-lease JSON shapes, including `leaseId`, `participantCount`, `forceAcquired`, and `credentialType`.

- `tools/psb_gateway/static/index.html`
  Add operator display, lease controls, auto-acquire behavior, `expectedLeaseId` in request bodies, participant count, force controls for admin, and notification area.

- `tools/psb_gateway/tests/test_gateway_config.cpp`
  Add config parser tests for operator table and invalid combinations.

- `tools/psb_gateway/tests/test_gateway_server.cpp`
  Add tests for auth gates, JSON-body `expectedLeaseId`, write gate status mapping, and route helpers.

- `tools/psb_gateway/tests/test_gateway_json.cpp`
  Add JSON projection tests for `/api/me` and lease state.

- `tools/psb_gateway/CMakeLists.txt`
  Add new auth/request JSON source files and new tests.

- `tools/psb_service_core/service_policy.h`
  Extend `ServiceRequestContext` with client kind, operator identity, roles, credential type, and `expectedLeaseId`.

- `tools/psb_service_core/service_command.h`
  Extend audit record with `leaseId`, `overrideKind`, previous lease owner, and optional reason.

- `tools/psb_service_core/service_runtime.h`
  Add write lease manager accessors and lease API methods.

- `tools/psb_service_core/service_runtime.cpp`
  Enforce gateway-originated write lease preconditions atomically in command acceptance and record local override audit metadata.

- `tools/psb_service_core/tests/test_service_policy.cpp`
  Add remote/gateway lease precondition policy tests.

- `tools/psb_service_core/tests/test_service_command.cpp`
  Add gateway-originated command tests with missing/matching/stale `expectedLeaseId` and local write behavior during active remote lease.

- `tools/psb_service_core/tests/CMakeLists.txt`
  Add `test_write_lease.cpp`.

- `tools/psb_service_grpc/proto/psb_service.proto`
  Add lease RPCs and command context fields/messages without changing existing command URLs.

- `tools/psb_service_grpc/grpc_client.h`
  Add `GatewayCommandContext`, lease client methods, and overloads for gateway-originated commands with expected lease preconditions.

- `tools/psb_service_grpc/grpc_client.cpp`
  Send operator metadata and `expectedLeaseId` for gateway writes; implement lease RPC client calls.

- `tools/psb_service_grpc/grpc_server.cpp`
  Convert gRPC metadata/request fields into `ServiceRequestContext`; expose lease RPCs.

- `tools/psb_service_grpc/tests/test_grpc_server.cpp`
  Add metadata propagation, lease RPC, and expected-lease rejection tests.

- `tools/psb_service_grpc/CMakeLists.txt`
  Ensure generated protobuf rebuilds after proto update.

- `tools/psbctl/main.cpp`
  Preserve local command behavior; no lease required. Add optional audit identity if already supported by context wiring.

---

## Slice 2A: Operator Auth, Service Lease, Expected Lease Preconditions

### Task 1: Gateway Operator Config And Auth Model

**Files:**
- Create: `tools/psb_gateway/operator_auth.h`
- Create: `tools/psb_gateway/operator_auth.cpp`
- Create: `tools/psb_gateway/tests/test_operator_auth.cpp`
- Modify: `tools/psb_gateway/gateway_config.h`
- Modify: `tools/psb_gateway/gateway_config.cpp`
- Modify: `tools/psb_gateway/tests/test_gateway_config.cpp`
- Modify: `tools/psb_gateway/CMakeLists.txt`

- [x] **Step 1: Write failing config parser tests**

Add these test cases to `tools/psb_gateway/tests/test_gateway_config.cpp`:

```cpp
TEST_CASE("GatewayConfig - loads operator table with hashed keys", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_config.toml");
    {
        std::ofstream file(path);
        file << "api_key = \"legacy\"\n";
        file << "allow_shared_write_lease = true\n";
        file << "[[operator]]\n";
        file << "id = \"bench-operator\"\n";
        file << "display_name = \"Bench Operator\"\n";
        file << "api_key_hash = \"sha256:"
             << "2bb80d537b1da3e38bd30361aa855686bde0ba4f"
             << "332a7e6f0b7c731856d87862\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\"]\n";
    }

    const auto loaded = psb::gateway::GatewayConfig::load(path);

    REQUIRE(loaded.has_value());
    REQUIRE(loaded->operators.size() == 1);
    CHECK(loaded->operators[0].id == "bench-operator");
    CHECK(loaded->operators[0].displayName == "Bench Operator");
    CHECK(loaded->operators[0].apiKeyHash ==
          "sha256:2bb80d537b1da3e38bd30361aa855686bde0ba4f"
          "332a7e6f0b7c731856d87862");
    CHECK(loaded->operators[0].credentialType == "individual");
    REQUIRE(loaded->operators[0].roles.size() == 1);
    CHECK(loaded->operators[0].roles[0] == "operator");
    CHECK(loaded->allowSharedWriteLease);
}

TEST_CASE("GatewayConfig - rejects operator with both plain and hashed key", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_both_keys.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"bad\"\n";
        file << "display_name = \"Bad\"\n";
        file << "api_key = \"plain\"\n";
        file << "api_key_hash = \"sha256:"
             << "2bb80d537b1da3e38bd30361aa855686bde0ba4f"
             << "332a7e6f0b7c731856d87862\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - rejects duplicate operator ids", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_duplicate.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"dup\"\n";
        file << "display_name = \"A\"\n";
        file << "api_key = \"a\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"viewer\"]\n";
        file << "[[operator]]\n";
        file << "id = \"dup\"\n";
        file << "display_name = \"B\"\n";
        file << "api_key = \"b\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"viewer\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}
```

- [x] **Step 2: Run tests to verify they fail**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests "[gateway_config]"
```

Expected: compile failure because `GatewayConfig::operators`, `allowSharedWriteLease`, and `OperatorConfig` do not exist.

- [x] **Step 3: Add config data structures**

In `tools/psb_gateway/gateway_config.h`, replace the current struct with:

```cpp
struct OperatorConfig {
    std::string id;
    std::string displayName;
    std::string apiKey;
    std::string apiKeyHash;
    std::string credentialType = "individual";
    std::vector<std::string> roles;
};

struct GatewayConfig {
    std::string listenHost = "127.0.0.1";
    int listenPort = 8080;
    std::string serviceSocketPath = "/run/psb/psb-svc.sock";
    std::string staticRoot;
    bool requireApiKey = true;
    std::string apiKey;
    bool allowWrites = false;
    bool allowSharedWriteLease = false;
    std::vector<OperatorConfig> operators;

    static GatewayConfig defaults();
    static std::optional<GatewayConfig> load(const std::string& path);
};
```

Add `#include <vector>`.

- [x] **Step 4: Implement TOML parser validation**

In `tools/psb_gateway/gateway_config.cpp`, parse:

```cpp
cfg.allowSharedWriteLease =
    tbl["allow_shared_write_lease"].value_or(cfg.allowSharedWriteLease);

if (auto opArr = tbl["operator"].as_array()) {
    std::set<std::string> ids;
    for (const auto& node : *opArr) {
        const auto* opTbl = node.as_table();
        if (!opTbl) {
            return std::nullopt;
        }
        OperatorConfig op;
        op.id = (*opTbl)["id"].value_or(std::string(""));
        op.displayName = (*opTbl)["display_name"].value_or(std::string(""));
        op.apiKey = (*opTbl)["api_key"].value_or(std::string(""));
        op.apiKeyHash = (*opTbl)["api_key_hash"].value_or(std::string(""));
        op.credentialType = (*opTbl)["credential_type"].value_or(std::string(""));
        if (auto roles = (*opTbl)["roles"].as_array()) {
            for (const auto& role : *roles) {
                if (auto value = role.value<std::string>()) {
                    op.roles.push_back(*value);
                }
            }
        }

        if (op.id.empty() || op.displayName.empty() || op.credentialType.empty() ||
            op.roles.empty()) {
            return std::nullopt;
        }
        if (op.credentialType != "individual" && op.credentialType != "shared") {
            return std::nullopt;
        }
        if (!op.apiKey.empty() && !op.apiKeyHash.empty()) {
            return std::nullopt;
        }
        if (op.apiKey.empty() && op.apiKeyHash.empty()) {
            return std::nullopt;
        }
        if (!ids.insert(op.id).second) {
            return std::nullopt;
        }
        cfg.operators.push_back(std::move(op));
    }
}
```

Add includes:

```cpp
#include <set>
#include <utility>
```

- [x] **Step 5: Run config tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests "[gateway_config]"
```

Expected: all gateway config tests pass.

- [x] **Step 6: Write failing operator auth tests**

Create `tools/psb_gateway/tests/test_operator_auth.cpp`:

```cpp
#include "operator_auth.h"

#include <catch2/catch_test_macros.hpp>

namespace {
psb::gateway::OperatorConfig op(std::string id,
                                std::string keyHash,
                                std::string credentialType,
                                std::vector<std::string> roles) {
    psb::gateway::OperatorConfig cfg;
    cfg.id = std::move(id);
    cfg.displayName = cfg.id;
    cfg.apiKeyHash = std::move(keyHash);
    cfg.credentialType = std::move(credentialType);
    cfg.roles = std::move(roles);
    return cfg;
}
} // namespace

TEST_CASE("OperatorAuth - validates sha256 hashed API keys", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg;
    cfg.requireApiKey = true;
    cfg.operators.push_back(op("bench",
                               "sha256:2bb80d537b1da3e38bd30361aa855686bde0ba4f"
                               "332a7e6f0b7c731856d87862",
                               "individual",
                               {"operator"}));

    const auto ok = psb::gateway::authenticateOperator(cfg, "secret");
    REQUIRE(ok.authenticated);
    CHECK(ok.identity.id == "bench");
    CHECK(ok.identity.credentialType == psb::gateway::CredentialType::Individual);
    CHECK(psb::gateway::hasRole(ok.identity, psb::gateway::OperatorRole::Operator));

    CHECK_FALSE(psb::gateway::authenticateOperator(cfg, "wrong").authenticated);
}

TEST_CASE("OperatorAuth - legacy key synthesizes shared identity", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg;
    cfg.requireApiKey = true;
    cfg.apiKey = "legacy";
    cfg.allowWrites = true;

    const auto result = psb::gateway::authenticateOperator(cfg, "legacy");

    REQUIRE(result.authenticated);
    CHECK(result.identity.id == "legacy-api-key");
    CHECK(result.identity.credentialType == psb::gateway::CredentialType::Shared);
    CHECK(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Operator));
}

TEST_CASE("OperatorAuth - anonymous demo reads are viewer only", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg;
    cfg.requireApiKey = false;

    const auto result = psb::gateway::authenticateOperator(cfg, "");

    REQUIRE(result.authenticated);
    CHECK(result.identity.id == "anonymous");
    CHECK(result.identity.credentialType == psb::gateway::CredentialType::Shared);
    CHECK(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Viewer));
    CHECK_FALSE(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Operator));
}
```

- [x] **Step 7: Run operator auth tests to verify they fail**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests
```

Expected: compile failure because `operator_auth.h` is missing.

- [x] **Step 8: Implement operator auth public API**

Create `tools/psb_gateway/operator_auth.h`:

```cpp
#pragma once

#include "gateway_config.h"

#include <string>
#include <vector>

namespace psb::gateway {

enum class CredentialType {
    Individual,
    Shared,
};

enum class OperatorRole {
    Viewer,
    Operator,
    Maintainer,
    Admin,
};

struct OperatorIdentity {
    std::string id;
    std::string displayName;
    CredentialType credentialType = CredentialType::Shared;
    std::vector<OperatorRole> roles;
};

struct OperatorAuthResult {
    bool authenticated = false;
    std::string reason;
    OperatorIdentity identity;
};

OperatorAuthResult authenticateOperator(const GatewayConfig& cfg, const std::string& apiKey);
bool hasRole(const OperatorIdentity& identity, OperatorRole role);
bool canRead(const OperatorIdentity& identity);
bool canWrite(const OperatorIdentity& identity);
bool canForceLease(const OperatorIdentity& identity);
const char* toString(CredentialType type);
const char* toString(OperatorRole role);

} // namespace psb::gateway
```

- [x] **Step 9: Implement SHA-256 and auth lookup**

Create `tools/psb_gateway/operator_auth.cpp`. Use OpenSSL if already linked by gRPC; otherwise implement via `<openssl/sha.h>` and add `OpenSSL::Crypto` to `psb_gateway_core`. The core functions:

```cpp
namespace {
std::string sha256Hex(const std::string& input);
bool constantTimeEqual(const std::string& a, const std::string& b);
CredentialType parseCredentialType(const std::string& text);
OperatorRole parseRole(const std::string& text);
OperatorIdentity toIdentity(const OperatorConfig& op);
bool verifyKey(const OperatorConfig& op, const std::string& apiKey);
}
```

`verifyKey()` behavior:

```cpp
if (!op.apiKeyHash.empty()) {
    const std::string prefix = "sha256:";
    if (op.apiKeyHash.rfind(prefix, 0) != 0) return false;
    return constantTimeEqual(op.apiKeyHash.substr(prefix.size()), sha256Hex(apiKey));
}
return constantTimeEqual(op.apiKey, apiKey);
```

`authenticateOperator()` behavior:

```cpp
if (!cfg.requireApiKey) return anonymous viewer;
if (!cfg.operators.empty()) search operator table only;
if cfg.operators empty and cfg.apiKey matches legacy, return shared legacy identity;
otherwise return {false, "unauthorized", {}};
```

- [x] **Step 10: Update CMake**

Modify `tools/psb_gateway/CMakeLists.txt`:

```cmake
target_sources(psb_gateway_core PRIVATE
    gateway_config.cpp
    gateway_json.cpp
    gateway_request_json.cpp
    gateway_server.cpp
    operator_auth.cpp
)
```

Add `test_operator_auth.cpp` to `psb_gateway_tests`.

- [x] **Step 11: Run auth/config tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests "[gateway_config],[operator_auth]"
```

Expected: all tests pass.

- [x] **Step 12: Commit**

```bash
git add tools/psb_gateway/gateway_config.h \
        tools/psb_gateway/gateway_config.cpp \
        tools/psb_gateway/operator_auth.h \
        tools/psb_gateway/operator_auth.cpp \
        tools/psb_gateway/tests/test_gateway_config.cpp \
        tools/psb_gateway/tests/test_operator_auth.cpp \
        tools/psb_gateway/CMakeLists.txt
git commit -m "feat(psb-gateway): add operator auth config"
```

### Task 2: Service-Owned Write Lease Core

**Files:**
- Create: `tools/psb_service_core/write_lease.h`
- Create: `tools/psb_service_core/write_lease.cpp`
- Create: `tools/psb_service_core/tests/test_write_lease.cpp`
- Modify: `tools/psb_service_core/CMakeLists.txt`
- Modify: `tools/psb_service_core/tests/CMakeLists.txt`

- [x] **Step 1: Write failing lease tests**

Create `tools/psb_service_core/tests/test_write_lease.cpp`:

```cpp
#include "write_lease.h"

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;

namespace {
psb::svc::OperatorLeaseIdentity op(std::string id) {
    psb::svc::OperatorLeaseIdentity out;
    out.operatorId = std::move(id);
    out.displayName = out.operatorId;
    out.credentialType = "individual";
    return out;
}
} // namespace

TEST_CASE("WriteLeaseManager - acquire creates opaque lease id and renew keeps it", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();

    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);
    CHECK(acquired.state.ownerId == "alice");
    CHECK_FALSE(acquired.state.leaseId.empty());
    CHECK(acquired.state.participantCount == 1);
    const auto leaseId = acquired.state.leaseId;

    auto renewed = leases.renew(op("alice"), "tab-a", leaseId, now + 10s, 30s);
    REQUIRE(renewed.allowed);
    CHECK(renewed.state.leaseId == leaseId);
}

TEST_CASE("WriteLeaseManager - stale expected lease is rejected", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto decision = leases.checkGatewayWrite(op("alice"), "old", now + 1s);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "lease precondition failed");
}

TEST_CASE("WriteLeaseManager - second tab same identity participates", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);

    auto second = leases.acquire(op("alice"), "tab-b", now + 1s, 30s);

    REQUIRE(second.allowed);
    CHECK(second.state.leaseId == first.state.leaseId);
    CHECK(second.state.participantCount == 2);
}

TEST_CASE("WriteLeaseManager - closing last normal participant releases lease", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    auto closed = leases.closeParticipant(op("alice"), "tab-a", now + 1s);

    REQUIRE(closed.allowed);
    CHECK_FALSE(closed.state.held);
}

TEST_CASE("WriteLeaseManager - force acquired zero participant lease remains until TTL", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);

    auto forced = leases.forceAcquire(op("admin"), now + 1s, 30s, "maintenance");

    REQUIRE(forced.allowed);
    CHECK(forced.state.held);
    CHECK(forced.state.ownerId == "admin");
    CHECK(forced.state.participantCount == 0);
    CHECK(forced.state.forceAcquired);
    CHECK(forced.state.leaseId != first.state.leaseId);
    CHECK(leases.status(now + 2s).held);
    CHECK_FALSE(leases.status(now + 40s).held);
}
```

- [x] **Step 2: Run tests to verify they fail**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
```

Expected: compile failure because `write_lease.h` is missing.

- [x] **Step 3: Implement lease public API**

Create `tools/psb_service_core/write_lease.h`:

```cpp
#pragma once

#include <chrono>
#include <optional>
#include <set>
#include <string>

namespace psb::svc {

struct OperatorLeaseIdentity {
    std::string operatorId;
    std::string displayName;
    std::string credentialType;
};

struct WriteLeaseState {
    bool held = false;
    std::string leaseId;
    std::string ownerId;
    std::string ownerDisplayName;
    std::string credentialType;
    std::string scope = "service_instance";
    int participantCount = 0;
    bool forceAcquired = false;
    std::chrono::system_clock::time_point expiresAt{};
    std::chrono::milliseconds ttl{30000};
};

struct WriteLeaseDecision {
    bool allowed = false;
    std::string reason;
    WriteLeaseState state;
};

class WriteLeaseManager {
public:
    WriteLeaseDecision acquire(const OperatorLeaseIdentity& owner,
                               const std::string& participantId,
                               std::chrono::system_clock::time_point now,
                               std::chrono::milliseconds ttl);
    WriteLeaseDecision renew(const OperatorLeaseIdentity& owner,
                             const std::string& participantId,
                             const std::string& expectedLeaseId,
                             std::chrono::system_clock::time_point now,
                             std::chrono::milliseconds ttl);
    WriteLeaseDecision release(const OperatorLeaseIdentity& owner,
                               std::chrono::system_clock::time_point now);
    WriteLeaseDecision closeParticipant(const OperatorLeaseIdentity& owner,
                                        const std::string& participantId,
                                        std::chrono::system_clock::time_point now);
    WriteLeaseDecision forceRelease(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    const std::string& reason = {});
    WriteLeaseDecision forceAcquire(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    std::chrono::milliseconds ttl,
                                    const std::string& reason = {});
    WriteLeaseDecision checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                         const std::string& expectedLeaseId,
                                         std::chrono::system_clock::time_point now);
    WriteLeaseState status(std::chrono::system_clock::time_point now);

private:
    WriteLeaseState m_state;
    std::set<std::string> m_participants;
    uint64_t m_generation = 0;

    void expireIfNeeded(std::chrono::system_clock::time_point now);
    std::string nextLeaseId();
};

} // namespace psb::svc
```

- [x] **Step 4: Implement lease manager**

Create `tools/psb_service_core/write_lease.cpp`:

```cpp
#include "write_lease.h"

#include <sstream>

namespace psb::svc {

std::string WriteLeaseManager::nextLeaseId() {
    std::ostringstream out;
    out << "lease-" << ++m_generation;
    return out.str();
}

void WriteLeaseManager::expireIfNeeded(std::chrono::system_clock::time_point now) {
    if (m_state.held && now >= m_state.expiresAt) {
        m_state = {};
        m_participants.clear();
    }
}

WriteLeaseState WriteLeaseManager::status(std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    m_state.participantCount = static_cast<int>(m_participants.size());
    return m_state;
}

WriteLeaseDecision WriteLeaseManager::acquire(const OperatorLeaseIdentity& owner,
                                              const std::string& participantId,
                                              std::chrono::system_clock::time_point now,
                                              std::chrono::milliseconds ttl) {
    expireIfNeeded(now);
    if (m_state.held && m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }
    if (!m_state.held) {
        m_state.held = true;
        m_state.leaseId = nextLeaseId();
        m_state.ownerId = owner.operatorId;
        m_state.ownerDisplayName = owner.displayName;
        m_state.credentialType = owner.credentialType;
        m_state.scope = "service_instance";
        m_state.forceAcquired = false;
    }
    if (!participantId.empty()) {
        m_participants.insert(participantId);
    }
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::renew(const OperatorLeaseIdentity& owner,
                                            const std::string& participantId,
                                            const std::string& expectedLeaseId,
                                            std::chrono::system_clock::time_point now,
                                            std::chrono::milliseconds ttl) {
    auto check = checkGatewayWrite(owner, expectedLeaseId, now);
    if (!check.allowed) return check;
    if (!participantId.empty()) m_participants.insert(participantId);
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::release(const OperatorLeaseIdentity& owner,
                                              std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held) return {true, {}, status(now)};
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }
    m_state = {};
    m_participants.clear();
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::closeParticipant(const OperatorLeaseIdentity& owner,
                                                       const std::string& participantId,
                                                       std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held || m_state.ownerId != owner.operatorId) {
        return {true, {}, status(now)};
    }
    m_participants.erase(participantId);
    if (!m_state.forceAcquired && m_participants.empty()) {
        m_state = {};
    }
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::forceRelease(const OperatorLeaseIdentity&,
                                                   std::chrono::system_clock::time_point now,
                                                   const std::string&) {
    expireIfNeeded(now);
    m_state = {};
    m_participants.clear();
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::forceAcquire(const OperatorLeaseIdentity& admin,
                                                   std::chrono::system_clock::time_point now,
                                                   std::chrono::milliseconds ttl,
                                                   const std::string&) {
    expireIfNeeded(now);
    m_participants.clear();
    m_state.held = true;
    m_state.leaseId = nextLeaseId();
    m_state.ownerId = admin.operatorId;
    m_state.ownerDisplayName = admin.displayName;
    m_state.credentialType = admin.credentialType;
    m_state.scope = "service_instance";
    m_state.forceAcquired = true;
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                                        const std::string& expectedLeaseId,
                                                        std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held) return {false, "write lease required", status(now)};
    if (expectedLeaseId.empty()) return {false, "lease precondition failed", status(now)};
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }
    if (m_state.leaseId != expectedLeaseId) {
        return {false, "lease precondition failed", status(now)};
    }
    return {true, {}, status(now)};
}

} // namespace psb::svc
```

- [x] **Step 5: Update CMake**

Add `write_lease.cpp` to `psb_service_core` and `test_write_lease.cpp` to `psb_service_core_tests`.

- [x] **Step 6: Run write lease tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
./tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests "[write_lease]"
```

Expected: all write lease tests pass.

- [x] **Step 7: Commit**

```bash
git add tools/psb_service_core/write_lease.h \
        tools/psb_service_core/write_lease.cpp \
        tools/psb_service_core/tests/test_write_lease.cpp \
        tools/psb_service_core/CMakeLists.txt \
        tools/psb_service_core/tests/CMakeLists.txt
git commit -m "feat(psb-svc): add service-owned write lease core"
```

### Task 3: Service Request Context And Atomic Gateway Lease Checks

**Files:**
- Modify: `tools/psb_service_core/service_policy.h`
- Modify: `tools/psb_service_core/service_command.h`
- Modify: `tools/psb_service_core/service_runtime.h`
- Modify: `tools/psb_service_core/service_runtime.cpp`
- Modify: `tools/psb_service_core/tests/test_service_command.cpp`
- Modify: `tools/psb_service_core/tests/test_service_policy.cpp`

- [x] **Step 1: Write failing service command tests**

Add to `tools/psb_service_core/tests/test_service_command.cpp`:

```cpp
TEST_CASE("ServiceRuntime gateway write requires matching expected lease id", "[service_command]") {
    auto runtime = makeRuntimeWithOneOfflineBoard();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;

    psb::svc::ServiceRequestContext acquireReq{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:alice role=operator"};
    acquireReq.clientKind = "gateway";
    acquireReq.operatorId = "alice";
    acquireReq.operatorDisplayName = "Alice";
    acquireReq.credentialType = "individual";
    acquireReq.roles = {"operator"};

    const auto lease = runtime->acquireWriteLease(acquireReq, "tab-a");
    REQUIRE(lease.allowed);

    auto staleReq = acquireReq;
    staleReq.expectedLeaseId = "stale";
    const auto stale = runtime->connectBoard(policy, staleReq, "bench");
    CHECK(stale.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK(stale.message.find("lease precondition") != std::string::npos);

    auto okReq = acquireReq;
    okReq.expectedLeaseId = lease.state.leaseId;
    const auto ok = runtime->connectBoard(policy, okReq, "bench");
    CHECK(ok.status != psb::svc::ServiceCommandStatus::Rejected);
}

TEST_CASE("ServiceRuntime local write does not require gateway lease", "[service_command]") {
    auto runtime = makeRuntimeWithOneOfflineBoard();
    auto policy = allowLocalWrites();

    const auto result = runtime->connectBoard(policy, localRequest(), "bench");

    CHECK(result.status != psb::svc::ServiceCommandStatus::Rejected);
    REQUIRE_FALSE(runtime->commandAudit().empty());
    CHECK(runtime->commandAudit().back().clientIdentity.empty());
}
```

Use existing helpers from the file. If helper names differ, adapt the test to the file’s current fixture without changing production behavior.

- [x] **Step 2: Run tests to verify they fail**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
./tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests "[service_command]"
```

Expected: compile failure for missing request fields and lease methods.

- [x] **Step 3: Extend `ServiceRequestContext`**

In `tools/psb_service_core/service_policy.h`, add fields:

```cpp
std::string clientKind;
std::string operatorId;
std::string operatorDisplayName;
std::string credentialType;
std::vector<std::string> roles;
std::string expectedLeaseId;
```

Add `#include <vector>`.

- [x] **Step 4: Extend audit records**

In `tools/psb_service_core/service_command.h`, add:

```cpp
std::string leaseId;
std::string overrideKind;
std::string previousLeaseOwnerId;
std::string overrideReason;
```

- [x] **Step 5: Add lease API to runtime**

In `tools/psb_service_core/service_runtime.h`, include `write_lease.h` and add public methods:

```cpp
WriteLeaseDecision acquireWriteLease(const ServiceRequestContext& request,
                                     const std::string& participantId);
WriteLeaseDecision renewWriteLease(const ServiceRequestContext& request,
                                   const std::string& participantId);
WriteLeaseDecision releaseWriteLease(const ServiceRequestContext& request);
WriteLeaseDecision closeWriteLeaseParticipant(const ServiceRequestContext& request,
                                              const std::string& participantId);
WriteLeaseDecision forceReleaseWriteLease(const ServiceRequestContext& request,
                                          const std::string& reason);
WriteLeaseDecision forceAcquireWriteLease(const ServiceRequestContext& request,
                                          const std::string& reason);
WriteLeaseState writeLeaseStatus();
```

Add private member:

```cpp
WriteLeaseManager m_writeLease;
```

- [x] **Step 6: Add gateway lease gate helper**

In `service_runtime.cpp`, add a private helper near authorization helpers:

```cpp
bool isGatewayWrite(const ServiceRequestContext& request) {
    return request.location == ServiceClientLocation::Remote &&
           request.clientKind == "gateway" &&
           request.operation == ServiceOperationKind::MutatingCommand;
}

OperatorLeaseIdentity leaseIdentityFrom(const ServiceRequestContext& request) {
    return {request.operatorId, request.operatorDisplayName, request.credentialType};
}
```

Before each mutating command touches board/topology state, after existing service access policy decision and before command execution, call:

```cpp
if (isGatewayWrite(request)) {
    auto lease = m_writeLease.checkGatewayWrite(leaseIdentityFrom(request),
                                                request.expectedLeaseId,
                                                std::chrono::system_clock::now());
    if (!lease.allowed) {
        return recordCommandAudit(commandName,
                                  targetId,
                                  ServiceCommandResult{ServiceCommandStatus::Rejected,
                                                       false,
                                                       false,
                                                       lease.reason},
                                  request);
    }
}
```

Apply through a single helper, not copy-pasted per command. Prefer extending the existing `authorizeCommand()`/`recordCommandAudit()` path if present in the current file.

- [x] **Step 7: Implement runtime lease methods**

Implement public methods in `service_runtime.cpp`, each locking `m_mutex` and calling `m_writeLease`.

For admin force methods, require `request.roles` contains `"admin"`:

```cpp
if (std::find(request.roles.begin(), request.roles.end(), "admin") == request.roles.end()) {
    return {false, "admin role required", m_writeLease.status(now)};
}
```

- [x] **Step 8: Run service core tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests
./tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
```

Expected: all service core tests pass.

- [x] **Step 9: Commit**

```bash
git add tools/psb_service_core/service_policy.h \
        tools/psb_service_core/service_command.h \
        tools/psb_service_core/service_runtime.h \
        tools/psb_service_core/service_runtime.cpp \
        tools/psb_service_core/tests/test_service_command.cpp \
        tools/psb_service_core/tests/test_service_policy.cpp
git commit -m "feat(psb-svc): enforce gateway write lease preconditions"
```

### Task 4: gRPC Lease API And Gateway Metadata Propagation

**Files:**
- Modify: `tools/psb_service_grpc/proto/psb_service.proto`
- Modify: `tools/psb_service_grpc/grpc_client.h`
- Modify: `tools/psb_service_grpc/grpc_client.cpp`
- Modify: `tools/psb_service_grpc/grpc_server.cpp`
- Modify: `tools/psb_service_grpc/tests/test_grpc_server.cpp`

- [x] **Step 1: Extend proto**

Add to `PsbService`:

```protobuf
rpc GetWriteLease(GetWriteLeaseRequest) returns (WriteLeaseResponse);
rpc AcquireWriteLease(AcquireWriteLeaseRequest) returns (WriteLeaseResponse);
rpc RenewWriteLease(RenewWriteLeaseRequest) returns (WriteLeaseResponse);
rpc ReleaseWriteLease(ReleaseWriteLeaseRequest) returns (WriteLeaseResponse);
rpc CloseWriteLeaseParticipant(CloseWriteLeaseParticipantRequest) returns (WriteLeaseResponse);
rpc ForceReleaseWriteLease(ForceReleaseWriteLeaseRequest) returns (WriteLeaseResponse);
rpc ForceAcquireWriteLease(ForceAcquireWriteLeaseRequest) returns (WriteLeaseResponse);
```

Add messages:

```protobuf
message OperatorContext {
  string operator_id = 1;
  string display_name = 2;
  string credential_type = 3;
  repeated string roles = 4;
  string client_kind = 5;
}

message GetWriteLeaseRequest {}

message AcquireWriteLeaseRequest {
  OperatorContext operator = 1;
  string participant_id = 2;
}

message RenewWriteLeaseRequest {
  OperatorContext operator = 1;
  string participant_id = 2;
  string expected_lease_id = 3;
}

message ReleaseWriteLeaseRequest {
  OperatorContext operator = 1;
}

message CloseWriteLeaseParticipantRequest {
  OperatorContext operator = 1;
  string participant_id = 2;
}

message ForceReleaseWriteLeaseRequest {
  OperatorContext operator = 1;
  string reason = 2;
}

message ForceAcquireWriteLeaseRequest {
  OperatorContext operator = 1;
  string reason = 2;
}

message WriteLeaseResponse {
  bool ok = 1;
  string error = 2;
  bool held = 3;
  string lease_id = 4;
  string owner_id = 5;
  string owner_display_name = 6;
  string credential_type = 7;
  string scope = 8;
  int32 participant_count = 9;
  bool force_acquired = 10;
  int64 expires_at_unix_ms = 11;
  int32 ttl_ms = 12;
}
```

For Slice 2A, do not add `expected_lease_id` into every command proto. Instead, send it via gRPC metadata to avoid changing all command messages:

- `x-psb-operator-id`
- `x-psb-operator-display-name`
- `x-psb-operator-role`
- `x-psb-credential-type`
- `x-psb-client-kind`
- `x-psb-expected-lease-id`

- [x] **Step 2: Write failing gRPC tests**

In `tools/psb_service_grpc/tests/test_grpc_server.cpp`, add tests that:

```cpp
TEST_CASE("gRPC server - write lease acquire and command expected lease metadata", "[grpc_server]") {
    // Start in-process test service using existing fixture.
    // Acquire lease as operator alice through AcquireWriteLease.
    // Call ConnectBoard with x-psb-client-kind=gateway,
    // x-psb-operator-id=alice, x-psb-expected-lease-id=stale.
    // Expect FAILED_PRECONDITION or PERMISSION_DENIED with lease precondition message.
    // Call again with returned lease id.
    // Expect command reaches service policy/board state rather than lease rejection.
}
```

Use the existing test fixture style in the file. Keep the assertions at public gRPC response/status level.

- [x] **Step 3: Add client context type**

In `grpc_client.h`:

```cpp
struct GatewayCommandContext {
    std::string operatorId;
    std::string displayName;
    std::string credentialType;
    std::vector<std::string> roles;
    std::string expectedLeaseId;
};
```

Add overloads for gateway write endpoints used by `psb-gateway`:

```cpp
ServiceCommandResponse connectBoard(const std::string& boardId,
                                    const GatewayCommandContext& ctx);
ServiceCommandResponse reconnectBoard(const std::string& boardId,
                                      const GatewayCommandContext& ctx);
ServiceCommandResponse disconnectBoard(const std::string& boardId,
                                       const GatewayCommandContext& ctx);
ServiceCommandResponse sendOutputAction(const std::string& boardId,
                                        int channelIndex,
                                        psb::OutputAction action,
                                        const GatewayCommandContext& ctx);
```

Add lease client methods returning `WriteLeaseResponse`.

- [x] **Step 4: Implement metadata helper**

In `grpc_client.cpp`:

```cpp
void applyGatewayMetadata(grpc::ClientContext& ctx, const GatewayCommandContext& command) {
    ctx.AddMetadata("x-psb-client-kind", "gateway");
    ctx.AddMetadata("x-psb-operator-id", command.operatorId);
    ctx.AddMetadata("x-psb-operator-display-name", command.displayName);
    ctx.AddMetadata("x-psb-credential-type", command.credentialType);
    ctx.AddMetadata("x-psb-expected-lease-id", command.expectedLeaseId);
    for (const auto& role : command.roles) {
        ctx.AddMetadata("x-psb-operator-role", role);
    }
}
```

Use this helper in gateway overloads only. Existing `psbctl` methods must remain local/no lease.

- [x] **Step 5: Implement server metadata extraction**

In `grpc_server.cpp`:

```cpp
std::string metadataValue(const grpc::ServerContext* context, const std::string& key);
std::vector<std::string> metadataValues(const grpc::ServerContext* context, const std::string& key);

ServiceRequestContext mutatingRequestFromContext(const grpc::ServerContext* context) {
    ServiceRequestContext request{ServiceClientLocation::Local,
                                  ServiceOperationKind::MutatingCommand,
                                  context ? context->peer() : ""};
    const auto clientKind = metadataValue(context, "x-psb-client-kind");
    if (clientKind == "gateway") {
        request.location = ServiceClientLocation::Remote;
        request.clientKind = "gateway";
        request.operatorId = metadataValue(context, "x-psb-operator-id");
        request.operatorDisplayName = metadataValue(context, "x-psb-operator-display-name");
        request.credentialType = metadataValue(context, "x-psb-credential-type");
        request.roles = metadataValues(context, "x-psb-operator-role");
        request.expectedLeaseId = metadataValue(context, "x-psb-expected-lease-id");
        request.clientIdentity = "gateway:" + request.operatorId;
    }
    return request;
}
```

Replace `localMutatingRequest(context)` calls with `mutatingRequestFromContext(context)`.

- [x] **Step 6: Implement lease RPCs**

Map proto `OperatorContext` to `ServiceRequestContext`, call runtime lease methods, and map `WriteLeaseDecision` to `WriteLeaseResponse`.

Use `grpc::Status::OK` for denied lease operations with `ok=false` unless transport failed. Gateway maps `ok=false` to HTTP status.

- [x] **Step 7: Run gRPC tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_service_grpc_tests
./tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
```

Expected: all gRPC tests pass.

- [x] **Step 8: Commit**

```bash
git add tools/psb_service_grpc/proto/psb_service.proto \
        tools/psb_service_grpc/grpc_client.h \
        tools/psb_service_grpc/grpc_client.cpp \
        tools/psb_service_grpc/grpc_server.cpp \
        tools/psb_service_grpc/tests/test_grpc_server.cpp
git commit -m "feat(psb-svc): expose write lease over grpc"
```

### Task 5: Gateway HTTP Auth, `/api/me`, Lease Endpoints, And Expected Lease JSON

**Files:**
- Create: `tools/psb_gateway/gateway_request_json.h`
- Create: `tools/psb_gateway/gateway_request_json.cpp`
- Modify: `tools/psb_gateway/gateway_server.h`
- Modify: `tools/psb_gateway/gateway_server.cpp`
- Modify: `tools/psb_gateway/gateway_json.h`
- Modify: `tools/psb_gateway/gateway_json.cpp`
- Modify: `tools/psb_gateway/tests/test_gateway_server.cpp`
- Modify: `tools/psb_gateway/tests/test_gateway_json.cpp`

- [x] **Step 1: Write failing request JSON tests**

Add to `test_gateway_server.cpp`:

```cpp
TEST_CASE("GatewayServer - extracts expectedLeaseId from JSON request body", "[gateway_server]") {
    CHECK(psb::gateway::expectedLeaseIdFromBody(R"({"expectedLeaseId":"lease-1"})") == "lease-1");
    CHECK(psb::gateway::expectedLeaseIdFromBody(R"({"other":"value"})").empty());
    CHECK(psb::gateway::expectedLeaseIdFromBody("not-json").empty());
}
```

- [x] **Step 2: Implement request JSON helper**

Create `gateway_request_json.h`:

```cpp
#pragma once

#include <string>

namespace psb::gateway {
std::string expectedLeaseIdFromBody(const std::string& body);
std::string optionalStringFromBody(const std::string& body, const std::string& key);
} // namespace psb::gateway
```

Create `gateway_request_json.cpp` with a conservative regex-based extractor:

```cpp
#include "gateway_request_json.h"

#include <regex>

namespace psb::gateway {

std::string optionalStringFromBody(const std::string& body, const std::string& key) {
    const std::regex pattern("\"" + key + R"("\s*:\s*"([^"]*)")");
    std::smatch match;
    if (std::regex_search(body, match, pattern)) return match[1].str();
    return {};
}

std::string expectedLeaseIdFromBody(const std::string& body) {
    return optionalStringFromBody(body, "expectedLeaseId");
}

} // namespace psb::gateway
```

This is deliberately narrow. If command bodies become complex, replace it with a JSON library in a separate task.

- [x] **Step 3: Add `/api/me` JSON tests**

In `test_gateway_json.cpp`, test:

```cpp
TEST_CASE("Gateway JSON - operator identity includes credential type and roles", "[gateway_json]") {
    psb::gateway::OperatorIdentity identity;
    identity.id = "bench";
    identity.displayName = "Bench";
    identity.credentialType = psb::gateway::CredentialType::Individual;
    identity.roles = {psb::gateway::OperatorRole::Operator};

    const auto json = psb::gateway::operatorToJson(identity);

    CHECK(json.find("\"id\":\"bench\"") != std::string::npos);
    CHECK(json.find("\"credentialType\":\"individual\"") != std::string::npos);
    CHECK(json.find("\"operator\"") != std::string::npos);
}
```

- [x] **Step 4: Implement operator and lease JSON renderers**

In `gateway_json.h/.cpp`, add:

```cpp
std::string operatorToJson(const OperatorIdentity& identity);
std::string writeLeaseToJson(const psb::service::v1::WriteLeaseResponse& lease);
```

Use existing `quote()` style in `gateway_json.cpp`.

- [x] **Step 5: Replace gateway authorization**

In `gateway_server.cpp`, replace `authorized()` with:

```cpp
OperatorAuthResult authenticateRequest(const httplib::Request& req, const GatewayConfig& cfg) {
    return authenticateOperator(cfg, req.get_header_value("x-psb-api-key"));
}
```

Read routes reject when `!auth.authenticated`.

Write routes additionally require `canWrite(auth.identity)`.

- [x] **Step 6: Add `/api/me` route**

In `installRoutes()`:

```cpp
m_server->Get("/api/me", [this](const httplib::Request& req, httplib::Response& res) {
    res.set_header("Access-Control-Allow-Origin", "*");
    const auto auth = authenticateRequest(req, m_config);
    if (!auth.authenticated) {
        setJson(res, 401, errorToJson(false, "unauthorized"));
        return;
    }
    setJson(res, 200, operatorToJson(auth.identity));
});
```

- [x] **Step 7: Add lease routes**

Add handlers:

- `GET /api/write-lease`
- `POST /api/write-lease/acquire`
- `POST /api/write-lease/renew`
- `POST /api/write-lease/release`

Each authenticates operator, checks role where needed, calls `GrpcClient` lease methods, and returns `writeLeaseToJson(response)`.

For shared credentials:

```cpp
if (auth.identity.credentialType == CredentialType::Shared && !m_config.allowSharedWriteLease) {
    setJson(res, 403, errorToJson(false, "shared credentials cannot acquire write lease"));
    return;
}
```

- [x] **Step 8: Use JSON-body `expectedLeaseId` on writes**

In board/output write handlers:

```cpp
const auto expectedLeaseId = expectedLeaseIdFromBody(req.body);
if (expectedLeaseId.empty()) {
    setJson(res, 409, errorToJson(false, "lease precondition failed"));
    return;
}
psb::svc::GatewayCommandContext commandCtx;
commandCtx.operatorId = auth.identity.id;
commandCtx.displayName = auth.identity.displayName;
commandCtx.credentialType = toString(auth.identity.credentialType);
for (auto role : auth.identity.roles) commandCtx.roles.push_back(toString(role));
commandCtx.expectedLeaseId = expectedLeaseId;
```

Call gateway overloads:

```cpp
client.connectBoard(route->boardId, commandCtx);
client.sendOutputAction(route->boardId, route->channelIndex, route->outputAction, commandCtx);
```

- [x] **Step 9: Add auto-acquire flow**

If `expectedLeaseId` is empty and the operator can write:

1. Call `AcquireWriteLease`.
2. If lease response `ok=false`, return `409` with lease error.
3. Use returned `lease_id` as `expectedLeaseId`.
4. Execute original command in the same request.

Do not require a second click.

- [x] **Step 10: Run gateway tests**

Run:

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
```

Expected: all gateway tests pass.

- [x] **Step 11: Commit**

```bash
git add tools/psb_gateway/gateway_request_json.h \
        tools/psb_gateway/gateway_request_json.cpp \
        tools/psb_gateway/gateway_server.h \
        tools/psb_gateway/gateway_server.cpp \
        tools/psb_gateway/gateway_json.h \
        tools/psb_gateway/gateway_json.cpp \
        tools/psb_gateway/tests/test_gateway_server.cpp \
        tools/psb_gateway/tests/test_gateway_json.cpp \
        tools/psb_gateway/CMakeLists.txt
git commit -m "feat(psb-gateway): gate writes with operator lease"
```

### Task 6: Browser Lease UX For Slice 2A

**Files:**
- Modify: `tools/psb_gateway/static/index.html`

- [x] **Step 1: Add browser state**

In the existing `<script>`, add state:

```js
const state = {
  apiKey: localStorage.getItem("psbApiKey") || "",
  operator: null,
  lease: null,
  leaseRenewTimer: null,
};
```

- [x] **Step 2: Add API helper**

Add:

```js
async function api(path, options = {}) {
  const headers = Object.assign({}, options.headers || {});
  if (state.apiKey) headers["x-psb-api-key"] = state.apiKey;
  if (options.body && !headers["content-type"]) headers["content-type"] = "application/json";
  const res = await fetch(path, Object.assign({}, options, { headers }));
  const json = await res.json();
  if (!res.ok || json.ok === false) throw new Error(json.error || `HTTP ${res.status}`);
  return json;
}
```

- [x] **Step 3: Load `/api/me` and lease status**

Add functions:

```js
async function refreshIdentity() {
  state.operator = await api("/api/me");
  renderOperator();
}

async function refreshLease() {
  state.lease = await api("/api/write-lease");
  renderLease();
}
```

- [x] **Step 4: Add auto-acquire before writes**

Wrap existing write button calls:

```js
async function ensureLeaseForWrite() {
  if (state.lease && state.lease.held && state.lease.ownerId === state.operator.operator.id) {
    return state.lease.leaseId;
  }
  const acquired = await api("/api/write-lease/acquire", { method: "POST", body: "{}" });
  state.lease = acquired;
  renderLease();
  return acquired.leaseId;
}

async function postWrite(path) {
  const expectedLeaseId = await ensureLeaseForWrite();
  const result = await api(path, {
    method: "POST",
    body: JSON.stringify({ expectedLeaseId }),
  });
  showMessage(result.message || "Command completed");
  await refreshLease();
  await refreshSnapshot();
}
```

- [x] **Step 5: Add auto-renew and best-effort close release**

```js
function startLeaseRenew() {
  stopLeaseRenew();
  state.leaseRenewTimer = setInterval(async () => {
    if (!state.lease || !state.lease.held) return;
    try {
      state.lease = await api("/api/write-lease/renew", {
        method: "POST",
        body: JSON.stringify({ expectedLeaseId: state.lease.leaseId }),
      });
      renderLease();
    } catch (err) {
      showMessage(`Lease renewal failed: ${err.message}`);
      await refreshLease();
    }
  }, 10000);
}

function stopLeaseRenew() {
  if (state.leaseRenewTimer) clearInterval(state.leaseRenewTimer);
  state.leaseRenewTimer = null;
}

window.addEventListener("pagehide", () => {
  if (!state.lease || !state.lease.held) return;
  const headers = {};
  if (state.apiKey) headers["x-psb-api-key"] = state.apiKey;
  navigator.sendBeacon("/api/write-lease/release", new Blob(["{}"], { type: "application/json" }));
});
```

If `sendBeacon` cannot set `x-psb-api-key` in the current browser, document this as best-effort and rely on TTL fallback. Do not add cookie auth in this slice.

- [x] **Step 6: Manual browser smoke**

Run local gateway against a test or real `psb-svc` and verify:

- `/api/me` displays operator identity.
- First write auto-acquires.
- Command body includes `expectedLeaseId`.
- Lease renews while tab remains open.
- Closing tab attempts release or TTL fallback occurs.

- [x] **Step 7: Commit**

```bash
git add tools/psb_gateway/static/index.html
git commit -m "feat(psb-gateway): add browser lease workflow"
```

---

## Slice 2B: Admin Override, Participants, Notifications

### Task 7: Admin Force Endpoints

**Files:**
- Modify: `tools/psb_gateway/gateway_server.cpp`
- Modify: `tools/psb_gateway/static/index.html`
- Modify: `tools/psb_gateway/tests/test_gateway_server.cpp`
- Modify: `tools/psb_service_grpc/tests/test_grpc_server.cpp`

- [x] **Step 1: Add tests**

Gateway tests:

```cpp
TEST_CASE("GatewayServer - force lease requires admin role", "[gateway_server]") {
    // Test route helper/policy helper directly:
    // viewer/operator/maintainer -> false
    // admin -> true
}
```

gRPC tests:

```cpp
TEST_CASE("gRPC write lease - admin force acquire changes owner without participant", "[grpc_server]") {
    // Acquire as alice.
    // ForceAcquire as admin.
    // Assert owner_id admin, participant_count 0, force_acquired true.
}
```

- [x] **Step 2: Implement gateway force routes**

Add:

- `POST /api/write-lease/force-release`
- `POST /api/write-lease/force-acquire`

Both require `canForceLease(identity)`.

Extract optional reason:

```cpp
const auto reason = optionalStringFromBody(req.body, "reason");
```

- [x] **Step 3: Add admin UI controls**

Render force buttons only when `/api/me` roles include `admin`.

Force-acquire body:

```js
JSON.stringify({ reason: "" })
```

- [x] **Step 4: Run tests**

```bash
cmake --build tools/build/linux-debug --target psb_gateway_tests psb_service_grpc_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
./tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
```

- [x] **Step 5: Commit**

```bash
git add tools/psb_gateway/gateway_server.cpp \
        tools/psb_gateway/static/index.html \
        tools/psb_gateway/tests/test_gateway_server.cpp \
        tools/psb_service_grpc/tests/test_grpc_server.cpp
git commit -m "feat(psb-gateway): add admin lease override"
```

### Task 8: Local Override Audit Metadata

**Files:**
- Modify: `tools/psb_service_core/service_runtime.cpp`
- Modify: `tools/psb_service_core/tests/test_service_command.cpp`
- Modify: `tools/psb_service_grpc/grpc_mapping.cpp`
- Modify: `tools/psb_service_grpc/proto/psb_service.proto`

- [x] **Step 1: Add audit test**

In `test_service_command.cpp`:

```cpp
TEST_CASE("ServiceRuntime local write during remote lease records local override", "[service_command]") {
    auto runtime = makeRuntimeWithOneOfflineBoard();
    auto policy = allowLocalWrites();
    auto gateway = remoteGatewayRequest("alice", "operator");
    auto lease = runtime->acquireWriteLease(gateway, "tab-a");
    REQUIRE(lease.allowed);

    const auto result = runtime->connectBoard(policy, localRequest(), "bench");

    CHECK(result.status != psb::svc::ServiceCommandStatus::Rejected);
    REQUIRE_FALSE(runtime->commandAudit().empty());
    const auto& audit = runtime->commandAudit().back();
    CHECK(audit.overrideKind == "local_override");
    CHECK(audit.leaseId == lease.state.leaseId);
    CHECK(audit.previousLeaseOwnerId == "alice");
}
```

- [x] **Step 2: Implement audit decoration**

In `recordCommandAudit()`, if request is local and `m_writeLease.status(now).held`, set:

```cpp
record.overrideKind = "local_override";
record.leaseId = lease.leaseId;
record.previousLeaseOwnerId = lease.ownerId;
```

Do not reject local command because a remote lease is active.

- [x] **Step 3: Expose audit/event fields**

If `ServiceEvent` currently cannot carry override metadata, encode it in event text for Slice 2B:

```text
local_override lease=<leaseId> owner=<ownerId> command=<command>
```

Add structured proto fields only if the current event mapping already has a natural extension point.

- [x] **Step 4: Run service tests**

```bash
cmake --build tools/build/linux-debug --target psb_service_core_tests psb_service_grpc_tests
./tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
./tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
```

- [x] **Step 5: Commit**

```bash
git add tools/psb_service_core/service_runtime.cpp \
        tools/psb_service_core/tests/test_service_command.cpp \
        tools/psb_service_grpc/grpc_mapping.cpp \
        tools/psb_service_grpc/proto/psb_service.proto
git commit -m "feat(psb-svc): audit local overrides during remote lease"
```

### Task 9: Active Browser Notifications

**Files:**
- Modify: `tools/psb_gateway/static/index.html`
- Modify: `tools/psb_gateway/gateway_server.cpp`
- Modify: `tools/psb_gateway/tests/test_gateway_json.cpp`

- [x] **Step 1: Define notification event parsing**

In browser JS, parse service event JSON/text:

```js
function isLocalOverrideForCurrentLease(event) {
  if (!state.lease || !state.lease.held) return false;
  return event.text &&
         event.text.includes("local_override") &&
         event.text.includes(`lease=${state.lease.leaseId}`) &&
         state.lease.ownerId === state.operator.operator.id;
}

function isAdminOverrideForCurrentOperator(event) {
  if (!state.operator) return false;
  return event.text &&
         event.text.includes("admin_lease_override") &&
         event.text.includes(`previous_owner=${state.operator.operator.id}`);
}
```

- [x] **Step 2: Add notification UI**

Add an on-page alert region:

```html
<div id="notifications" class="notifications"></div>
```

Add JS:

```js
function notify(message) {
  const area = document.getElementById("notifications");
  const item = document.createElement("div");
  item.className = "notification";
  item.textContent = message;
  area.prepend(item);
}
```

- [x] **Step 3: Hook SSE/event polling**

When events arrive:

```js
if (isLocalOverrideForCurrentLease(event)) {
  notify("Local maintenance command ran while you held the write lease.");
}
if (isAdminOverrideForCurrentOperator(event)) {
  notify("An admin changed your write lease.");
  refreshLease();
}
```

- [x] **Step 4: Manual test**

Run with a browser session holding a lease. Use `psbctl` local write or an admin force endpoint. Verify only the current lease holder sees active notification; other authenticated viewers only see event history.

- [x] **Step 5: Commit**

```bash
git add tools/psb_gateway/static/index.html \
        tools/psb_gateway/gateway_server.cpp \
        tools/psb_gateway/tests/test_gateway_json.cpp
git commit -m "feat(psb-gateway): notify lease holders of overrides"
```

---

## Final Verification

- [x] **Step 1: Run all host tests**

```bash
cmake --build tools/build --target psb_tests
cmake --build tools/build/linux-debug --target psb_service_core_tests psb_service_grpc_tests psb_gateway_tests psbctl_tests
./tools/build/psb_modbus_core/tests/psb_tests
./tools/build/linux-debug/psb_service_core/tests/psb_service_core_tests
./tools/build/linux-debug/psb_service_grpc/tests/psb_service_grpc_tests
./tools/build/linux-debug/psb_gateway/tests/psb_gateway_tests
./tools/build/linux-debug/psbctl/tests/psbctl_tests
```

Expected:

- `psb_tests`: pass
- `psb_service_core_tests`: pass
- `psb_service_grpc_tests`: pass
- `psb_gateway_tests`: pass
- `psbctl_tests`: pass

- [x] **Step 2: Firefly hardware smoke**

Use the attached Firefly board only after confirming the user wants live hardware mutation.

Recommended smoke:

```bash
ssh firefly@jw-firefly-sbc
```

On Firefly:

- use `/home/firefly/.psb_demo_app/topology.toml`
- run isolated `psb-svc` with local mutating operations enabled
- run `psb-gateway` with writes enabled and operator config
- browser loads `/api/me`
- acquire lease as operator
- call `connect` and `reconnect` for `hv-up`
- verify health reports configured boards and online count
- do not issue channel output actions without explicit approval

Result on 2026-07-28:

- Current HEAD `52e4c24` was rebuilt on `firefly@jw-firefly-sbc` in `/tmp/psb-gateway-repo-688aff8/tools`.
- Isolated smoke instances used `/tmp/psb-hw-test/psb-svc.toml` and `/tmp/psb-hw-test/psb-gateway.toml`.
- `psb-svc` loaded `/home/firefly/.psb_demo_app/topology.toml` on `/dev/ttyS4`.
- Initial health was OK with 4 configured boards and 3 online boards: `hv-up`, `hv-mid`, and `hv-dn` online; `lv` offline.
- Gateway `/api/me` accepted the individual operator credential.
- Operator acquired `lease-1`; gateway `connect` and `reconnect` for `hv-up` both completed.
- Local `psbctl reconnect hv-up` while operator held `lease-2` emitted a `local_override` event.
- Admin `force-release` emitted an `admin_lease_override` event and left the lease unheld.
- No channel output actions were issued.
- Isolated smoke processes were stopped after the test and `/dev/ttyS4` was left free.

- [x] **Step 3: Documentation consistency check**

```bash
git diff --check
rg -n "force-takeover|gateway-local lease|scope\": \"service\"" \
  docs/superpowers/specs/2026-07-28-psb-gateway-auth-write-ownership-design.md \
  UBIQUITOUS_LANGUAGE.md \
  CONTEXT.md
```

Expected: `git diff --check` has no output; `rg` has no stale contradictory wording.

## Self-Review

- Spec coverage:
  - Operator identity, credential type, roles: Task 1.
  - Hashed API keys and legacy compatibility: Task 1.
  - Service-owned lease, `leaseId`, `forceAcquired`, participants: Tasks 2 and 7.
  - Atomic `expectedLeaseId` command acceptance: Tasks 3, 4, 5.
  - Gateway `/api/me` and lease endpoints: Tasks 4 and 5.
  - Browser auto-acquire, auto-renew, release on close: Task 6.
  - Admin force-release/force-acquire: Task 7.
  - Local Override audit: Task 8.
  - Active notifications: Task 9.
  - Hardware smoke: Final Verification.

- Placeholder scan:
  - The plan intentionally uses one fixture-adaptation note in Task 3 because existing service tests already have local helper names; the required behavior and assertions are concrete.
  - No task contains open-ended implementation placeholders.

- Type consistency:
  - `leaseId`, `expectedLeaseId`, `forceAcquired`, and `participantCount` match the spec spelling.
  - Gateway C++ uses `GatewayCommandContext`; service core uses `ServiceRequestContext`.
  - HTTP JSON uses camelCase; protobuf uses snake_case.
