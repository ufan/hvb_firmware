#include "service_core.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
} // namespace

TEST_CASE("Service core boundary - adapter can consume read-only runtime API", "[service_core]") {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_boundary_topology.toml");

    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtime.has_value());

    const auto version = psb::svc::serviceApiVersion();
    CHECK(version.major == 0);
    CHECK(version.minor == 11);

    const auto capabilities = psb::svc::serviceApiCapabilities();
    CHECK(capabilities.readOnlySnapshotApi);
    CHECK(capabilities.transportIndependentCore);
    CHECK_FALSE(capabilities.calibrationOperations);

    const psb::svc::ServiceAccessPolicy policy;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };
    CHECK_FALSE(psb::svc::authorizeServiceOperation(policy, request).allowed);

    const auto snapshot = (*runtime)->snapshot();
    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].boardId == "bench");
    CHECK(snapshot.boards[0].state == psb::svc::BoardConnectionState::Offline);

    const auto replay = (*runtime)->events().replayAfter(0);
    CHECK(replay.status == psb::svc::EventReplayStatus::Ok);
    CHECK_FALSE(replay.events.empty());
}
