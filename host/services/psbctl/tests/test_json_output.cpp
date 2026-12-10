// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "json_output.h"
#include "psb_service.grpc.pb.h"
#include "types.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <json/json.h>

#include <sstream>
#include <string>

namespace {

Json::Value parseJson(const std::string& raw) {
    Json::CharReaderBuilder builder;
    Json::Value out;
    std::string errs;
    std::istringstream ss(raw);
    REQUIRE(Json::parseFromStream(builder, ss, &out, &errs));
    return out;
}

} // namespace

TEST_CASE("psbctl JSON output - health includes service counters", "[psbctl_json]") {
    psb::service::v1::HealthResponse health;
    health.set_status("ok");
    health.set_instance_id("bench");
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

    const auto j = parseJson(psb::ctl::healthToJson(health));
    CHECK(j["status"] == "ok");
    CHECK(j["instanceId"] == "bench");
    CHECK(j["boardCount"] == 2);
    CHECK(j["onlineBoardCount"] == 1);
    CHECK(j["topologyRevision"] == 9);
    CHECK(j["eventSequence"] == 44);
    CHECK(j["serviceApiVersion"] == "0.13.0-experimental");
    CHECK(j["serviceApi"]["major"] == 0);
    CHECK(j["serviceApi"]["minor"] == 13);
    CHECK(j["serviceApi"]["patch"] == 0);
    CHECK(j["serviceApi"]["experimental"] == true);
    CHECK(j["daemonVersion"] == "v1.2.3");
}

TEST_CASE("psbctl JSON output - snapshot includes board channel and group projection details",
          "[psbctl_json]") {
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

    const auto j = parseJson(psb::ctl::snapshotToJson(snapshot));
    CHECK(j["configPath"] == "/etc/psb/psb-svc.toml");
    REQUIRE(j["boards"].size() == 1);
    const auto& b = j["boards"][0];
    CHECK(b["state"] == "online");
    CHECK(b["protocol"]["major"] == 1);
    CHECK(b["protocol"]["minor"] == 2);
    CHECK(b["variantId"] == 7);
    CHECK(b["firmwareVersion"] == 42);
    CHECK(b["systemCapabilityFlags"] == 7);
    REQUIRE(b["systemCapabilityNames"].size() == 3);
    CHECK(b["systemCapabilityNames"][0] == "automatic_mode");
    CHECK(b["systemCapabilityNames"][1] == "env_sensor");
    CHECK(b["systemCapabilityNames"][2] == "calibration_mode");
    CHECK(b["uptimeSeconds"] == 3661);
    CHECK(b["activeOperatingMode"] == "automatic");
    const auto& c = b["channels"][0];
    CHECK(c["measuredVoltageRaw"] == 1234);
    CHECK(c["measuredCurrentRaw"] == 56);
    CHECK(c["targetVoltageRaw"] == 1200);
    REQUIRE(c["statusNames"].size() == 2);
    CHECK(c["statusNames"][0] == "output_drive_nonzero");
    CHECK(c["statusNames"][1] == "output_enable_active");
    REQUIRE(c["capabilityNames"].size() == 4);
    CHECK(j["groups"][0]["channels"][0]["groupChannelId"] == "bench/main");
    CHECK(j["groups"][0]["channels"][0]["backingOnline"] == true);
}

TEST_CASE("psbctl JSON output - events include sequence kind source and text", "[psbctl_json]") {
    psb::service::v1::ServiceEvent event;
    event.set_sequence(12);
    event.set_kind(psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE);
    event.set_source("hvb1");
    event.set_text("online");

    const auto j = parseJson(psb::ctl::eventsToJson({event}));
    REQUIRE(j["events"].size() == 1);
    CHECK(j["events"][0]["sequence"] == 12);
    CHECK(j["events"][0]["kind"] == "board_online");
    CHECK(j["events"][0]["source"] == "hvb1");
    CHECK(j["events"][0]["text"] == "online");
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

    const auto j = parseJson(psb::ctl::snapshotToJson(snapshot));
    REQUIRE(j["boards"].size() == 2);
    CHECK(j["boards"][0]["systemCapabilityNames"][0] == "automatic_mode");
    CHECK(j["boards"][0]["systemCapabilityNames"][1] == "ext_env_sensor");
    CHECK(j["boards"][0]["extEnv"]["temperatureC"].asDouble() == Catch::Approx(23.4));
    CHECK(j["boards"][0]["extEnv"]["humidityPct"].asDouble() == Catch::Approx(45.2));
    CHECK(j["boards"][0]["extEnv"]["pressureHpa"].asDouble() == Catch::Approx(1013.2));
    CHECK(j["boards"][1]["extEnv"]["fault"] == true);
    CHECK(j["boards"][1]["extEnv"]["paused"] == true);
    CHECK(j["boards"][1]["extEnv"]["temperatureC"].isNull());
}

TEST_CASE("psbctl JSON output - all-off, serial ports/scan, and storage/retention/prune",
          "[psbctl_json]") {
    psb::service::v1::AllOutputsOffResponse offResp;
    offResp.set_all_ok(true);
    auto* item = offResp.add_items();
    item->set_board_id("b1");
    item->set_channel_index(0);
    item->mutable_result()->set_status(psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    item->mutable_result()->set_accepted(true);
    item->mutable_result()->set_completed(true);
    item->mutable_result()->set_message("ok");
    const auto offJson = parseJson(psb::ctl::allOffToJson(offResp));
    CHECK(offJson["allOk"] == true);
    CHECK(offJson["items"][0]["boardId"] == "b1");

    psb::service::v1::ListSerialPortsResponse portsResp;
    auto* port = portsResp.add_ports();
    port->set_port("/dev/ttyUSB0");
    port->set_in_use(true);
    port->set_bus_name("bus-main");
    port->set_baud_rate(115200);
    portsResp.add_available_baud_rates(115200);
    const auto portsJson = parseJson(psb::ctl::serialPortsToJson(portsResp));
    CHECK(portsJson["ports"][0]["port"] == "/dev/ttyUSB0");
    CHECK(portsJson["availableBaudRates"][0] == 115200);

    psb::service::v1::GetStorageHealthResponse sh;
    sh.set_store_enabled(true);
    sh.set_sample_count(42);
    sh.set_db_size_bytes(8192);
    sh.mutable_retention()->set_raw_retention_days(7);
    sh.mutable_retention()->set_rollup_retention_days(90);
    const auto shJson = parseJson(psb::ctl::storageHealthToJson(sh));
    CHECK(shJson["storeEnabled"] == true);
    CHECK(shJson["sampleCount"] == 42);
    CHECK(shJson["retention"]["rawRetentionDays"] == 7);
}
