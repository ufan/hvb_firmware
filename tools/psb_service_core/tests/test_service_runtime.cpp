#include "service_runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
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
