#include "service_core.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <fcntl.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}

std::unique_ptr<psb::svc::ServiceRuntime> makeCommandRuntime() {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_command_topology.toml");
    cfg.connectTimeoutMs = 100;

    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());
    return std::move(*runtime);
}

std::unique_ptr<psb::svc::ServiceRuntime> makeCommandRuntimeWithTopologyPath(const std::string& path) {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = path;

    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());
    return std::move(*runtime);
}

psb::svc::ServiceAccessPolicy allowLocalWrites() {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    return policy;
}

psb::svc::ServiceRequestContext localRequest() {
    return {
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };
}

psb::svc::ServiceRequestContext gatewayRequest() {
    psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:alice role=operator",
    };
    request.clientKind = "gateway";
    request.operatorId = "alice";
    request.operatorDisplayName = "Alice";
    request.credentialType = "individual";
    request.roles = {"operator"};
    return request;
}

psb::svc::ServiceRequestContext adminGatewayRequest() {
    auto request = gatewayRequest();
    request.clientIdentity = "gateway:admin role=admin";
    request.operatorId = "admin";
    request.operatorDisplayName = "Admin";
    request.roles = {"operator", "admin"};
    return request;
}

bool hasEvent(const psb::svc::EventReplay& replay, psb::svc::ServiceEventKind kind) {
    for (const auto& event : replay.events) {
        if (event.kind == kind) {
            return true;
        }
    }
    return false;
}

int eventCount(const psb::svc::EventReplay& replay, psb::svc::ServiceEventKind kind) {
    int count = 0;
    for (const auto& event : replay.events) {
        if (event.kind == kind) {
            ++count;
        }
    }
    return count;
}

bool hasEventTextContaining(const psb::svc::EventReplay& replay,
                            psb::svc::ServiceEventKind kind,
                            const std::vector<std::string>& fragments) {
    for (const auto& event : replay.events) {
        if (event.kind != kind) {
            continue;
        }
        bool matched = true;
        for (const auto& fragment : fragments) {
            matched = matched && event.text.find(fragment) != std::string::npos;
        }
        if (matched) {
            return true;
        }
    }
    return false;
}

void waitForEvent(const psb::svc::ServiceRuntime& runtime, psb::svc::ServiceEventKind kind) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (hasEvent(runtime.events().replayAfter(0), kind)) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    FAIL("timed out waiting for event");
}

class FifoDrainOnFailure {
public:
    FifoDrainOnFailure(std::future<psb::svc::ServiceCommandResult>& future, std::string path)
        : m_future(future),
          m_path(std::move(path)) {}

    ~FifoDrainOnFailure() {
        if (!m_future.valid() || m_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            return;
        }

        const int fd = ::open(m_path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            m_future.wait();
            return;
        }

        char buffer[256];
        while (m_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            while (::read(fd, buffer, sizeof(buffer)) > 0) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (::read(fd, buffer, sizeof(buffer)) > 0) {
        }
        ::close(fd);
    }

    FifoDrainOnFailure(const FifoDrainOnFailure&) = delete;
    FifoDrainOnFailure& operator=(const FifoDrainOnFailure&) = delete;

private:
    std::future<psb::svc::ServiceCommandResult>& m_future;
    std::string m_path;
};

} // namespace

TEST_CASE("ServiceRuntime command - disconnect board emits command lifecycle events", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->disconnectBoard(allowLocalWrites(), localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(result.accepted);
    CHECK(result.completed);
    CHECK(result.message == "board disconnected");
    REQUIRE(runtime->snapshot().boards.size() == 1);
    CHECK(runtime->snapshot().boards[0].state == psb::svc::BoardConnectionState::Offline);

    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandAccepted));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandFinished));
}

TEST_CASE("ServiceRuntime command - disconnect board requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->disconnectBoard(deniedPolicy, localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");

    const auto replay = runtime->events().replayAfter(0);
    CHECK_FALSE(hasEvent(replay, psb::svc::ServiceEventKind::CommandAccepted));
    CHECK_FALSE(hasEvent(replay, psb::svc::ServiceEventKind::CommandFinished));
}

TEST_CASE("ServiceRuntime command - disconnect board reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->disconnectBoard(allowLocalWrites(), localRequest(), "missing");

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - audit sink records rejected and completed summaries", "[service_command]") {
    auto runtime = makeCommandRuntime();
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    const psb::svc::ServiceAccessPolicy deniedPolicy;
    const auto rejected = runtime->connectBoard(deniedPolicy, localRequest(), "bench");
    const auto completed = runtime->disconnectBoard(allowLocalWrites(), localRequest(), "bench");

    CHECK(rejected.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK(completed.status == psb::svc::ServiceCommandStatus::Completed);
    REQUIRE(records.size() == 2);
    CHECK(records[0].command == "connect");
    CHECK(records[0].boardId == "bench");
    CHECK(records[0].status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(records[0].accepted);
    CHECK_FALSE(records[0].completed);
    CHECK(records[0].message == "mutating operations are disabled");
    CHECK(records[1].command == "disconnect");
    CHECK(records[1].boardId == "bench");
    CHECK(records[1].status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(records[1].accepted);
    CHECK(records[1].completed);
    CHECK(records[1].message == "board disconnected");
}

TEST_CASE("ServiceRuntime command - audit sink records client identity", "[service_command]") {
    auto runtime = makeCommandRuntime();
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    auto request = localRequest();
    request.clientIdentity = "unix:/tmp/psb-svc.sock";

    const auto result = runtime->disconnectBoard(allowLocalWrites(), request, "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    REQUIRE(records.size() == 1);
    CHECK(records[0].clientIdentity == "unix:/tmp/psb-svc.sock");
}

TEST_CASE("ServiceRuntime gateway write requires matching expected lease id", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    auto acquireReq = gatewayRequest();
    const auto acquired = runtime->acquireWriteLease(acquireReq, "tab-a");
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);

    auto staleReq = gatewayRequest();
    staleReq.expectedLeaseId = "stale";
    const auto stale = runtime->connectBoard(policy, staleReq, "bench");

    CHECK(stale.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(stale.accepted);
    CHECK_FALSE(stale.completed);
    CHECK(stale.message.find("lease precondition") != std::string::npos);
    REQUIRE(records.size() == 1);
    CHECK(records.back().leaseId == "stale");
    CHECK_FALSE(hasEvent(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted));

    auto okReq = gatewayRequest();
    okReq.expectedLeaseId = acquired.state.leaseId;
    const auto ok = runtime->connectBoard(policy, okReq, "bench");

    CHECK(ok.status != psb::svc::ServiceCommandStatus::Rejected);
    REQUIRE(records.size() == 2);
    CHECK(records.back().leaseId == acquired.state.leaseId);
    CHECK(records.back().overrideKind.empty());
    CHECK(records.back().previousLeaseOwnerId.empty());
    CHECK(hasEvent(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted));
}

TEST_CASE("ServiceRuntime gateway write without lease is rejected before command acceptance", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;

    const auto result = runtime->connectBoard(policy, gatewayRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK(result.message == "write lease required");
    CHECK_FALSE(hasEvent(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted));
}

TEST_CASE("ServiceRuntime gateway calibration mode checks lease before mode validation", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    auto acquireReq = gatewayRequest();
    const auto acquired = runtime->acquireWriteLease(acquireReq, "tab-a");
    REQUIRE(acquired.allowed);

    auto staleReq = gatewayRequest();
    staleReq.expectedLeaseId = "stale";
    const auto result = runtime->setOperatingMode(policy, staleReq, "bench", psb::OpMode::Calibration);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK(result.message.find("lease precondition") != std::string::npos);
    CHECK(result.message.find("calibration") == std::string::npos);
    CHECK_FALSE(hasEvent(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted));
}

TEST_CASE("ServiceRuntime topology write with stale lease does not change topology", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    auto acquireReq = gatewayRequest();
    const auto acquired = runtime->acquireWriteLease(acquireReq, "tab-a");
    REQUIRE(acquired.allowed);

    auto staleReq = gatewayRequest();
    staleReq.expectedLeaseId = "stale";
    auto replacement = psb::TopologyConfig::singleBoard("/dev/other", 115200, 2, "other");
    const auto before = runtime->snapshot();

    const auto result = runtime->replaceTopology(policy, staleReq, replacement, false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK(result.message.find("lease precondition") != std::string::npos);
    const auto after = runtime->snapshot();
    CHECK(after.topologyRevision == before.topologyRevision);
    REQUIRE(after.topology.boards.size() == 1);
    CHECK(after.topology.boards[0].boardId == "bench");
    CHECK(eventCount(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted) == 0);
}

TEST_CASE("ServiceRuntime topology write checks lease before validating replacement", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    auto acquireReq = gatewayRequest();
    const auto acquired = runtime->acquireWriteLease(acquireReq, "tab-a");
    REQUIRE(acquired.allowed);

    auto staleReq = gatewayRequest();
    staleReq.expectedLeaseId = "stale";
    psb::TopologyConfig invalid;
    psb::BusConfig bus;
    bus.name = "bus1";
    bus.port = "/dev/other";
    bus.boards.push_back({"dup", 1, {}});
    bus.boards.push_back({"dup", 2, {}});
    invalid.buses.push_back(bus);

    const auto result = runtime->replaceTopology(policy, staleReq, invalid, false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK(result.message.find("lease precondition") != std::string::npos);
    CHECK(result.message.find("nickname") == std::string::npos);
    CHECK_FALSE(hasEvent(runtime->events().replayAfter(0), psb::svc::ServiceEventKind::CommandAccepted));
}

TEST_CASE("ServiceRuntime local write does not require gateway lease", "[service_command]") {
    auto runtime = makeCommandRuntime();
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    const auto result = runtime->connectBoard(allowLocalWrites(), localRequest(), "bench");

    CHECK(result.status != psb::svc::ServiceCommandStatus::Rejected);
    REQUIRE_FALSE(records.empty());
    CHECK(records.back().clientIdentity.empty());
    CHECK(records.back().leaseId.empty());
    CHECK(records.back().overrideKind.empty());
    CHECK(records.back().previousLeaseOwnerId.empty());
}

TEST_CASE("ServiceRuntime local write during remote lease records override audit metadata", "[service_command]") {
    auto runtime = makeCommandRuntime();
    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    const auto acquired = runtime->acquireWriteLease(gatewayRequest(), "tab-a");
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);
    REQUIRE(acquired.state.ownerId == "alice");

    const auto result = runtime->disconnectBoard(policy, localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(result.accepted);
    CHECK(result.completed);
    CHECK(result.message == "board disconnected");
    REQUIRE(records.size() == 1);
    const auto& record = records.back();
    CHECK(record.command == "disconnect");
    CHECK(record.boardId == "bench");
    CHECK(record.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(record.accepted);
    CHECK(record.completed);
    CHECK(record.message == "board disconnected");
    CHECK(record.leaseId == acquired.state.leaseId);
    CHECK(record.overrideKind == "local_override");
    CHECK(record.previousLeaseOwnerId == "alice");

    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEventTextContaining(replay,
                                 psb::svc::ServiceEventKind::MessageRecord,
                                 {"local_override",
                                  "lease=" + acquired.state.leaseId,
                                  "owner=alice",
                                  "command=disconnect"}));
}

TEST_CASE("ServiceRuntime local write audit uses override metadata captured at acceptance", "[service_command]") {
    const auto fifoPath = tempPath("psb_svc_command_topology_fifo.toml");
    std::filesystem::remove(fifoPath);
    auto runtime = makeCommandRuntimeWithTopologyPath(fifoPath);
    REQUIRE(::mkfifo(fifoPath.c_str(), 0600) == 0);

    auto policy = allowLocalWrites();
    policy.allowRemoteMutatingOperations = true;
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    const auto acquired = runtime->acquireWriteLease(gatewayRequest(), "tab-a");
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);

    auto save = std::async(std::launch::async, [&] {
        return runtime->saveTopology(policy, localRequest());
    });
    FifoDrainOnFailure drainOnFailure(save, fifoPath);
    waitForEvent(*runtime, psb::svc::ServiceEventKind::CommandAccepted);

    const auto released = runtime->releaseWriteLease(gatewayRequest());
    REQUIRE(released.allowed);
    CHECK_FALSE(released.state.held);

    {
        std::ifstream reader(fifoPath);
        const std::string contents((std::istreambuf_iterator<char>(reader)),
                                   std::istreambuf_iterator<char>());
        CHECK_FALSE(contents.empty());
    }

    const auto result = save.get();
    std::filesystem::remove(fifoPath);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    REQUIRE(records.size() == 1);
    CHECK(records.back().command == "save-topology");
    CHECK(records.back().leaseId == acquired.state.leaseId);
    CHECK(records.back().overrideKind == "local_override");
    CHECK(records.back().previousLeaseOwnerId == "alice");

    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEventTextContaining(replay,
                                 psb::svc::ServiceEventKind::MessageRecord,
                                 {"local_override",
                                  "lease=" + acquired.state.leaseId,
                                  "owner=alice",
                                  "command=save-topology"}));
}

TEST_CASE("ServiceRuntime admin force acquire emits override event for previous lease holder", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto acquired = runtime->acquireWriteLease(gatewayRequest(), "tab-a");
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);
    REQUIRE(acquired.state.ownerId == "alice");

    const auto forced = runtime->forceAcquireWriteLease(adminGatewayRequest(), "maintenance");

    REQUIRE(forced.allowed);
    CHECK(forced.state.held);
    CHECK(forced.state.ownerId == "admin");
    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEventTextContaining(replay,
                                 psb::svc::ServiceEventKind::MessageRecord,
                                 {"admin_lease_override",
                                  "previous_owner=alice",
                                 "lease=" + acquired.state.leaseId}));
}

TEST_CASE("ServiceRuntime admin force release emits override event for previous lease holder", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto acquired = runtime->acquireWriteLease(gatewayRequest(), "tab-a");
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);
    REQUIRE(acquired.state.ownerId == "alice");

    const auto released = runtime->forceReleaseWriteLease(adminGatewayRequest(), "maintenance");

    REQUIRE(released.allowed);
    CHECK_FALSE(released.state.held);
    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEventTextContaining(replay,
                                 psb::svc::ServiceEventKind::MessageRecord,
                                 {"admin_lease_override",
                                  "previous_owner=alice",
                                  "lease=" + acquired.state.leaseId}));
}

TEST_CASE("ServiceRuntime command - connect board requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->connectBoard(deniedPolicy, localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - connect board reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->connectBoard(allowLocalWrites(), localRequest(), "missing");

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - connect failure emits lifecycle events", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->connectBoard(allowLocalWrites(), localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK_FALSE(result.message.empty());
    REQUIRE(runtime->snapshot().boards.size() == 1);
    CHECK(runtime->snapshot().boards[0].state == psb::svc::BoardConnectionState::Offline);

    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandAccepted));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardConnecting));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardOffline));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandFinished));
}

TEST_CASE("ServiceRuntime command - reconnect board requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->reconnectBoard(deniedPolicy, localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - reconnect board reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->reconnectBoard(allowLocalWrites(), localRequest(), "missing");

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - reconnect stops then attempts connect", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->reconnectBoard(allowLocalWrites(), localRequest(), "bench");

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK_FALSE(result.message.empty());
    REQUIRE(runtime->snapshot().boards.size() == 1);
    CHECK(runtime->snapshot().boards[0].state == psb::svc::BoardConnectionState::Offline);

    const auto replay = runtime->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandAccepted));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardConnecting));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardOffline));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandFinished));
}

TEST_CASE("ServiceRuntime command - set operating mode requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->setOperatingMode(deniedPolicy, localRequest(), "bench", psb::OpMode::Normal);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - set operating mode reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->setOperatingMode(allowLocalWrites(), localRequest(), "missing", psb::OpMode::Normal);

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - set operating mode rejects calibration mode", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->setOperatingMode(allowLocalWrites(), localRequest(), "bench", psb::OpMode::Calibration);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "calibration is outside psb-svc");
}

TEST_CASE("ServiceRuntime command - set operating mode fails while board is offline", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->setOperatingMode(allowLocalWrites(), localRequest(), "bench", psb::OpMode::Normal);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board offline");
}

TEST_CASE("ServiceRuntime command - set channel target requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->setConfiguredTargetVoltage(deniedPolicy, localRequest(), "bench", 0, 1234);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - set channel target reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->setConfiguredTargetVoltage(allowLocalWrites(), localRequest(), "missing", 0, 1234);

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - set channel target fails while board is offline", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->setConfiguredTargetVoltage(allowLocalWrites(), localRequest(), "bench", 0, 1234);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board offline");
}

TEST_CASE("ServiceRuntime command - output action requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->sendOutputAction(deniedPolicy,
                                                 localRequest(),
                                                 "bench",
                                                 0,
                                                 psb::OutputAction::Enable);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - output action reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendOutputAction(allowLocalWrites(),
                                                 localRequest(),
                                                 "missing",
                                                 0,
                                                 psb::OutputAction::Enable);

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - output action fails while board is offline", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendOutputAction(allowLocalWrites(),
                                                 localRequest(),
                                                 "bench",
                                                 0,
                                                 psb::OutputAction::Enable);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board offline");
}

TEST_CASE("ServiceRuntime command - channel fault command requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->sendChannelFaultCommand(deniedPolicy,
                                                        localRequest(),
                                                        "bench",
                                                        0,
                                                        psb::ChannelFaultCommand::ClearActiveFaultBlock);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - channel fault command reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendChannelFaultCommand(allowLocalWrites(),
                                                        localRequest(),
                                                        "missing",
                                                        0,
                                                        psb::ChannelFaultCommand::ClearActiveFaultBlock);

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - channel fault command fails while board is offline", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendChannelFaultCommand(allowLocalWrites(),
                                                        localRequest(),
                                                        "bench",
                                                        0,
                                                        psb::ChannelFaultCommand::ClearFaultHistory);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board offline");
}

TEST_CASE("ServiceRuntime command - param action requires write policy grant", "[service_command]") {
    auto runtime = makeCommandRuntime();
    const psb::svc::ServiceAccessPolicy deniedPolicy;

    const auto result = runtime->sendParamAction(deniedPolicy,
                                                localRequest(),
                                                "bench",
                                                std::nullopt,
                                                psb::ParamAction::Save);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "mutating operations are disabled");
}

TEST_CASE("ServiceRuntime command - param action reports unknown board", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendParamAction(allowLocalWrites(),
                                                localRequest(),
                                                "missing",
                                                std::nullopt,
                                                psb::ParamAction::Save);

    CHECK(result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board not found");
}

TEST_CASE("ServiceRuntime command - param action fails while board is offline", "[service_command]") {
    auto runtime = makeCommandRuntime();

    const auto result = runtime->sendParamAction(allowLocalWrites(),
                                                localRequest(),
                                                "bench",
                                                0,
                                                psb::ParamAction::FactoryReset);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "board offline");
}
