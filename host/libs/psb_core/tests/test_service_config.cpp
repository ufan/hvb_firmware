#include "service_config.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return psb::test::tempPath(name);
}
} // namespace

TEST_CASE("ServiceConfig - defaults match system service paths", "[service_config]") {
    const auto cfg = psb::svc::ServiceConfig::defaults();

    CHECK(cfg.instanceId == "default");
    CHECK(cfg.configPath == "/etc/psb/psb-svc.toml");
    CHECK(cfg.topologyPath == "/etc/psb/topology.toml");
    CHECK(cfg.socketPath == "/run/psb/psb-svc.sock");
    CHECK(cfg.pollIntervalMs == 1000);
    CHECK(cfg.pollFailureOfflineThreshold == 3);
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
    CHECK(loaded->listen.unixSocket == "/run/psb/hv/psb-svc.sock");
}

TEST_CASE("ServiceConfig - loads [listen], [storage], and [influx] sections", "[service_config]") {
    const auto path = tempPath("psb_svc_sections_config.toml");
    {
        std::ofstream file(path);
        file << "instance_id = \"bench\"\n";
        file << "topology_path = \"/tmp/bench-topo.toml\"\n\n";
        file << "[listen]\n";
        file << "unix_socket = \"/tmp/bench.sock\"\n";
        file << "socket_permissions = \"0600\"\n";
        file << "tcp_listen = \"0.0.0.0:50051\"\n";
        file << "allow_insecure_tcp = true\n";
        file << "tls_cert = \"/etc/psb/server.crt\"\n";
        file << "tls_key = \"/etc/psb/server.key\"\n";
        file << "tls_root_certs = \"/etc/psb/ca.crt\"\n";
        file << "require_local_auth = true\n\n";
        file << "[storage]\n";
        file << "sqlite_path = \"/tmp/telemetry.sqlite\"\n";
        file << "raw_retention_days = 14\n";
        file << "rollup_retention_days = 180\n";
        file << "prune_interval_sec = 900\n\n";
        file << "[influx]\n";
        file << "enabled = true\n";
        file << "url = \"http://127.0.0.1:8086\"\n";
        file << "org = \"lab\"\n";
        file << "bucket = \"psb\"\n";
        file << "token = \"tok-123\"\n";
        file << "batch_size = 250\n";
        file << "interval_ms = 500\n";
        file << "request_timeout_sec = 9\n";
    }

    const auto loaded = psb::svc::ServiceConfig::load(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded->socketPath == "/tmp/bench.sock");
    CHECK(loaded->listen.unixSocket == "/tmp/bench.sock");
    CHECK(loaded->listen.socketPermissions == 0600);
    CHECK(loaded->listen.tcpListen == "0.0.0.0:50051");
    CHECK(loaded->listen.allowInsecureTcp);
    CHECK(loaded->listen.tlsCert == "/etc/psb/server.crt");
    CHECK(loaded->listen.tlsKey == "/etc/psb/server.key");
    CHECK(loaded->listen.tlsRootCerts == "/etc/psb/ca.crt");
    CHECK(loaded->listen.requireLocalAuth);

    CHECK(loaded->storage.sqlitePath == "/tmp/telemetry.sqlite");
    CHECK(loaded->storage.rawRetentionDays == 14);
    CHECK(loaded->storage.rollupRetentionDays == 180);
    CHECK(loaded->storage.pruneIntervalSec == 900);

    CHECK(loaded->influx.enabled);
    CHECK(loaded->influx.url == "http://127.0.0.1:8086");
    CHECK(loaded->influx.org == "lab");
    CHECK(loaded->influx.bucket == "psb");
    CHECK(loaded->influx.token == "tok-123");
    CHECK(loaded->influx.batchSize == 250);
    CHECK(loaded->influx.intervalMs == 500);
    CHECK(loaded->influx.requestTimeoutSec == 9);
}

TEST_CASE("ServiceInfluxConfig - save and load round-trip with [influx] section", "[service_config]") {
    const std::string path = psb::test::tempPath("psb_telemetry_push_roundtrip.toml");
    std::filesystem::remove(path);

    psb::svc::ServiceInfluxConfig cfg;
    cfg.enabled = true;
    cfg.url = "http://127.0.0.1:8086";
    cfg.org = "muon-lab";
    cfg.bucket = "hvb-bench";
    cfg.token = "secret-tok-xyz";
    cfg.batchSize = 250;
    cfg.intervalMs = 1500;
    cfg.requestTimeoutSec = 8;

    std::string err;
    REQUIRE(cfg.save(path, &err));
    CHECK(err.empty());

    const auto loaded = psb::svc::ServiceInfluxConfig::load(path, &err);
    REQUIRE(loaded.has_value());
    CHECK(loaded->enabled == true);
    CHECK(loaded->url == "http://127.0.0.1:8086");
    CHECK(loaded->org == "muon-lab");
    CHECK(loaded->bucket == "hvb-bench");
    CHECK(loaded->token == "secret-tok-xyz");
    CHECK(loaded->batchSize == 250);
    CHECK(loaded->intervalMs == 1500);
    CHECK(loaded->requestTimeoutSec == 8);

    std::filesystem::remove(path);
}
