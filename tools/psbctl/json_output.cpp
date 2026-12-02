#include "json_output.h"

#include "types.h"

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace psb::ctl {
namespace {

std::string escapeJson(const std::string& text) {
    std::ostringstream out;
    for (const unsigned char ch : text) {
        switch (ch) {
        case '"':
            out << "\\\"";
            break;
        case '\\':
            out << "\\\\";
            break;
        case '\b':
            out << "\\b";
            break;
        case '\f':
            out << "\\f";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            if (ch < 0x20) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[(ch >> 4) & 0x0f] << hex[ch & 0x0f];
            } else {
                out << ch;
            }
        }
    }
    return out.str();
}

std::string quoted(const std::string& text) {
    return "\"" + escapeJson(text) + "\"";
}

const char* boolText(bool value) {
    return value ? "true" : "false";
}

void appendStringArray(std::ostringstream& out, const std::vector<std::string>& values) {
    out << "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << quoted(values[i]);
    }
    out << "]";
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

void appendScaledOrNull(std::ostringstream& out, bool valid, double value) {
    if (!valid) {
        out << "null";
        return;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", value);
    out << buf;
}

void appendExtEnv(std::ostringstream& out, const psb::service::v1::BoardSnapshot& board) {
    const bool supported = board.ext_env_supported();
    const uint16_t status = supported ? static_cast<uint16_t>(board.ext_env_status()) : 0;
    const int16_t tempRaw = static_cast<int16_t>(board.ext_env_temperature_raw());
    const uint16_t humidityRaw = static_cast<uint16_t>(board.ext_env_humidity_raw());
    const uint16_t pressureRaw = static_cast<uint16_t>(board.ext_env_pressure_raw());
    const bool tempValid = supported && psb::isExtEnvTempValid(tempRaw);
    const bool humidityValid = supported && psb::isExtEnvHumidityValid(humidityRaw);
    const bool pressureValid = supported && psb::isExtEnvPressureValid(pressureRaw);

    out << "{"
        << "\"supported\":" << boolText(supported) << ","
        << "\"present\":" << boolText(supported && ((status & psb::ExtEnvStatus::PRESENT) != 0)) << ","
        << "\"valid\":" << boolText(supported && ((status & psb::ExtEnvStatus::VALID) != 0)) << ","
        << "\"stale\":" << boolText(supported && ((status & psb::ExtEnvStatus::STALE) != 0)) << ","
        << "\"fault\":" << boolText(supported && ((status & psb::ExtEnvStatus::FAULT) != 0)) << ","
        << "\"paused\":" << boolText(supported && ((status & psb::ExtEnvStatus::PAUSED) != 0)) << ","
        << "\"statusFlags\":" << status << ","
        << "\"statusNames\":";
    appendStringArray(out, extEnvStatusNames(status));
    out << ",\"temperatureRaw\":";
    if (supported) { out << tempRaw; } else { out << "null"; }
    out << ",\"humidityRaw\":";
    if (supported) { out << humidityRaw; } else { out << "null"; }
    out << ",\"pressureRaw\":";
    if (supported) { out << pressureRaw; } else { out << "null"; }
    out << ",\"temperatureC\":";
    appendScaledOrNull(out, tempValid, static_cast<double>(tempRaw) * 0.1);
    out << ",\"humidityPct\":";
    appendScaledOrNull(out, humidityValid, static_cast<double>(humidityRaw) * 0.1);
    out << ",\"pressureHpa\":";
    appendScaledOrNull(out, pressureValid, static_cast<double>(pressureRaw) * 0.1);
    out << ",\"pollIntervalSec\":" << (supported ? board.ext_env_poll_interval_sec() : 0u)
        << "}";
}

std::string boardStateName(psb::service::v1::BoardConnectionState state) {
    switch (state) {
    case psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE:
        return "offline";
    case psb::service::v1::BOARD_CONNECTION_STATE_CONNECTING:
        return "connecting";
    case psb::service::v1::BOARD_CONNECTION_STATE_ONLINE:
        return "online";
    case psb::service::v1::BOARD_CONNECTION_STATE_UNSPECIFIED:
        return "unspecified";
    case psb::service::v1::BoardConnectionState_INT_MIN_SENTINEL_DO_NOT_USE_:
    case psb::service::v1::BoardConnectionState_INT_MAX_SENTINEL_DO_NOT_USE_:
        break;
    }
    return "unspecified";
}

std::string operatingModeName(psb::service::v1::OperatingMode mode) {
    switch (mode) {
    case psb::service::v1::OPERATING_MODE_NORMAL:
        return "normal";
    case psb::service::v1::OPERATING_MODE_AUTOMATIC:
        return "automatic";
    case psb::service::v1::OPERATING_MODE_CALIBRATION:
        return "calibration";
    case psb::service::v1::OPERATING_MODE_UNSPECIFIED:
        return "unspecified";
    case psb::service::v1::OperatingMode_INT_MIN_SENTINEL_DO_NOT_USE_:
    case psb::service::v1::OperatingMode_INT_MAX_SENTINEL_DO_NOT_USE_:
        break;
    }
    return "unspecified";
}

void appendChannel(std::ostringstream& out,
                   const psb::service::v1::ChannelSnapshot& channel) {
    out << "{"
        << "\"boardId\":" << quoted(channel.board_id()) << ","
        << "\"channelIndex\":" << channel.channel_index() << ","
        << "\"name\":" << quoted(channel.name()) << ","
        << "\"capabilityFlags\":" << channel.capability_flags() << ","
        << "\"online\":" << boolText(channel.online()) << ","
        << "\"measuredVoltageRaw\":" << channel.measured_voltage_raw() << ","
        << "\"measuredCurrentRaw\":" << channel.measured_current_raw() << ","
        << "\"targetVoltageRaw\":" << channel.target_voltage_raw() << ","
        << "\"statusFlags\":" << channel.status_flags() << ","
        << "\"statusNames\":";
    appendStringArray(out, statusNames(channel.status_flags()));
    out << ",\"capabilityNames\":";
    appendStringArray(out, capabilityNames(channel.capability_flags()));
    out
        << "}";
}

void appendTopologyBoard(std::ostringstream& out,
                         const psb::service::v1::TopologyBoard& board) {
    out << "{"
        << "\"busName\":" << quoted(board.bus_name()) << ","
        << "\"boardId\":" << quoted(board.board_id()) << ","
        << "\"port\":" << quoted(board.port()) << ","
        << "\"baudRate\":" << board.baud_rate() << ","
        << "\"slaveId\":" << board.slave_id() << ","
        << "\"channelNames\":[";
    for (int i = 0; i < board.channel_names_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << quoted(board.channel_names(i));
    }
    out << "]}";
}

void appendTopologyGroup(std::ostringstream& out,
                         const psb::service::v1::TopologyGroup& group) {
    out << "{"
        << "\"groupId\":" << quoted(group.group_id()) << ","
        << "\"channels\":[";
    for (int i = 0; i < group.channels_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        const auto& channel = group.channels(i);
        out << "{"
            << "\"groupChannelId\":" << quoted(channel.group_channel_id()) << ","
            << "\"alias\":" << quoted(channel.alias()) << ","
            << "\"boardId\":" << quoted(channel.board_id()) << ","
            << "\"channelIndex\":" << channel.channel_index()
            << "}";
    }
    out << "]}";
}

void appendBoard(std::ostringstream& out,
                 const psb::service::v1::BoardSnapshot& board) {
    out << "{"
        << "\"boardId\":" << quoted(board.board_id()) << ","
        << "\"port\":" << quoted(board.port()) << ","
        << "\"baudRate\":" << board.baud_rate() << ","
        << "\"slaveId\":" << board.slave_id() << ","
        << "\"state\":" << quoted(boardStateName(board.state())) << ","
        << "\"stateCode\":" << static_cast<int>(board.state()) << ","
        << "\"lastError\":" << quoted(board.last_error()) << ","
        << "\"protocol\":{\"major\":" << board.protocol_major()
        << ",\"minor\":" << board.protocol_minor() << "},"
        << "\"variantId\":" << board.variant_id() << ","
        << "\"hwRevision\":" << board.hw_revision() << ","
        << "\"firmwareVersion\":" << board.firmware_version() << ","
        << "\"systemCapabilityFlags\":" << board.system_capability_flags() << ","
        << "\"systemCapabilityNames\":";
    appendStringArray(out, systemCapabilityNames(board.system_capability_flags()));
    out
        << ",\"supportedChannels\":" << board.supported_channels()
        << ",\"activeChannelMask\":" << board.active_channel_mask()
        << ",\"boardTemperatureRaw\":" << board.board_temperature_raw()
        << ",\"boardHumidityRaw\":" << board.board_humidity_raw()
        << ",\"uptimeSeconds\":" << board.uptime_seconds()
        << ",\"activeOperatingMode\":" << quoted(operatingModeName(board.active_operating_mode()))
        << ",\"systemStatusFlags\":" << board.system_status_flags()
        << ",\"faultCauseFlags\":" << board.fault_cause_flags()
        << ",\"currentUnitExponent\":" << board.current_unit_exponent()
        << ",\"extEnv\":";
    appendExtEnv(out, board);
    out << ","
        << "\"channels\":[";
    for (int i = 0; i < board.channels_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        appendChannel(out, board.channels(i));
    }
    out << "]}";
}

void appendGroup(std::ostringstream& out,
                 const psb::service::v1::GroupSnapshot& group) {
    out << "{"
        << "\"groupId\":" << quoted(group.group_id()) << ","
        << "\"channels\":[";
    for (int i = 0; i < group.channels_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        const auto& channel = group.channels(i);
        out << "{"
            << "\"groupChannelId\":" << quoted(channel.group_channel_id()) << ","
            << "\"alias\":" << quoted(channel.alias()) << ","
            << "\"boardId\":" << quoted(channel.board_id()) << ","
            << "\"channelIndex\":" << channel.channel_index() << ","
            << "\"backingOnline\":" << boolText(channel.backing_online()) << ","
            << "\"projectedChannel\":";
        appendChannel(out, channel.projected_channel());
        out << "}";
    }
    out << "]}";
}

std::string eventKindName(psb::service::v1::ServiceEventKind kind) {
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
    case psb::service::v1::SERVICE_EVENT_KIND_UNSPECIFIED:
        return "unspecified";
    case psb::service::v1::ServiceEventKind_INT_MIN_SENTINEL_DO_NOT_USE_:
    case psb::service::v1::ServiceEventKind_INT_MAX_SENTINEL_DO_NOT_USE_:
        break;
    }
    return "unspecified";
}

} // namespace

std::string healthToJson(const psb::service::v1::HealthResponse& health) {
    std::ostringstream out;
    out << "{"
        << "\"status\":" << quoted(health.status()) << ","
        << "\"eventSequence\":" << health.event_sequence() << ","
        << "\"topologyRevision\":" << health.topology_revision() << ","
        << "\"boardCount\":" << health.board_count() << ","
        << "\"onlineBoardCount\":" << health.online_board_count() << ","
        << "\"daemonVersion\":" << quoted(health.daemon_version()) << ","
        << "\"serviceApiVersion\":" << quoted(health.service_api_version()) << ","
        << "\"serviceApi\":{\"major\":" << health.service_api_major()
        << ",\"minor\":" << health.service_api_minor()
        << ",\"patch\":" << health.service_api_patch()
        << ",\"experimental\":" << boolText(health.service_api_experimental()) << "}"
        << "}";
    return out.str();
}

std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology) {
    std::ostringstream out;
    out << "{"
        << "\"revision\":" << topology.revision() << ","
        << "\"boards\":[";
    for (int i = 0; i < topology.boards_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        appendTopologyBoard(out, topology.boards(i));
    }
    out << "],\"groups\":[";
    for (int i = 0; i < topology.groups_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        appendTopologyGroup(out, topology.groups(i));
    }
    out << "]}";
    return out.str();
}

std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot) {
    std::ostringstream out;
    out << "{"
        << "\"configPath\":" << quoted(snapshot.config_path()) << ","
        << "\"topologyPath\":" << quoted(snapshot.topology_path()) << ","
        << "\"topologyRevision\":" << snapshot.topology_revision() << ","
        << "\"eventSequence\":" << snapshot.event_sequence() << ","
        << "\"oldestEventSequence\":" << snapshot.oldest_event_sequence() << ","
        << "\"eventRingCapacity\":" << snapshot.event_ring_capacity() << ","
        << "\"topology\":" << topologyToJson(snapshot.topology()) << ","
        << "\"boards\":[";
    for (int i = 0; i < snapshot.boards_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        appendBoard(out, snapshot.boards(i));
    }
    out << "],\"groups\":[";
    for (int i = 0; i < snapshot.groups_size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        appendGroup(out, snapshot.groups(i));
    }
    out << "]}";
    return out.str();
}

std::string eventsToJson(const std::vector<psb::service::v1::ServiceEvent>& events) {
    std::ostringstream out;
    out << "{\"events\":[";
    for (size_t i = 0; i < events.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        const auto& event = events[i];
        out << "{"
            << "\"sequence\":" << event.sequence() << ","
            << "\"kind\":" << quoted(eventKindName(event.kind())) << ","
            << "\"source\":" << quoted(event.source()) << ","
            << "\"text\":" << quoted(event.text())
            << "}";
    }
    out << "]}";
    return out.str();
}

} // namespace psb::ctl
