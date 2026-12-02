#include "grpc_mapping.h"

#include <utility>

namespace psb::svc::grpcmap {

psb::service::v1::ServiceEventKind toProto(ServiceEventKind kind) {
    switch (kind) {
    case ServiceEventKind::ServiceStarted:
        return psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STARTED;
    case ServiceEventKind::ServiceStopping:
        return psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STOPPING;
    case ServiceEventKind::TopologyLoaded:
        return psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED;
    case ServiceEventKind::BoardConnecting:
        return psb::service::v1::SERVICE_EVENT_KIND_BOARD_CONNECTING;
    case ServiceEventKind::BoardOnline:
        return psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE;
    case ServiceEventKind::BoardOffline:
        return psb::service::v1::SERVICE_EVENT_KIND_BOARD_OFFLINE;
    case ServiceEventKind::BoardSnapshotUpdated:
        return psb::service::v1::SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED;
    case ServiceEventKind::GroupSnapshotUpdated:
        return psb::service::v1::SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED;
    case ServiceEventKind::MessageRecord:
        return psb::service::v1::SERVICE_EVENT_KIND_MESSAGE_RECORD;
    case ServiceEventKind::CommandAccepted:
        return psb::service::v1::SERVICE_EVENT_KIND_COMMAND_ACCEPTED;
    case ServiceEventKind::CommandFinished:
        return psb::service::v1::SERVICE_EVENT_KIND_COMMAND_FINISHED;
    case ServiceEventKind::BoardRenamed:
        return psb::service::v1::SERVICE_EVENT_KIND_BOARD_RENAMED;
    case ServiceEventKind::GroupRenamed:
        return psb::service::v1::SERVICE_EVENT_KIND_GROUP_RENAMED;
    case ServiceEventKind::GroupChannelRenamed:
        return psb::service::v1::SERVICE_EVENT_KIND_GROUP_CHANNEL_RENAMED;
    }
    return psb::service::v1::SERVICE_EVENT_KIND_UNSPECIFIED;
}

psb::service::v1::BoardConnectionState toProto(BoardConnectionState state) {
    switch (state) {
    case BoardConnectionState::Offline:
        return psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE;
    case BoardConnectionState::Connecting:
        return psb::service::v1::BOARD_CONNECTION_STATE_CONNECTING;
    case BoardConnectionState::Online:
        return psb::service::v1::BOARD_CONNECTION_STATE_ONLINE;
    }
    return psb::service::v1::BOARD_CONNECTION_STATE_UNSPECIFIED;
}

psb::service::v1::OperatingMode toProto(psb::OpMode mode) {
    switch (mode) {
    case psb::OpMode::Normal:
        return psb::service::v1::OPERATING_MODE_NORMAL;
    case psb::OpMode::Automatic:
        return psb::service::v1::OPERATING_MODE_AUTOMATIC;
    case psb::OpMode::Calibration:
        return psb::service::v1::OPERATING_MODE_CALIBRATION;
    }
    return psb::service::v1::OPERATING_MODE_UNSPECIFIED;
}

psb::service::v1::TopologySnapshot toProto(const TopologySnapshot& snapshot) {
    psb::service::v1::TopologySnapshot out;
    out.set_revision(snapshot.revision);
    for (const auto& board : snapshot.boards) {
        auto* b = out.add_boards();
        b->set_bus_name(board.busName);
        b->set_board_id(board.boardId);
        b->set_port(board.port);
        b->set_baud_rate(board.baudRate);
        b->set_slave_id(board.slaveId);
        for (const auto& name : board.channelNames) {
            b->add_channel_names(name);
        }
    }
    for (const auto& group : snapshot.groups) {
        auto* g = out.add_groups();
        g->set_group_id(group.groupId);
        for (const auto& channel : group.channels) {
            auto* c = g->add_channels();
            c->set_group_channel_id(channel.groupChannelId);
            c->set_alias(channel.alias);
            c->set_board_id(channel.boardId);
            c->set_channel_index(channel.channelIndex);
        }
    }
    return out;
}

psb::service::v1::ChannelSnapshot toProto(const ChannelSnapshot& snapshot) {
    psb::service::v1::ChannelSnapshot out;
    out.set_board_id(snapshot.boardId);
    out.set_channel_index(snapshot.channelIndex);
    out.set_name(snapshot.name);
    out.set_capability_flags(snapshot.capabilityFlags);
    out.set_online(snapshot.online);
    out.set_measured_voltage_raw(snapshot.live.voltageRaw);
    out.set_measured_current_raw(snapshot.live.currentRaw);
    out.set_target_voltage_raw(snapshot.live.operationalTargetVoltageRaw);
    out.set_status_flags(snapshot.live.status);
    return out;
}

psb::service::v1::BoardSnapshot toProto(const BoardSnapshot& snapshot) {
    psb::service::v1::BoardSnapshot out;
    out.set_board_id(snapshot.boardId);
    out.set_port(snapshot.port);
    out.set_baud_rate(snapshot.baudRate);
    out.set_slave_id(snapshot.slaveId);
    out.set_state(toProto(snapshot.state));
    out.set_last_error(snapshot.lastError);
    out.set_protocol_major(snapshot.systemInfo.protoMajor);
    out.set_protocol_minor(snapshot.systemInfo.protoMinor);
    out.set_variant_id(snapshot.systemInfo.variantId);
    out.set_hw_revision(snapshot.systemInfo.boardHwRevision);
    out.set_firmware_version(snapshot.systemInfo.fwVersion);
    out.set_system_capability_flags(snapshot.systemInfo.sysCapFlags);
    out.set_supported_channels(snapshot.systemInfo.supportedChannels);
    out.set_active_channel_mask(snapshot.systemInfo.activeChMask);
    out.set_board_temperature_raw(snapshot.systemInfo.boardTempRaw);
    out.set_board_humidity_raw(snapshot.systemInfo.boardHumidityRaw);
    out.set_uptime_seconds(snapshot.systemInfo.uptimeSec);
    out.set_active_operating_mode(toProto(snapshot.systemInfo.activeOpMode));
    out.set_system_status_flags(snapshot.systemInfo.sysStatus);
    out.set_fault_cause_flags(snapshot.systemInfo.faultCause);
    out.set_current_unit_exponent(snapshot.systemInfo.currentUnitExp);
    const auto extEnv = snapshot.extEnv();
    out.set_ext_env_supported(extEnv.supported);
    out.set_ext_env_temperature_raw(extEnv.temperatureRaw);
    out.set_ext_env_humidity_raw(extEnv.humidityRaw);
    out.set_ext_env_pressure_raw(extEnv.pressureRaw);
    out.set_ext_env_status(extEnv.status);
    out.set_ext_env_poll_interval_sec(extEnv.pollIntervalSec);
    for (const auto& channel : snapshot.channels) {
        *out.add_channels() = toProto(channel);
    }
    return out;
}

psb::service::v1::GroupSnapshot toProto(const TopologyGroupSnapshot& snapshot,
                                        const ServiceSnapshot& serviceSnapshot) {
    psb::service::v1::GroupSnapshot out;
    out.set_group_id(snapshot.groupId);
    for (const auto& channel : snapshot.channels) {
        auto* c = out.add_channels();
        c->set_group_channel_id(channel.groupChannelId);
        c->set_alias(channel.alias);
        c->set_board_id(channel.boardId);
        c->set_channel_index(channel.channelIndex);
        for (const auto& board : serviceSnapshot.boards) {
            if (board.boardId != channel.boardId) {
                continue;
            }
            for (const auto& candidate : board.channels) {
                if (candidate.channelIndex == channel.channelIndex) {
                    c->set_backing_online(candidate.online);
                    *c->mutable_projected_channel() = toProto(candidate);
                }
            }
        }
    }
    return out;
}

psb::service::v1::ServiceSnapshot toProto(const ServiceSnapshot& snapshot) {
    psb::service::v1::ServiceSnapshot out;
    out.set_instance_id(snapshot.serviceInstanceId);
    out.set_config_path(snapshot.configPath);
    out.set_topology_path(snapshot.topologyPath);
    out.set_topology_revision(snapshot.topologyRevision);
    out.set_event_sequence(snapshot.eventSequence);
    out.set_oldest_event_sequence(snapshot.oldestEventSequence);
    out.set_event_ring_capacity(snapshot.eventRingCapacity);
    *out.mutable_topology() = toProto(snapshot.topology);
    for (const auto& board : snapshot.boards) {
        *out.add_boards() = toProto(board);
    }
    for (const auto& group : snapshot.topology.groups) {
        *out.add_groups() = toProto(group, snapshot);
    }
    return out;
}

psb::service::v1::ServiceEvent toProto(const ServiceEvent& event) {
    psb::service::v1::ServiceEvent out;
    out.set_sequence(event.sequence);
    out.set_kind(toProto(event.kind));
    out.set_source(event.source);
    out.set_text(event.text);
    return out;
}

TopologyConfig fromProto(const psb::service::v1::TopologyConfigInput& input) {
    TopologyConfig out;
    for (const auto& busIn : input.buses()) {
        BusConfig bus;
        bus.name = busIn.name();
        bus.port = busIn.port();
        bus.baudRate = busIn.baud_rate() == 0 ? 115200 : busIn.baud_rate();
        for (const auto& boardIn : busIn.boards()) {
            BoardConfig board;
            board.nickname = boardIn.nickname();
            board.slaveId = boardIn.slave_id() == 0 ? 1 : boardIn.slave_id();
            for (const auto& alias : boardIn.channel_aliases()) {
                board.channelAliases.push_back(alias);
            }
            bus.boards.push_back(std::move(board));
        }
        out.buses.push_back(std::move(bus));
    }
    for (const auto& groupIn : input.groups()) {
        GroupConfig group;
        group.name = groupIn.name();
        for (const auto& channelIn : groupIn.channels()) {
            GroupChannelRef ref;
            ref.boardNickname = channelIn.board();
            ref.channelIndex = channelIn.channel();
            ref.alias = channelIn.alias();
            group.channels.push_back(std::move(ref));
        }
        out.groups.push_back(std::move(group));
    }
    return out;
}

} // namespace psb::svc::grpcmap
