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
