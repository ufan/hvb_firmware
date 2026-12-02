#include "json_output.h"
#include "psb_service.grpc.pb.h"
#include "types.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

TEST_CASE("psbctl JSON output - health includes service counters", "[psbctl_json]") {
    psb::service::v1::HealthResponse health;
    health.set_status("ok");
    health.set_board_count(2);
    health.set_online_board_count(1);
    health.set_topology_revision(9);
    health.set_event_sequence(44);
    health.set_service_api_version("0.13.0-experimental");
    health.set_service_api_major(0);
    health.set_service_api_minor(13);
    health.set_service_api_patch(0);
    health.set_service_api_experimental(true);
    health.set_daemon_version("v1.2.3");

    const std::string json = psb::ctl::healthToJson(health);

    CHECK(json.find("\"status\":\"ok\"") != std::string::npos);
    CHECK(json.find("\"boardCount\":2") != std::string::npos);
    CHECK(json.find("\"onlineBoardCount\":1") != std::string::npos);
    CHECK(json.find("\"topologyRevision\":9") != std::string::npos);
    CHECK(json.find("\"eventSequence\":44") != std::string::npos);
    CHECK(json.find("\"serviceApiVersion\":\"0.13.0-experimental\"") != std::string::npos);
    CHECK(json.find("\"serviceApi\":{\"major\":0,\"minor\":13,\"patch\":0,\"experimental\":true}") != std::string::npos);
    CHECK(json.find("\"daemonVersion\":\"v1.2.3\"") != std::string::npos);
}

TEST_CASE("psbctl JSON output - snapshot includes board channel and group projection details", "[psbctl_json]") {
    psb::service::v1::ServiceSnapshot snapshot;
    snapshot.set_config_path("/etc/psb/psb-svc.toml");
    snapshot.set_topology_path("/etc/psb/topology.toml");
    snapshot.set_topology_revision(5);
    snapshot.set_event_sequence(20);
    snapshot.set_oldest_event_sequence(3);
    snapshot.set_event_ring_capacity(500);

    auto* board = snapshot.add_boards();
    board->set_board_id("hvb1");
    board->set_port("/dev/ttyS4");
    board->set_baud_rate(115200);
    board->set_slave_id(1);
    board->set_state(psb::service::v1::BOARD_CONNECTION_STATE_ONLINE);
    board->set_last_error("");
    board->set_protocol_major(1);
    board->set_protocol_minor(2);
    board->set_variant_id(7);
    board->set_hw_revision(3);
    board->set_firmware_version(42);
    board->set_system_capability_flags(7);
    board->set_supported_channels(2);
    board->set_active_channel_mask(3);
    board->set_board_temperature_raw(254);
    board->set_board_humidity_raw(452);
    board->set_uptime_seconds(3661);
    board->set_active_operating_mode(psb::service::v1::OPERATING_MODE_AUTOMATIC);
    board->set_system_status_flags(5);
    board->set_fault_cause_flags(2);
    board->set_current_unit_exponent(-10);

    auto* channel = board->add_channels();
    channel->set_board_id("hvb1");
    channel->set_channel_index(0);
    channel->set_name("main");
    channel->set_capability_flags(15);
    channel->set_online(true);
    channel->set_measured_voltage_raw(1234);
    channel->set_measured_current_raw(56);
    channel->set_target_voltage_raw(1200);
    channel->set_status_flags(3);

    auto* group = snapshot.add_groups();
    group->set_group_id("bench");
    auto* groupChannel = group->add_channels();
    groupChannel->set_group_channel_id("bench/main");
    groupChannel->set_alias("main");
    groupChannel->set_board_id("hvb1");
    groupChannel->set_channel_index(0);
    groupChannel->set_backing_online(true);
    *groupChannel->mutable_projected_channel() = *channel;

    const std::string json = psb::ctl::snapshotToJson(snapshot);

    CHECK(json.find("\"configPath\":\"/etc/psb/psb-svc.toml\"") != std::string::npos);
    CHECK(json.find("\"state\":\"online\"") != std::string::npos);
    CHECK(json.find("\"protocol\":{\"major\":1,\"minor\":2}") != std::string::npos);
    CHECK(json.find("\"variantId\":7") != std::string::npos);
    CHECK(json.find("\"firmwareVersion\":42") != std::string::npos);
    CHECK(json.find("\"systemCapabilityFlags\":7") != std::string::npos);
    CHECK(json.find("\"systemCapabilityNames\":[\"automatic_mode\",\"env_sensor\",\"calibration_mode\"]") != std::string::npos);
    CHECK(json.find("\"supportedChannels\":2") != std::string::npos);
    CHECK(json.find("\"activeChannelMask\":3") != std::string::npos);
    CHECK(json.find("\"boardTemperatureRaw\":254") != std::string::npos);
    CHECK(json.find("\"boardHumidityRaw\":452") != std::string::npos);
    CHECK(json.find("\"uptimeSeconds\":3661") != std::string::npos);
    CHECK(json.find("\"activeOperatingMode\":\"automatic\"") != std::string::npos);
    CHECK(json.find("\"systemStatusFlags\":5") != std::string::npos);
    CHECK(json.find("\"faultCauseFlags\":2") != std::string::npos);
    CHECK(json.find("\"currentUnitExponent\":-10") != std::string::npos);
    CHECK(json.find("\"measuredVoltageRaw\":1234") != std::string::npos);
    CHECK(json.find("\"measuredCurrentRaw\":56") != std::string::npos);
    CHECK(json.find("\"targetVoltageRaw\":1200") != std::string::npos);
    CHECK(json.find("\"statusFlags\":3") != std::string::npos);
    CHECK(json.find("\"statusNames\":[\"output_drive_nonzero\",\"output_enable_active\"]") != std::string::npos);
    CHECK(json.find("\"capabilityNames\":[\"output_enable\",\"raw_output_drive\",\"voltage_measurement\",\"current_measurement\"]") != std::string::npos);
    CHECK(json.find("\"groupChannelId\":\"bench/main\"") != std::string::npos);
    CHECK(json.find("\"backingOnline\":true") != std::string::npos);
}

TEST_CASE("psbctl JSON output - events include sequence kind source and text", "[psbctl_json]") {
    psb::service::v1::ServiceEvent event;
    event.set_sequence(12);
    event.set_kind(psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE);
    event.set_source("hvb1");
    event.set_text("online");

    const std::string json = psb::ctl::eventsToJson({event});

    CHECK(json.find("\"events\":[") != std::string::npos);
    CHECK(json.find("\"sequence\":12") != std::string::npos);
    CHECK(json.find("\"kind\":\"board_online\"") != std::string::npos);
    CHECK(json.find("\"source\":\"hvb1\"") != std::string::npos);
    CHECK(json.find("\"text\":\"online\"") != std::string::npos);
}

TEST_CASE("psbctl JSON output - snapshot includes extEnv telemetry, capability name, and sentinel nulls",
          "[psbctl_json][ext-env]") {
    psb::service::v1::ServiceSnapshot snapshot;
    auto* b1 = snapshot.add_boards();
    b1->set_board_id("hvb-b");
    b1->set_system_capability_flags(psb::SysCap::AUTOMATIC_MODE | psb::SysCap::EXT_ENV_SENSOR);
    b1->set_ext_env_supported(true);
    b1->set_ext_env_temperature_raw(234);
    b1->set_ext_env_humidity_raw(452);
    b1->set_ext_env_pressure_raw(10132);
    b1->set_ext_env_status(psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID);
    b1->set_ext_env_poll_interval_sec(5);

    auto* b2 = snapshot.add_boards();
    b2->set_board_id("hvb-b-fault");
    b2->set_system_capability_flags(psb::SysCap::EXT_ENV_SENSOR);
    b2->set_ext_env_supported(true);
    b2->set_ext_env_temperature_raw(ENV_TEMP_INVALID_RAW);
    b2->set_ext_env_humidity_raw(ENV_HUMIDITY_INVALID_RAW);
    b2->set_ext_env_pressure_raw(ENV_PRESSURE_INVALID_RAW);
    b2->set_ext_env_status(psb::ExtEnvStatus::FAULT | psb::ExtEnvStatus::PAUSED);
    b2->set_ext_env_poll_interval_sec(0);

    const std::string json = psb::ctl::snapshotToJson(snapshot);
    CHECK(json.find("\"systemCapabilityNames\":[\"automatic_mode\",\"ext_env_sensor\"]") != std::string::npos);
    CHECK(json.find("\"extEnv\":{\"supported\":true,\"present\":true,\"valid\":true,\"stale\":false,\"fault\":false,\"paused\":false,\"statusFlags\":3,\"statusNames\":[\"present\",\"valid\"],\"temperatureRaw\":234,\"humidityRaw\":452,\"pressureRaw\":10132,\"temperatureC\":23.4,\"humidityPct\":45.2,\"pressureHpa\":1013.2,\"pollIntervalSec\":5}") != std::string::npos);
    CHECK(json.find("\"extEnv\":{\"supported\":true,\"present\":false,\"valid\":false,\"stale\":false,\"fault\":true,\"paused\":true,\"statusFlags\":24,\"statusNames\":[\"fault\",\"paused\"],\"temperatureRaw\":-32768,\"humidityRaw\":65535,\"pressureRaw\":65535,\"temperatureC\":null,\"humidityPct\":null,\"pressureHpa\":null,\"pollIntervalSec\":0}") != std::string::npos);
}
