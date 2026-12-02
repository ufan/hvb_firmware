#include "gateway_json.h"
#include "types.h"

#include <cstdio>
#include <sstream>
#include <string>

namespace psb::gateway {

namespace {

std::string quote(const std::string& text) {
    std::ostringstream out;
    out << '"';
    for (const char ch : text) {
        switch (ch) {
        case '\\':
        case '"':
            out << '\\' << ch;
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
            out << ch;
            break;
        }
    }
    out << '"';
    return out.str();
}

const char* boolText(bool value) {
    return value ? "true" : "false";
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

void appendExtEnvJson(std::ostringstream& out, const psb::service::v1::BoardSnapshot& board) {
    const bool supported = board.ext_env_supported();
    const uint16_t status = supported ? static_cast<uint16_t>(board.ext_env_status()) : 0;
    const bool present = supported && ((status & psb::ExtEnvStatus::PRESENT) != 0);
    const bool valid = supported && ((status & psb::ExtEnvStatus::VALID) != 0);
    const bool stale = supported && ((status & psb::ExtEnvStatus::STALE) != 0);
    const bool fault = supported && ((status & psb::ExtEnvStatus::FAULT) != 0);
    const bool paused = supported && ((status & psb::ExtEnvStatus::PAUSED) != 0);

    const int16_t tempRaw = static_cast<int16_t>(board.ext_env_temperature_raw());
    const uint16_t humidityRaw = static_cast<uint16_t>(board.ext_env_humidity_raw());
    const uint16_t pressureRaw = static_cast<uint16_t>(board.ext_env_pressure_raw());

    const bool tempValid = supported && psb::isExtEnvTempValid(tempRaw);
    const bool humidityValid = supported && psb::isExtEnvHumidityValid(humidityRaw);
    const bool pressureValid = supported && psb::isExtEnvPressureValid(pressureRaw);

    out << "{\"supported\":" << boolText(supported);
    out << ",\"present\":" << boolText(present);
    out << ",\"valid\":" << boolText(valid);
    out << ",\"stale\":" << boolText(stale);
    out << ",\"fault\":" << boolText(fault);
    out << ",\"paused\":" << boolText(paused);
    out << ",\"status_mask\":" << status;
    out << ",\"temperature_raw\":";
    if (supported) {
        out << tempRaw;
    } else {
        out << "null";
    }
    out << ",\"humidity_raw\":";
    if (supported) {
        out << humidityRaw;
    } else {
        out << "null";
    }
    out << ",\"pressure_raw\":";
    if (supported) {
        out << pressureRaw;
    } else {
        out << "null";
    }
    out << ",\"temperature_c\":";
    appendScaledOrNull(out, tempValid, static_cast<double>(tempRaw) * 0.1);
    out << ",\"humidity_pct\":";
    appendScaledOrNull(out, humidityValid, static_cast<double>(humidityRaw) * 0.1);
    out << ",\"pressure_hpa\":";
    appendScaledOrNull(out, pressureValid, static_cast<double>(pressureRaw) * 0.1);
    out << ",\"poll_interval_sec\":" << (supported ? board.ext_env_poll_interval_sec() : 0u);
    out << "}";
}

} // namespace

std::string healthToJson(const psb::service::v1::HealthResponse& health) {
    std::ostringstream out;
    out << "{";
    out << "\"ok\":" << boolText(health.status() == "ok");
    out << ",\"status\":" << quote(health.status());
    out << ",\"instanceId\":" << quote(health.instance_id());
    out << ",\"serviceApiVersion\":" << quote(health.service_api_version());
    out << ",\"serviceApiMajor\":" << health.service_api_major();
    out << ",\"serviceApiMinor\":" << health.service_api_minor();
    out << ",\"serviceApiPatch\":" << health.service_api_patch();
    out << ",\"serviceApiExperimental\":" << boolText(health.service_api_experimental());
    out << ",\"daemonVersion\":" << quote(health.daemon_version());
    out << ",\"eventSequence\":" << health.event_sequence();
    out << ",\"topologyRevision\":" << health.topology_revision();
    out << ",\"boardCount\":" << health.board_count();
    out << ",\"onlineBoardCount\":" << health.online_board_count();
    out << "}";
    return out.str();
}

std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology) {
    std::ostringstream out;
    out << "{\"ok\":true,\"revision\":" << topology.revision();
    out << ",\"boardCount\":" << topology.boards_size();
    out << ",\"groupCount\":" << topology.groups_size();
    out << ",\"boards\":[";
    for (int i = 0; i < topology.boards_size(); ++i) {
        const auto& board = topology.boards(i);
        if (i > 0) {
            out << ",";
        }
        out << "{\"boardId\":" << quote(board.board_id());
        out << ",\"busName\":" << quote(board.bus_name());
        out << ",\"port\":" << quote(board.port());
        out << ",\"baudRate\":" << board.baud_rate();
        out << ",\"slaveId\":" << board.slave_id();
        out << "}";
    }
    out << "],\"groups\":[";
    for (int i = 0; i < topology.groups_size(); ++i) {
        const auto& group = topology.groups(i);
        if (i > 0) {
            out << ",";
        }
        out << "{\"groupId\":" << quote(group.group_id());
        out << ",\"channelCount\":" << group.channels_size();
        out << "}";
    }
    out << "]}";
    return out.str();
}

std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot) {
    std::ostringstream out;
    out << "{\"ok\":true";
    out << ",\"instanceId\":" << quote(snapshot.instance_id());
    out << ",\"configPath\":" << quote(snapshot.config_path());
    out << ",\"topologyPath\":" << quote(snapshot.topology_path());
    out << ",\"topologyRevision\":" << snapshot.topology_revision();
    out << ",\"eventSequence\":" << snapshot.event_sequence();
    out << ",\"oldestEventSequence\":" << snapshot.oldest_event_sequence();
    out << ",\"eventRingCapacity\":" << snapshot.event_ring_capacity();
    out << ",\"boardCount\":" << snapshot.boards_size();
    out << ",\"groupCount\":" << snapshot.groups_size();
    out << ",\"boards\":[";
    for (int i = 0; i < snapshot.boards_size(); ++i) {
        const auto& board = snapshot.boards(i);
        if (i > 0) {
            out << ",";
        }
        out << "{\"boardId\":" << quote(board.board_id());
        out << ",\"state\":" << board.state();
        out << ",\"supportedChannels\":" << board.supported_channels();
        out << ",\"activeChannelMask\":" << board.active_channel_mask();
        out << ",\"ext_env\":";
        appendExtEnvJson(out, board);
        out << ",\"channelCount\":" << board.channels_size();
        out << ",\"channels\":[";
        for (int j = 0; j < board.channels_size(); ++j) {
            const auto& channel = board.channels(j);
            if (j > 0) {
                out << ",";
            }
            out << "{\"channelIndex\":" << channel.channel_index();
            out << ",\"name\":" << quote(channel.name());
            out << ",\"online\":" << boolText(channel.online());
            out << ",\"measuredVoltageRaw\":" << channel.measured_voltage_raw();
            out << ",\"measuredCurrentRaw\":" << channel.measured_current_raw();
            out << ",\"targetVoltageRaw\":" << channel.target_voltage_raw();
            out << ",\"statusFlags\":" << channel.status_flags();
            out << "}";
        }
        out << "]";
        out << "}";
    }
    out << "]}";
    return out.str();
}

std::string eventToJson(const psb::service::v1::ServiceEvent& event) {
    std::ostringstream out;
    out << "{\"ok\":true";
    out << ",\"sequence\":" << event.sequence();
    out << ",\"kind\":" << event.kind();
    out << ",\"source\":" << quote(event.source());
    out << ",\"text\":" << quote(event.text());
    out << "}";
    return out.str();
}

std::string commandToJson(const psb::service::v1::ServiceCommandResponse& command) {
    const bool ok = command.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED;
    std::ostringstream out;
    out << "{\"ok\":" << boolText(ok);
    out << ",\"status\":";
    switch (command.status()) {
    case psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED:
        out << quote("completed");
        break;
    case psb::service::v1::SERVICE_COMMAND_STATUS_REJECTED:
        out << quote("rejected");
        break;
    case psb::service::v1::SERVICE_COMMAND_STATUS_NOT_FOUND:
        out << quote("not_found");
        break;
    case psb::service::v1::SERVICE_COMMAND_STATUS_FAILED:
        out << quote("failed");
        break;
    default:
        out << quote("unspecified");
        break;
    }
    out << ",\"accepted\":" << boolText(command.accepted());
    out << ",\"completed\":" << boolText(command.completed());
    out << ",\"message\":" << quote(command.message());
    out << "}";
    return out.str();
}

std::string errorToJson(bool ok, const std::string& error) {
    std::ostringstream out;
    out << "{\"ok\":" << boolText(ok);
    out << ",\"error\":" << quote(error);
    out << "}";
    return out.str();
}

std::string operatorToJson(const OperatorIdentity& identity) {
    std::ostringstream out;
    out << "{\"id\":" << quote(identity.id);
    out << ",\"displayName\":" << quote(identity.displayName);
    out << ",\"credentialType\":" << quote(toString(identity.credentialType));
    out << ",\"roles\":[";
    for (size_t i = 0; i < identity.roles.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << quote(toString(identity.roles[i]));
    }
    out << "]}";
    return out.str();
}

std::string meToJson(const OperatorIdentity& identity) {
    std::ostringstream out;
    out << "{\"ok\":true";
    out << ",\"operator\":" << operatorToJson(identity);
    out << "}";
    return out.str();
}

std::string writeLeaseToJson(const psb::service::v1::WriteLeaseResponse& lease) {
    std::ostringstream out;
    out << "{\"ok\":" << boolText(lease.ok());
    out << ",\"error\":" << quote(lease.error());
    out << ",\"held\":" << boolText(lease.held());
    out << ",\"leaseId\":" << quote(lease.lease_id());
    out << ",\"ownerId\":" << quote(lease.owner_id());
    out << ",\"ownerDisplayName\":" << quote(lease.owner_display_name());
    out << ",\"credentialType\":" << quote(lease.credential_type());
    out << ",\"scope\":" << quote(lease.scope());
    out << ",\"participantCount\":" << lease.participant_count();
    out << ",\"forceAcquired\":" << boolText(lease.force_acquired());
    out << ",\"expiresAtUnixMs\":" << lease.expires_at_unix_ms();
    out << ",\"ttlMs\":" << lease.ttl_ms();
    out << "}";
    return out.str();
}

} // namespace psb::gateway
