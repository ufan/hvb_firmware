#include "gateway_config.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
} // namespace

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
