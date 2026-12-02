#include "service_runtime.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return psb::test::tempPath(name);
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

bool hasEvent(const psb::svc::EventReplay& replay, psb::svc::ServiceEventKind kind) {
    for (const auto& event : replay.events) {
        if (event.kind == kind) {
            return true;
        }
    }
    return false;
}
} // namespace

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
    cfg.instanceId = "lv";
    cfg.topologyPath = tempPath("psb_svc_topology.toml");

    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench-hvb");
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtime = psb::svc::ServiceRuntime::create(cfg);

    REQUIRE(runtime.has_value());
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.serviceInstanceId == "lv");
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].boardId == "bench-hvb");
    CHECK(snapshot.boards[0].state == psb::svc::BoardConnectionState::Offline);
}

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

TEST_CASE("ServiceRuntime topology - replace requires write policy grant", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_replace_denied.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    auto replacement = psb::TopologyConfig::singleBoard("/dev/other", 115200, 2, "other");
    const psb::svc::ServiceAccessPolicy deniedPolicy;
    const auto result = (*runtime)->replaceTopology(deniedPolicy, localRequest(), replacement, false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 1);
    REQUIRE(snapshot.topology.boards.size() == 1);
    CHECK(snapshot.topology.boards[0].boardId == "bench");
}

TEST_CASE("ServiceRuntime topology - replace validates duplicate board nicknames", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_replace_invalid.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    psb::TopologyConfig replacement;
    psb::BusConfig bus;
    bus.name = "bus1";
    bus.port = "/dev/does-not-exist";
    bus.boards.push_back({"dup", 1, {}});
    bus.boards.push_back({"dup", 2, {}});
    replacement.buses.push_back(bus);

    const auto result = (*runtime)->replaceTopology(allowLocalWrites(), localRequest(), replacement, false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK_FALSE(result.accepted);
    CHECK_FALSE(result.completed);
    CHECK(result.message == "nickname \"dup\" already in use");
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 1);
    REQUIRE(snapshot.topology.boards.size() == 1);
    CHECK(snapshot.topology.boards[0].boardId == "bench");
}

TEST_CASE("ServiceRuntime topology - replace persists topology and increments revision", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_replace_persist.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    auto replacement = psb::TopologyConfig::singleBoard("/dev/other", 115200, 2, "other");
    const auto result = (*runtime)->replaceTopology(allowLocalWrites(), localRequest(), replacement, true);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(result.accepted);
    CHECK(result.completed);
    CHECK(result.message == "topology replaced");
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 2);
    REQUIRE(snapshot.topology.boards.size() == 1);
    CHECK(snapshot.topology.boards[0].boardId == "other");

    auto loaded = psb::TopologyConfig::load(cfg.topologyPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->buses.size() == 1);
    REQUIRE(loaded->buses[0].boards.size() == 1);
    CHECK(loaded->buses[0].boards[0].nickname == "other");

    const auto replay = (*runtime)->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandAccepted));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::TopologyLoaded));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::CommandFinished));
}

TEST_CASE("ServiceRuntime topology - replace attempts to connect new boards when service is running", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_replace_started.toml");
    cfg.connectTimeoutMs = 1;
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());
    (*runtime)->start();

    auto replacement = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 2, "other");
    const auto result = (*runtime)->replaceTopology(allowLocalWrites(), localRequest(), replacement, false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].boardId == "other");
    CHECK(snapshot.boards[0].state == psb::svc::BoardConnectionState::Offline);
    CHECK_FALSE(snapshot.boards[0].lastError.empty());

    const auto replay = (*runtime)->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardConnecting));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardOffline));
    (*runtime)->stop();
}

TEST_CASE("ServiceRuntime topology - rename board updates group references and emits rename event", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_rename_board.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    topo.groups.push_back({"load", {{"bench", 0, "main"}}});
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto result = (*runtime)->renameBoard(allowLocalWrites(), localRequest(), "bench", "supply", true);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(result.accepted);
    CHECK(result.completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 2);
    REQUIRE(snapshot.topology.boards.size() == 1);
    CHECK(snapshot.topology.boards[0].boardId == "supply");
    REQUIRE(snapshot.topology.groups.size() == 1);
    REQUIRE(snapshot.topology.groups[0].channels.size() == 1);
    CHECK(snapshot.topology.groups[0].channels[0].boardId == "supply");

    const auto replay = (*runtime)->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::BoardRenamed));

    auto loaded = psb::TopologyConfig::load(cfg.topologyPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->groups.size() == 1);
    REQUIRE(loaded->groups[0].channels.size() == 1);
    CHECK(loaded->groups[0].channels[0].boardNickname == "supply");
}

TEST_CASE("ServiceRuntime topology - rename group and channel alias update external IDs", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_rename_group_channel.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    topo.groups.push_back({"load", {{"bench", 0, "main"}}});
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto groupResult = (*runtime)->renameGroup(allowLocalWrites(), localRequest(), "load", "bias", false);
    const auto channelResult = (*runtime)->renameGroupChannel(allowLocalWrites(),
                                                             localRequest(),
                                                             "bias",
                                                             "main",
                                                             "aux",
                                                             false);

    CHECK(groupResult.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(channelResult.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 3);
    REQUIRE(snapshot.topology.groups.size() == 1);
    CHECK(snapshot.topology.groups[0].groupId == "bias");
    REQUIRE(snapshot.topology.groups[0].channels.size() == 1);
    CHECK(snapshot.topology.groups[0].channels[0].alias == "aux");
    CHECK(snapshot.topology.groups[0].channels[0].groupChannelId == "bias/aux");

    const auto replay = (*runtime)->events().replayAfter(0);
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::GroupRenamed));
    CHECK(hasEvent(replay, psb::svc::ServiceEventKind::GroupChannelRenamed));
}

TEST_CASE("ServiceRuntime topology - add group channel validates and publishes topology", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_add_group_channel.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto groupResult = (*runtime)->addGroup(allowLocalWrites(), localRequest(), "load", false);
    const auto channelResult = (*runtime)->addGroupChannel(allowLocalWrites(),
                                                          localRequest(),
                                                          "load",
                                                          "bench",
                                                          0,
                                                          "main",
                                                          false);

    CHECK(groupResult.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(channelResult.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 3);
    REQUIRE(snapshot.topology.groups.size() == 1);
    CHECK(snapshot.topology.groups[0].groupId == "load");
    REQUIRE(snapshot.topology.groups[0].channels.size() == 1);
    CHECK(snapshot.topology.groups[0].channels[0].groupChannelId == "load/main");
    CHECK(snapshot.topology.groups[0].channels[0].boardId == "bench");
}

TEST_CASE("ServiceRuntime topology - remove board deletes group references to that board", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_remove_board.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    topo.groups.push_back({"load", {{"bench", 0, "main"}}});
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto result = (*runtime)->removeBoard(allowLocalWrites(), localRequest(), "bench", false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 2);
    CHECK(snapshot.topology.boards.empty());
    REQUIRE(snapshot.topology.groups.size() == 1);
    CHECK(snapshot.topology.groups[0].channels.empty());
}

TEST_CASE("ServiceRuntime topology - add board creates runtime topology entry", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_add_board.toml");
    psb::TopologyConfig topo;
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto result = (*runtime)->addBoard(allowLocalWrites(),
                                             localRequest(),
                                             "bus1",
                                             "/dev/does-not-exist",
                                             115200,
                                             1,
                                             "bench",
                                             false);

    CHECK(result.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 2);
    REQUIRE(snapshot.topology.boards.size() == 1);
    CHECK(snapshot.topology.boards[0].busName == "bus1");
    CHECK(snapshot.topology.boards[0].boardId == "bench");
    CHECK(snapshot.topology.boards[0].port == "/dev/does-not-exist");
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].boardId == "bench");
}

TEST_CASE("ServiceRuntime topology - remove group and group channel publish topology", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_remove_group_channel.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    topo.groups.push_back({"load", {{"bench", 0, "main"}, {"bench", 1, "aux"}}});
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto channelResult = (*runtime)->removeGroupChannel(allowLocalWrites(),
                                                             localRequest(),
                                                             "load",
                                                             "main",
                                                             false);
    const auto groupResult = (*runtime)->removeGroup(allowLocalWrites(), localRequest(), "load", false);

    CHECK(channelResult.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(groupResult.status == psb::svc::ServiceCommandStatus::Completed);
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 3);
    CHECK(snapshot.topology.groups.empty());
}

TEST_CASE("ServiceRuntime topology - save persists current runtime topology without revision bump", "[service_runtime]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_save_topology.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto addResult = (*runtime)->addGroup(allowLocalWrites(), localRequest(), "load", false);
    const auto saveResult = (*runtime)->saveTopology(allowLocalWrites(), localRequest());

    CHECK(addResult.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(saveResult.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(saveResult.message == "topology saved");
    auto snapshot = (*runtime)->snapshot();
    CHECK(snapshot.topologyRevision == 2);

    auto loaded = psb::TopologyConfig::load(cfg.topologyPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->groups.size() == 1);
    CHECK(loaded->groups[0].name == "load");
}

TEST_CASE("ServiceRuntime - setExtEnvPollInterval enforces write gate, audits, and validates range",
          "[service_runtime][ext-env]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_ext_env_interval.toml");
    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    std::vector<psb::svc::ServiceCommandAuditRecord> audited;
    (*runtime)->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& rec) {
        audited.push_back(rec);
    });

    const psb::svc::ServiceAccessPolicy deniedPolicy;
    const auto denied = (*runtime)->setExtEnvPollInterval(deniedPolicy, localRequest(), "bench", 10);
    CHECK(denied.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(denied.accepted);

    const auto missing = (*runtime)->setExtEnvPollInterval(allowLocalWrites(), localRequest(), "missing", 10);
    CHECK(missing.status == psb::svc::ServiceCommandStatus::NotFound);

    const auto outOfRange = (*runtime)->setExtEnvPollInterval(allowLocalWrites(), localRequest(), "bench", 3601);
    CHECK(outOfRange.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(outOfRange.message.find("0..3600") != std::string::npos);

    const auto offline = (*runtime)->setExtEnvPollInterval(allowLocalWrites(), localRequest(), "bench", 10);
    CHECK(offline.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(offline.message == "board offline");

    REQUIRE(audited.size() == 4);
    CHECK(audited[0].command == "set-ext-env-poll-interval");
    CHECK(audited[0].status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK(audited[2].status == psb::svc::ServiceCommandStatus::Failed);
}
