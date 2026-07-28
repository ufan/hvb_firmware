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

TEST_CASE("Gateway JSON - command projection reports status and message", "[gateway_json]") {
    psb::service::v1::ServiceCommandResponse response;
    response.set_status(psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    response.set_accepted(true);
    response.set_completed(true);
    response.set_message("connected");

    const auto json = psb::gateway::commandToJson(response);

    CHECK(json.find("\"ok\":true") != std::string::npos);
    CHECK(json.find("\"status\":\"completed\"") != std::string::npos);
    CHECK(json.find("\"accepted\":true") != std::string::npos);
    CHECK(json.find("\"completed\":true") != std::string::npos);
    CHECK(json.find("\"message\":\"connected\"") != std::string::npos);
}

TEST_CASE("Gateway JSON - snapshot projection includes board channels", "[gateway_json]") {
    psb::service::v1::ServiceSnapshot snapshot;
    snapshot.set_instance_id("bench");
    snapshot.set_topology_revision(4);
    auto* board = snapshot.add_boards();
    board->set_board_id("hv-up");
    board->set_state(psb::service::v1::BOARD_CONNECTION_STATE_ONLINE);
    board->set_supported_channels(2);
    auto* channel = board->add_channels();
    channel->set_channel_index(1);
    channel->set_name("mesh");
    channel->set_online(true);
    channel->set_measured_voltage_raw(1008);
    channel->set_measured_current_raw(-2);
    channel->set_target_voltage_raw(1000);
    channel->set_status_flags(3);

    const auto json = psb::gateway::snapshotToJson(snapshot);

    CHECK(json.find("\"channels\":[") != std::string::npos);
    CHECK(json.find("\"channelIndex\":1") != std::string::npos);
    CHECK(json.find("\"name\":\"mesh\"") != std::string::npos);
    CHECK(json.find("\"online\":true") != std::string::npos);
    CHECK(json.find("\"measuredVoltageRaw\":1008") != std::string::npos);
    CHECK(json.find("\"measuredCurrentRaw\":-2") != std::string::npos);
    CHECK(json.find("\"targetVoltageRaw\":1000") != std::string::npos);
    CHECK(json.find("\"statusFlags\":3") != std::string::npos);
}
