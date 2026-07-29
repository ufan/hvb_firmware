#include "service_config.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
} // namespace

TEST_CASE("ServiceConfig - defaults match system service paths", "[service_config]") {
    const auto cfg = psb::svc::ServiceConfig::defaults();

    CHECK(cfg.instanceId == "default");
    CHECK(cfg.configPath == "/etc/psb/psb-svc.toml");
    CHECK(cfg.topologyPath == "/etc/psb/topology.toml");
    CHECK(cfg.socketPath == "/run/psb/psb-svc.sock");
    CHECK(cfg.pollIntervalMs == 1000);
    CHECK(cfg.pollTimeoutMs == 300);
    CHECK(cfg.pollFailureOfflineThreshold == 1);
    CHECK(cfg.connectTimeoutMs == 3000);
    CHECK(cfg.eventRingCapacity == 500);
    CHECK_FALSE(cfg.allowLocalMutatingOperations);
    CHECK_FALSE(cfg.allowRemoteMutatingOperations);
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
    out << "poll_timeout_ms = 900\n";
    out << "poll_failure_offline_threshold = 3\n";
    out << "connect_timeout_ms = 1200\n";
    out << "event_ring_capacity = 42\n";
    out << "allow_local_mutating_operations = true\n";
    out << "allow_remote_mutating_operations = false\n";
    out.close();

    auto loaded = psb::svc::ServiceConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->configPath == path);
    CHECK(loaded->topologyPath == "/tmp/topology.toml");
    CHECK(loaded->socketPath == "/tmp/psb-svc.sock");
    CHECK(loaded->pollIntervalMs == 250);
    CHECK(loaded->pollTimeoutMs == 900);
    CHECK(loaded->pollFailureOfflineThreshold == 3);
    CHECK(loaded->connectTimeoutMs == 1200);
    CHECK(loaded->eventRingCapacity == 42);
    CHECK(loaded->allowLocalMutatingOperations);
    CHECK_FALSE(loaded->allowRemoteMutatingOperations);
}

TEST_CASE("ServiceConfig - malformed TOML returns nullopt", "[service_config]") {
    const auto path = tempPath("psb_svc_bad_config.toml");
    std::ofstream(path) << "not = [valid\n";

    auto loaded = psb::svc::ServiceConfig::load(path);

    CHECK_FALSE(loaded.has_value());
}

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
