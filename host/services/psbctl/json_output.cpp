// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "json_output.h"

#include "register_map.h"
#include "types.h"

#include <json/json.h>

#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace psb::ctl {
namespace {

std::string writeCompactJson(const Json::Value& value) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, value);
}

Json::Value stringArray(const std::vector<std::string>& values) {
    Json::Value arr(Json::arrayValue);
    for (const auto& v : values) {
        arr.append(v);
    }
    return arr;
}

std::vector<std::string> statusNames(uint32_t flags) {
    std::vector<std::string> names;
    if (flags & psb::ChStatus::OUTPUT_DRIVE_NONZERO) {
        names.push_back("output_drive_nonzero");
    }
    if (flags & psb::ChStatus::OUTPUT_ENABLE_ACTIVE) {
        names.push_back("output_enable_active");
    }
    if (flags & psb::ChStatus::RAMPING_ACTIVE) {
        names.push_back("ramping_active");
    }
    if (flags & psb::ChStatus::ACTIVE_FAULT) {
        names.push_back("active_fault");
    }
    if (flags & psb::ChStatus::FAULT_HISTORY) {
        names.push_back("fault_history");
    }
    if (flags & psb::ChStatus::COOLDOWN_ACTIVE) {
        names.push_back("cooldown_active");
    }
    if (flags & psb::ChStatus::MEASUREMENT_STALE) {
        names.push_back("measurement_stale");
    }
    return names;
}

std::vector<std::string> capabilityNames(uint32_t flags) {
    std::vector<std::string> names;
    if (flags & CH_CAP_OUTPUT_ENABLE) {
        names.push_back("output_enable");
    }
    if (flags & CH_CAP_RAW_OUTPUT_DRIVE) {
        names.push_back("raw_output_drive");
    }
    if (flags & CH_CAP_VOLTAGE_MEASUREMENT) {
        names.push_back("voltage_measurement");
    }
    if (flags & CH_CAP_CURRENT_MEASUREMENT) {
        names.push_back("current_measurement");
    }
    if (flags & CH_CAP_HARDWARE_STATUS) {
        names.push_back("hardware_status");
    }
    return names;
}

std::vector<std::string> systemCapabilityNames(uint32_t flags) {
    std::vector<std::string> names;
    if (flags & psb::SysCap::AUTOMATIC_MODE) {
        names.push_back("automatic_mode");
    }
    if (flags & psb::SysCap::ENV_SENSOR) {
        names.push_back("env_sensor");
    }
    if (flags & psb::SysCap::CALIBRATION_MODE) {
        names.push_back("calibration_mode");
    }
    if (flags & psb::SysCap::EXT_ENV_SENSOR) {
        names.push_back("ext_env_sensor");
    }
    return names;
}

std::vector<std::string> extEnvStatusNames(uint32_t status) {
    std::vector<std::string> names;
    if (status & psb::ExtEnvStatus::PRESENT) {
        names.push_back("present");
    }
    if (status & psb::ExtEnvStatus::VALID) {
        names.push_back("valid");
    }
    if (status & psb::ExtEnvStatus::STALE) {
        names.push_back("stale");
    }
    if (status & psb::ExtEnvStatus::FAULT) {
        names.push_back("fault");
    }
    if (status & psb::ExtEnvStatus::PAUSED) {
        names.push_back("paused");
    }
    return names;
}

const char* boardStateName(psb::service::v1::BoardConnectionState state) {
    switch (state) {
    case psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE:
        return "offline";
    case psb::service::v1::BOARD_CONNECTION_STATE_CONNECTING:
        return "connecting";
    case psb::service::v1::BOARD_CONNECTION_STATE_ONLINE:
        return "online";
    default:
        return "unspecified";
    }
}

const char* operatingModeName(psb::service::v1::OperatingMode mode) {
    switch (mode) {
    case psb::service::v1::OPERATING_MODE_NORMAL:
        return "normal";
    case psb::service::v1::OPERATING_MODE_AUTOMATIC:
        return "automatic";
    case psb::service::v1::OPERATING_MODE_CALIBRATION:
        return "calibration";
    default:
        return "unspecified";
    }
}

const char* eventKindName(psb::service::v1::ServiceEventKind kind) {
    switch (kind) {
    case psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STARTED:
        return "service_started";
    case psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STOPPING:
        return "service_stopping";
    case psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED:
        return "topology_loaded";
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_CONNECTING:
        return "board_connecting";
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE:
        return "board_online";
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_OFFLINE:
        return "board_offline";
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED:
        return "board_snapshot_updated";
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED:
        return "group_snapshot_updated";
    case psb::service::v1::SERVICE_EVENT_KIND_MESSAGE_RECORD:
        return "message_record";
    case psb::service::v1::SERVICE_EVENT_KIND_COMMAND_ACCEPTED:
        return "command_accepted";
    case psb::service::v1::SERVICE_EVENT_KIND_COMMAND_FINISHED:
        return "command_finished";
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_RENAMED:
        return "board_renamed";
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_RENAMED:
        return "group_renamed";
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_CHANNEL_RENAMED:
        return "group_channel_renamed";
    default:
        return "unspecified";
    }
}

const char* commandStatusName(psb::service::v1::ServiceCommandStatus status) {
    switch (status) {
    case psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED:
        return "completed";
    case psb::service::v1::SERVICE_COMMAND_STATUS_REJECTED:
        return "rejected";
    case psb::service::v1::SERVICE_COMMAND_STATUS_NOT_FOUND:
        return "not_found";
    case psb::service::v1::SERVICE_COMMAND_STATUS_FAILED:
        return "failed";
    default:
        return "unspecified";
    }
}

Json::Value extEnvJson(const psb::service::v1::BoardSnapshot& board) {
    const bool supported = board.ext_env_supported();
    const uint16_t status = supported ? static_cast<uint16_t>(board.ext_env_status()) : 0;
    const int16_t tempRaw = static_cast<int16_t>(board.ext_env_temperature_raw());
    const uint16_t humidityRaw = static_cast<uint16_t>(board.ext_env_humidity_raw());
    const uint16_t pressureRaw = static_cast<uint16_t>(board.ext_env_pressure_raw());
    const bool tempValid = supported && psb::isExtEnvTempValid(tempRaw);
    const bool humidityValid = supported && psb::isExtEnvHumidityValid(humidityRaw);
    const bool pressureValid = supported && psb::isExtEnvPressureValid(pressureRaw);

    Json::Value v(Json::objectValue);
    v["supported"] = supported;
    v["present"] = supported && ((status & psb::ExtEnvStatus::PRESENT) != 0);
    v["valid"] = supported && ((status & psb::ExtEnvStatus::VALID) != 0);
    v["stale"] = supported && ((status & psb::ExtEnvStatus::STALE) != 0);
    v["fault"] = supported && ((status & psb::ExtEnvStatus::FAULT) != 0);
    v["paused"] = supported && ((status & psb::ExtEnvStatus::PAUSED) != 0);
    v["statusFlags"] = status;
    v["statusNames"] = stringArray(extEnvStatusNames(status));
    v["temperatureRaw"] = supported ? Json::Value(tempRaw) : Json::Value(Json::nullValue);
    v["humidityRaw"] = supported ? Json::Value(humidityRaw) : Json::Value(Json::nullValue);
    v["pressureRaw"] = supported ? Json::Value(pressureRaw) : Json::Value(Json::nullValue);
    v["temperatureC"] = tempValid ? Json::Value(std::round(static_cast<double>(tempRaw)) / 10.0)
                                   : Json::Value(Json::nullValue);
    v["humidityPct"] = humidityValid
                           ? Json::Value(std::round(static_cast<double>(humidityRaw)) / 10.0)
                           : Json::Value(Json::nullValue);
    v["pressureHpa"] = pressureValid
                           ? Json::Value(std::round(static_cast<double>(pressureRaw)) / 10.0)
                           : Json::Value(Json::nullValue);
    v["pollIntervalSec"] = board.ext_env_poll_interval_sec();
    return v;
}

Json::Value topologyJson(const psb::service::v1::TopologySnapshot& topology) {
    Json::Value v(Json::objectValue);
    v["revision"] = static_cast<Json::UInt64>(topology.revision());
    Json::Value boards(Json::arrayValue);
    for (const auto& board : topology.boards()) {
        Json::Value b(Json::objectValue);
        b["busName"] = board.bus_name();
        b["boardId"] = board.board_id();
        b["port"] = board.port();
        b["baudRate"] = board.baud_rate();
        b["slaveId"] = board.slave_id();
        Json::Value chNames(Json::arrayValue);
        for (const auto& name : board.channel_names()) {
            chNames.append(name);
        }
        b["channelNames"] = std::move(chNames);
        boards.append(std::move(b));
    }
    v["boards"] = std::move(boards);

    Json::Value groups(Json::arrayValue);
    for (const auto& group : topology.groups()) {
        Json::Value g(Json::objectValue);
        g["groupId"] = group.group_id();
        Json::Value chs(Json::arrayValue);
        for (const auto& c : group.channels()) {
            Json::Value ch(Json::objectValue);
            ch["groupChannelId"] = c.group_channel_id();
            ch["alias"] = c.alias();
            ch["boardId"] = c.board_id();
            ch["channelIndex"] = c.channel_index();
            chs.append(std::move(ch));
        }
        g["channels"] = std::move(chs);
        groups.append(std::move(g));
    }
    v["groups"] = std::move(groups);
    return v;
}

Json::Value channelJson(const psb::service::v1::ChannelSnapshot& ch,
                       int16_t voltageUnitExp = -3,
                       int16_t currentUnitExp = -12) {
    Json::Value c(Json::objectValue);
    c["boardId"] = ch.board_id();
    c["channelIndex"] = ch.channel_index();
    c["name"] = ch.name();
    c["capabilityFlags"] = ch.capability_flags();
    c["capabilityNames"] = stringArray(capabilityNames(ch.capability_flags()));
    c["online"] = ch.online();
    c["measuredVoltageRaw"] = ch.measured_voltage_raw();
    c["measuredCurrentRaw"] = ch.measured_current_raw();
    c["measuredVoltageV"] = psb::reg::voltageToV(ch.measured_voltage_raw(), voltageUnitExp);
    c["measuredCurrentA"] = psb::reg::currentToA(ch.measured_current_raw(), currentUnitExp);
    if (ch.has_raw_adc_voltage()) c["rawAdcVoltage"] = ch.raw_adc_voltage();
    if (ch.has_raw_adc_current()) c["rawAdcCurrent"] = ch.raw_adc_current();
    c["targetVoltageRaw"] = ch.target_voltage_raw();
    c["configuredTargetVRaw"] = ch.configured_target_v_raw();
    c["operationalTargetVoltageRaw"] = ch.operational_target_voltage_raw();
    c["statusFlags"] = ch.status_flags();
    c["statusNames"] = stringArray(statusNames(ch.status_flags()));
    c["activeFault"] = ch.active_fault();
    c["faultHistory"] = ch.fault_history();
    return c;
}

Json::Value commandJson(const psb::service::v1::ServiceCommandResponse& resp) {
    Json::Value v(Json::objectValue);
    v["status"] = commandStatusName(resp.status());
    v["accepted"] = resp.accepted();
    v["completed"] = resp.completed();
    v["message"] = resp.message();
    return v;
}

Json::Value retentionJson(const psb::service::v1::RetentionPolicy& policy) {
    Json::Value v(Json::objectValue);
    v["rawRetentionDays"] = policy.raw_retention_days();
    v["rollupRetentionDays"] = policy.rollup_retention_days();
    return v;
}

Json::Value pruneJson(const psb::service::v1::PruneStorageResponse& prune) {
    Json::Value v(Json::objectValue);
    v["ok"] = prune.ok();
    v["error"] = prune.error();
    v["deletedChannelSamples"] = static_cast<Json::Int64>(prune.deleted_channel_samples());
    v["deletedBoardSamples"] = static_cast<Json::Int64>(prune.deleted_board_samples());
    v["deletedRollups"] = static_cast<Json::Int64>(prune.deleted_rollups());
    v["deletedEvents"] = static_cast<Json::Int64>(prune.deleted_events());
    v["prunedAtMs"] = static_cast<Json::Int64>(prune.pruned_at_ms());
    return v;
}

} // namespace

std::string healthToJson(const psb::service::v1::HealthResponse& health) {
    Json::Value v(Json::objectValue);
    v["status"] = health.status();
    v["instanceId"] = health.instance_id();
    v["boardCount"] = health.board_count();
    v["onlineBoardCount"] = health.online_board_count();
    v["topologyRevision"] = static_cast<Json::UInt64>(health.topology_revision());
    v["eventSequence"] = static_cast<Json::UInt64>(health.event_sequence());
    v["serviceApiVersion"] = health.service_api_version();
    Json::Value api(Json::objectValue);
    api["major"] = health.service_api_major();
    api["minor"] = health.service_api_minor();
    api["patch"] = health.service_api_patch();
    api["experimental"] = health.service_api_experimental();
    v["serviceApi"] = std::move(api);
    v["daemonVersion"] = health.daemon_version();
    return writeCompactJson(v);
}

std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology) {
    return writeCompactJson(topologyJson(topology));
}

std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot) {
    Json::Value v(Json::objectValue);
    v["instanceId"] = snapshot.instance_id();
    v["configPath"] = snapshot.config_path();
    v["topologyPath"] = snapshot.topology_path();
    v["topologyRevision"] = static_cast<Json::UInt64>(snapshot.topology_revision());
    v["eventSequence"] = static_cast<Json::UInt64>(snapshot.event_sequence());
    v["oldestEventSequence"] = static_cast<Json::UInt64>(snapshot.oldest_event_sequence());
    v["eventRingCapacity"] = static_cast<Json::UInt64>(snapshot.event_ring_capacity());
    v["topology"] = topologyJson(snapshot.topology());

    std::map<std::string, std::pair<int16_t, int16_t>> unitExpByBoard;
    Json::Value boards(Json::arrayValue);
    for (const auto& board : snapshot.boards()) {
        Json::Value b(Json::objectValue);
        b["boardId"] = board.board_id();
        b["busName"] = board.bus_name();
        b["port"] = board.port();
        b["baudRate"] = board.baud_rate();
        b["slaveId"] = board.slave_id();
        b["state"] = boardStateName(board.state());
        b["lastError"] = board.last_error();
        Json::Value proto(Json::objectValue);
        proto["major"] = board.protocol_major();
        proto["minor"] = board.protocol_minor();
        b["protocol"] = std::move(proto);
        b["variantId"] = board.variant_id();
        b["hwRevision"] = board.hw_revision();
        b["firmwareVersion"] = board.firmware_version();
        b["systemCapabilityFlags"] = board.system_capability_flags();
        b["systemCapabilityNames"] =
            stringArray(systemCapabilityNames(board.system_capability_flags()));
        b["supportedChannels"] = board.supported_channels();
        b["activeChannelMask"] = board.active_channel_mask();
        b["boardTemperatureRaw"] = board.board_temperature_raw();
        b["boardHumidityRaw"] = board.board_humidity_raw();
        b["uptimeSeconds"] = board.uptime_seconds();
        b["activeOperatingMode"] = operatingModeName(board.active_operating_mode());
        b["systemStatusFlags"] = board.system_status_flags();
        b["faultCauseFlags"] = board.fault_cause_flags();
        b["voltageUnitExponent"] = board.has_voltage_unit_exponent()
            ? board.voltage_unit_exponent()
            : ((board.protocol_major() > 0 && board.protocol_major() < 4) ? -1 : -3);
        b["currentUnitExponent"] = board.current_unit_exponent();
        b["extEnv"] = extEnvJson(board);

        Json::Value chs(Json::arrayValue);
        const int16_t vUnitExp = static_cast<int16_t>(b["voltageUnitExponent"].asInt());
        const int16_t unitExp = static_cast<int16_t>(board.current_unit_exponent());
        unitExpByBoard[board.board_id()] = {vUnitExp, unitExp};
        for (const auto& ch : board.channels()) {
            chs.append(channelJson(ch, vUnitExp, unitExp));
        }
        b["channels"] = std::move(chs);
        boards.append(std::move(b));
    }
    v["boards"] = std::move(boards);

    Json::Value groups(Json::arrayValue);
    for (const auto& group : snapshot.groups()) {
        Json::Value g(Json::objectValue);
        g["groupId"] = group.group_id();
        Json::Value chs(Json::arrayValue);
        for (const auto& c : group.channels()) {
            Json::Value ch(Json::objectValue);
            ch["groupChannelId"] = c.group_channel_id();
            ch["alias"] = c.alias();
            ch["boardId"] = c.board_id();
            ch["channelIndex"] = c.channel_index();
            ch["backingOnline"] = c.backing_online();
            const auto expIt = unitExpByBoard.find(c.board_id());
            const int16_t gVExp = (expIt != unitExpByBoard.end()) ? expIt->second.first : -3;
            const int16_t gIExp = (expIt != unitExpByBoard.end()) ? expIt->second.second : -12;
            ch["projectedChannel"] = channelJson(c.projected_channel(), gVExp, gIExp);
            chs.append(std::move(ch));
        }
        g["channels"] = std::move(chs);
        groups.append(std::move(g));
    }
    v["groups"] = std::move(groups);

    return writeCompactJson(v);
}

std::string eventsToJson(const std::vector<psb::service::v1::ServiceEvent>& events) {
    Json::Value v(Json::objectValue);
    Json::Value arr(Json::arrayValue);
    for (const auto& ev : events) {
        Json::Value item(Json::objectValue);
        item["sequence"] = static_cast<Json::UInt64>(ev.sequence());
        item["kind"] = eventKindName(ev.kind());
        item["source"] = ev.source();
        item["text"] = ev.text();
        item["timestampUnixMs"] = static_cast<Json::Int64>(ev.timestamp_unix_ms());
        arr.append(std::move(item));
    }
    v["events"] = std::move(arr);
    return writeCompactJson(v);
}

std::string commandToJson(const psb::service::v1::ServiceCommandResponse& resp) {
    return writeCompactJson(commandJson(resp));
}

std::string allOffToJson(const psb::service::v1::AllOutputsOffResponse& resp) {
    Json::Value v(Json::objectValue);
    v["allOk"] = resp.all_ok();
    Json::Value items(Json::arrayValue);
    for (const auto& item : resp.items()) {
        Json::Value entry(Json::objectValue);
        entry["boardId"] = item.board_id();
        entry["channelIndex"] = item.channel_index();
        entry["result"] = commandJson(item.result());
        items.append(std::move(entry));
    }
    v["items"] = std::move(items);
    return writeCompactJson(v);
}

std::string serialPortsToJson(const psb::service::v1::ListSerialPortsResponse& resp) {
    Json::Value v(Json::objectValue);
    Json::Value ports(Json::arrayValue);
    for (const auto& p : resp.ports()) {
        Json::Value entry(Json::objectValue);
        entry["port"] = p.port();
        entry["inUse"] = p.in_use();
        entry["busName"] = p.bus_name();
        entry["baudRate"] = p.baud_rate();
        ports.append(std::move(entry));
    }
    v["ports"] = std::move(ports);
    Json::Value bauds(Json::arrayValue);
    for (int baud : resp.available_baud_rates()) {
        bauds.append(baud);
    }
    v["availableBaudRates"] = std::move(bauds);
    return writeCompactJson(v);
}

std::string serialScanToJson(const psb::service::v1::ScanSerialPortResponse& resp) {
    Json::Value v(Json::objectValue);
    v["ok"] = resp.ok();
    v["error"] = resp.error();
    Json::Value discovered(Json::arrayValue);
    for (const auto& d : resp.discovered()) {
        Json::Value item(Json::objectValue);
        item["slaveId"] = d.slave_id();
        item["variantId"] = d.variant_id();
        item["variantName"] = d.variant_name();
        item["hwRevision"] = d.hw_revision();
        item["hwRevisionLabel"] = d.hw_revision_label();
        item["fwVersion"] = d.fw_version();
        item["supportedChannels"] = d.supported_channels();
        discovered.append(std::move(item));
    }
    v["discovered"] = std::move(discovered);
    return writeCompactJson(v);
}

std::string storageHealthToJson(const psb::service::v1::GetStorageHealthResponse& resp) {
    Json::Value v(Json::objectValue);
    v["storeEnabled"] = resp.store_enabled();
    v["sampleCount"] = static_cast<Json::Int64>(resp.sample_count());
    v["dbSizeBytes"] = static_cast<Json::Int64>(resp.db_size_bytes());
    Json::Value influx(Json::objectValue);
    influx["enabled"] = resp.influx().enabled();
    influx["connected"] = resp.influx().connected();
    influx["pushedRows"] = static_cast<Json::Int64>(resp.influx().pushed_rows());
    influx["lagRows"] = static_cast<Json::Int64>(resp.influx().lag_rows());
    influx["lastPushMs"] = static_cast<Json::Int64>(resp.influx().last_push_ms());
    influx["lastError"] = resp.influx().last_error();
    v["influx"] = std::move(influx);
    v["retention"] = retentionJson(resp.retention());
    v["lastPrune"] = pruneJson(resp.last_prune());
    return writeCompactJson(v);
}

std::string retentionToJson(const psb::service::v1::RetentionPolicy& policy,
                            bool ok,
                            const std::string& error) {
    Json::Value v = retentionJson(policy);
    v["ok"] = ok;
    if (!error.empty()) {
        v["error"] = error;
    }
    return writeCompactJson(v);
}

std::string pruneToJson(const psb::service::v1::PruneStorageResponse& prune) {
    return writeCompactJson(pruneJson(prune));
}

} // namespace psb::ctl
