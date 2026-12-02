#include "gateway_json.h"
#include "types.h"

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

TEST_CASE("Gateway JSON - operator identity projection includes identity and roles", "[gateway_json]") {
    psb::gateway::OperatorIdentity identity;
    identity.id = "alice";
    identity.displayName = "Alice Operator";
    identity.credentialType = psb::gateway::CredentialType::Individual;
    identity.roles = {psb::gateway::OperatorRole::Viewer, psb::gateway::OperatorRole::Operator};

    const auto json = psb::gateway::operatorToJson(identity);

    CHECK(json.find("\"ok\":true") == std::string::npos);
    CHECK(json.find("\"id\":\"alice\"") != std::string::npos);
    CHECK(json.find("\"displayName\":\"Alice Operator\"") != std::string::npos);
    CHECK(json.find("\"credentialType\":\"individual\"") != std::string::npos);
    CHECK(json.find("\"roles\":[\"viewer\",\"operator\"]") != std::string::npos);
}

TEST_CASE("Gateway JSON - me projection wraps operator identity", "[gateway_json]") {
    psb::gateway::OperatorIdentity identity;
    identity.id = "alice";
    identity.displayName = "Alice Operator";
    identity.credentialType = psb::gateway::CredentialType::Individual;
    identity.roles = {psb::gateway::OperatorRole::Viewer};

    const auto json = psb::gateway::meToJson(identity);

    CHECK(json.find("\"ok\":true") != std::string::npos);
    CHECK(json.find("\"operator\":{") != std::string::npos);
    CHECK(json.find("\"operator\":{\"id\":\"alice\"") != std::string::npos);
    CHECK(json.find("\"displayName\":\"Alice Operator\"") != std::string::npos);
    CHECK(json.find("\"roles\":[\"viewer\"]") != std::string::npos);
}

TEST_CASE("Gateway JSON - write lease projection includes ownership and timing fields", "[gateway_json]") {
    psb::service::v1::WriteLeaseResponse lease;
    lease.set_ok(true);
    lease.set_error("");
    lease.set_held(true);
    lease.set_lease_id("lease-1");
    lease.set_owner_id("alice");
    lease.set_owner_display_name("Alice Operator");
    lease.set_credential_type("individual");
    lease.set_scope("system");
    lease.set_participant_count(2);
    lease.set_force_acquired(true);
    lease.set_expires_at_unix_ms(123456789);
    lease.set_ttl_ms(30000);

    const auto json = psb::gateway::writeLeaseToJson(lease);

    CHECK(json.find("\"ok\":true") != std::string::npos);
    CHECK(json.find("\"error\":\"\"") != std::string::npos);
    CHECK(json.find("\"held\":true") != std::string::npos);
    CHECK(json.find("\"leaseId\":\"lease-1\"") != std::string::npos);
    CHECK(json.find("\"ownerId\":\"alice\"") != std::string::npos);
    CHECK(json.find("\"ownerDisplayName\":\"Alice Operator\"") != std::string::npos);
    CHECK(json.find("\"credentialType\":\"individual\"") != std::string::npos);
    CHECK(json.find("\"scope\":\"system\"") != std::string::npos);
    CHECK(json.find("\"participantCount\":2") != std::string::npos);
    CHECK(json.find("\"forceAcquired\":true") != std::string::npos);
    CHECK(json.find("\"expiresAtUnixMs\":123456789") != std::string::npos);
    CHECK(json.find("\"ttlMs\":30000") != std::string::npos);
}

TEST_CASE("Gateway JSON - board snapshot projects ext_env scaled values and invalid sentinels as null",
          "[gateway_json][ext-env]") {
    psb::service::v1::ServiceSnapshot snapshot;

    // Board 1: supported with valid values
    auto* b1 = snapshot.add_boards();
    b1->set_board_id("hvb-b");
    b1->set_ext_env_supported(true);
    b1->set_ext_env_temperature_raw(234);
    b1->set_ext_env_humidity_raw(452);
    b1->set_ext_env_pressure_raw(10132);
    b1->set_ext_env_status(psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID);
    b1->set_ext_env_poll_interval_sec(5);

    // Board 2: supported but faulted with invalid sentinels
    auto* b2 = snapshot.add_boards();
    b2->set_board_id("hvb-b-fault");
    b2->set_ext_env_supported(true);
    b2->set_ext_env_temperature_raw(ENV_TEMP_INVALID_RAW);
    b2->set_ext_env_humidity_raw(ENV_HUMIDITY_INVALID_RAW);
    b2->set_ext_env_pressure_raw(ENV_PRESSURE_INVALID_RAW);
    b2->set_ext_env_status(psb::ExtEnvStatus::FAULT | psb::ExtEnvStatus::PAUSED);
    b2->set_ext_env_poll_interval_sec(0);

    // Board 3: unsupported (v3.3 / jw_lvb)
    auto* b3 = snapshot.add_boards();
    b3->set_board_id("lvb-1");
    b3->set_ext_env_supported(false);

    const auto json = psb::gateway::snapshotToJson(snapshot);

    CHECK(json.find("\"ext_env\":{\"supported\":true,\"present\":true,\"valid\":true,\"stale\":false,\"fault\":false,\"paused\":false,\"status_mask\":3,\"temperature_raw\":234,\"humidity_raw\":452,\"pressure_raw\":10132,\"temperature_c\":23.4,\"humidity_pct\":45.2,\"pressure_hpa\":1013.2,\"poll_interval_sec\":5}") != std::string::npos);
    CHECK(json.find("\"ext_env\":{\"supported\":true,\"present\":false,\"valid\":false,\"stale\":false,\"fault\":true,\"paused\":true,\"status_mask\":24,\"temperature_raw\":-32768,\"humidity_raw\":65535,\"pressure_raw\":65535,\"temperature_c\":null,\"humidity_pct\":null,\"pressure_hpa\":null,\"poll_interval_sec\":0}") != std::string::npos);
    CHECK(json.find("\"ext_env\":{\"supported\":false,\"present\":false,\"valid\":false,\"stale\":false,\"fault\":false,\"paused\":false,\"status_mask\":0,\"temperature_raw\":null,\"humidity_raw\":null,\"pressure_raw\":null,\"temperature_c\":null,\"humidity_pct\":null,\"pressure_hpa\":null,\"poll_interval_sec\":0}") != std::string::npos);
}
