// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_mapping.h"

#include <chrono>
#include <limits>
#include <utility>

namespace psb::svc::grpcmap {

namespace {

int64_t timePointToUnixMs(std::chrono::system_clock::time_point tp) {
    if (tp == std::chrono::system_clock::time_point{}) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

std::chrono::system_clock::time_point unixMsToTimePoint(int64_t ms) {
    if (ms <= 0) {
        return {};
    }
    return std::chrono::system_clock::time_point{std::chrono::milliseconds{ms}};
}

int16_t clampInt16(int32_t v) {
    if (v < std::numeric_limits<int16_t>::min()) {
        return std::numeric_limits<int16_t>::min();
    }
    if (v > std::numeric_limits<int16_t>::max()) {
        return std::numeric_limits<int16_t>::max();
    }
    return static_cast<int16_t>(v);
}

uint16_t clampUint16(uint32_t v) {
    if (v > std::numeric_limits<uint16_t>::max()) {
        return std::numeric_limits<uint16_t>::max();
    }
    return static_cast<uint16_t>(v);
}

void toProtoAxisHistogram(const psb::store::AxisHistogram& src,
                          psb::service::v1::AxisHistogram* dst) {
    dst->set_sample_count(src.sampleCount);
    dst->set_mean(src.mean);
    dst->set_stddev(src.stddev);
    dst->set_min_val(src.minVal);
    dst->set_max_val(src.maxVal);
    dst->set_p99(src.p99);
    for (const auto& bin : src.bins) {
        auto* b = dst->add_bins();
        b->set_lo(bin.lo);
        b->set_hi(bin.hi);
        b->set_count(bin.count);
    }
}

psb::store::AxisHistogram fromProtoAxisHistogram(const psb::service::v1::AxisHistogram& src) {
    psb::store::AxisHistogram dst;
    dst.sampleCount = src.sample_count();
    dst.mean = src.mean();
    dst.stddev = src.stddev();
    dst.minVal = src.min_val();
    dst.maxVal = src.max_val();
    dst.p99 = src.p99();
    dst.bins.reserve(static_cast<size_t>(src.bins_size()));
    for (const auto& bin : src.bins()) {
        dst.bins.push_back({bin.lo(), bin.hi(), bin.count()});
    }
    return dst;
}

} // namespace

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

ServiceEventKind fromProto(psb::service::v1::ServiceEventKind kind) {
    switch (kind) {
    case psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STARTED:
        return ServiceEventKind::ServiceStarted;
    case psb::service::v1::SERVICE_EVENT_KIND_SERVICE_STOPPING:
        return ServiceEventKind::ServiceStopping;
    case psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED:
        return ServiceEventKind::TopologyLoaded;
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_CONNECTING:
        return ServiceEventKind::BoardConnecting;
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE:
        return ServiceEventKind::BoardOnline;
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_OFFLINE:
        return ServiceEventKind::BoardOffline;
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED:
        return ServiceEventKind::BoardSnapshotUpdated;
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED:
        return ServiceEventKind::GroupSnapshotUpdated;
    case psb::service::v1::SERVICE_EVENT_KIND_MESSAGE_RECORD:
        return ServiceEventKind::MessageRecord;
    case psb::service::v1::SERVICE_EVENT_KIND_COMMAND_ACCEPTED:
        return ServiceEventKind::CommandAccepted;
    case psb::service::v1::SERVICE_EVENT_KIND_COMMAND_FINISHED:
        return ServiceEventKind::CommandFinished;
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_RENAMED:
        return ServiceEventKind::BoardRenamed;
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_RENAMED:
        return ServiceEventKind::GroupRenamed;
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_CHANNEL_RENAMED:
        return ServiceEventKind::GroupChannelRenamed;
    default:
        return ServiceEventKind::MessageRecord;
    }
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

BoardConnectionState fromProto(psb::service::v1::BoardConnectionState state) {
    switch (state) {
    case psb::service::v1::BOARD_CONNECTION_STATE_CONNECTING:
        return BoardConnectionState::Connecting;
    case psb::service::v1::BOARD_CONNECTION_STATE_ONLINE:
        return BoardConnectionState::Online;
    case psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE:
    default:
        return BoardConnectionState::Offline;
    }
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

std::optional<psb::OpMode> fromProto(psb::service::v1::OperatingMode mode) {
    switch (mode) {
    case psb::service::v1::OPERATING_MODE_NORMAL:
        return psb::OpMode::Normal;
    case psb::service::v1::OPERATING_MODE_AUTOMATIC:
        return psb::OpMode::Automatic;
    case psb::service::v1::OPERATING_MODE_CALIBRATION:
        return psb::OpMode::Calibration;
    default:
        return std::nullopt;
    }
}

psb::service::v1::OutputAction toProto(psb::OutputAction action) {
    switch (action) {
    case psb::OutputAction::None:
        return psb::service::v1::OUTPUT_ACTION_UNSPECIFIED;
    case psb::OutputAction::Enable:
        return psb::service::v1::OUTPUT_ACTION_ENABLE;
    case psb::OutputAction::DisableGraceful:
        return psb::service::v1::OUTPUT_ACTION_DISABLE_GRACEFUL;
    case psb::OutputAction::DisableImmediate:
        return psb::service::v1::OUTPUT_ACTION_DISABLE_IMMEDIATE;
    case psb::OutputAction::ForceOutputZero:
        return psb::service::v1::OUTPUT_ACTION_FORCE_OUTPUT_ZERO;
    }
    return psb::service::v1::OUTPUT_ACTION_UNSPECIFIED;
}

psb::OutputAction fromProtoConfig(psb::service::v1::OutputAction action) {
    switch (action) {
    case psb::service::v1::OUTPUT_ACTION_ENABLE:
        return psb::OutputAction::Enable;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_GRACEFUL:
        return psb::OutputAction::DisableGraceful;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_IMMEDIATE:
        return psb::OutputAction::DisableImmediate;
    case psb::service::v1::OUTPUT_ACTION_FORCE_OUTPUT_ZERO:
        return psb::OutputAction::ForceOutputZero;
    case psb::service::v1::OUTPUT_ACTION_UNSPECIFIED:
    default:
        return psb::OutputAction::None;
    }
}

std::optional<psb::OutputAction> fromProtoCommand(psb::service::v1::OutputAction action) {
    switch (action) {
    case psb::service::v1::OUTPUT_ACTION_ENABLE:
        return psb::OutputAction::Enable;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_GRACEFUL:
        return psb::OutputAction::DisableGraceful;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_IMMEDIATE:
        return psb::OutputAction::DisableImmediate;
    case psb::service::v1::OUTPUT_ACTION_FORCE_OUTPUT_ZERO:
        return psb::OutputAction::ForceOutputZero;
    default:
        return std::nullopt;
    }
}

psb::service::v1::ChannelFaultCommand toProto(psb::ChannelFaultCommand cmd) {
    switch (cmd) {
    case psb::ChannelFaultCommand::None:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED;
    case psb::ChannelFaultCommand::ClearActiveFaultBlock:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE;
    case psb::ChannelFaultCommand::ClearFaultHistory:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_HISTORY;
    }
    return psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED;
}

psb::ChannelFaultCommand fromProto(psb::service::v1::ChannelFaultCommand cmd) {
    switch (cmd) {
    case psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE:
        return psb::ChannelFaultCommand::ClearActiveFaultBlock;
    case psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_HISTORY:
        return psb::ChannelFaultCommand::ClearFaultHistory;
    default:
        return psb::ChannelFaultCommand::None;
    }
}

psb::service::v1::ProtectionMode toProto(psb::ProtectionMode mode) {
    switch (mode) {
    case psb::ProtectionMode::Disabled:
        return psb::service::v1::PROTECTION_MODE_DISABLED;
    case psb::ProtectionMode::FlagOnly:
        return psb::service::v1::PROTECTION_MODE_FLAG_ONLY;
    case psb::ProtectionMode::ApplyOutputAction:
        return psb::service::v1::PROTECTION_MODE_APPLY_OUTPUT_ACTION;
    }
    return psb::service::v1::PROTECTION_MODE_DISABLED;
}

psb::ProtectionMode fromProto(psb::service::v1::ProtectionMode mode) {
    switch (mode) {
    case psb::service::v1::PROTECTION_MODE_FLAG_ONLY:
        return psb::ProtectionMode::FlagOnly;
    case psb::service::v1::PROTECTION_MODE_APPLY_OUTPUT_ACTION:
        return psb::ProtectionMode::ApplyOutputAction;
    case psb::service::v1::PROTECTION_MODE_DISABLED:
    default:
        return psb::ProtectionMode::Disabled;
    }
}

psb::service::v1::RecoveryPolicy toProto(psb::RecoveryPolicy policy) {
    switch (policy) {
    case psb::RecoveryPolicy::ManualLatch:
        return psb::service::v1::RECOVERY_POLICY_MANUAL_LATCH;
    case psb::RecoveryPolicy::AutoRetry:
        return psb::service::v1::RECOVERY_POLICY_AUTO_RETRY;
    case psb::RecoveryPolicy::AutoDerateRetry:
        return psb::service::v1::RECOVERY_POLICY_AUTO_DERATE_RETRY;
    case psb::RecoveryPolicy::NeverRetry:
        return psb::service::v1::RECOVERY_POLICY_NEVER_RETRY;
    }
    return psb::service::v1::RECOVERY_POLICY_MANUAL_LATCH;
}

psb::RecoveryPolicy fromProto(psb::service::v1::RecoveryPolicy policy) {
    switch (policy) {
    case psb::service::v1::RECOVERY_POLICY_AUTO_RETRY:
        return psb::RecoveryPolicy::AutoRetry;
    case psb::service::v1::RECOVERY_POLICY_AUTO_DERATE_RETRY:
        return psb::RecoveryPolicy::AutoDerateRetry;
    case psb::service::v1::RECOVERY_POLICY_NEVER_RETRY:
        return psb::RecoveryPolicy::NeverRetry;
    case psb::service::v1::RECOVERY_POLICY_MANUAL_LATCH:
    default:
        return psb::RecoveryPolicy::ManualLatch;
    }
}

psb::service::v1::ServiceCommandStatus toProto(ServiceCommandStatus status) {
    switch (status) {
    case ServiceCommandStatus::Completed:
        return psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED;
    case ServiceCommandStatus::Rejected:
        return psb::service::v1::SERVICE_COMMAND_STATUS_REJECTED;
    case ServiceCommandStatus::NotFound:
        return psb::service::v1::SERVICE_COMMAND_STATUS_NOT_FOUND;
    case ServiceCommandStatus::Failed:
        return psb::service::v1::SERVICE_COMMAND_STATUS_FAILED;
    }
    return psb::service::v1::SERVICE_COMMAND_STATUS_UNSPECIFIED;
}

ServiceCommandStatus fromProto(psb::service::v1::ServiceCommandStatus status) {
    switch (status) {
    case psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED:
        return ServiceCommandStatus::Completed;
    case psb::service::v1::SERVICE_COMMAND_STATUS_REJECTED:
        return ServiceCommandStatus::Rejected;
    case psb::service::v1::SERVICE_COMMAND_STATUS_NOT_FOUND:
        return ServiceCommandStatus::NotFound;
    case psb::service::v1::SERVICE_COMMAND_STATUS_FAILED:
    default:
        return ServiceCommandStatus::Failed;
    }
}

psb::service::v1::ServiceCommandResponse toProto(const ServiceCommandResult& result) {
    psb::service::v1::ServiceCommandResponse out;
    out.set_status(toProto(result.status));
    out.set_accepted(result.accepted);
    out.set_completed(result.completed);
    out.set_message(result.message);
    return out;
}

ServiceCommandResult fromProto(const psb::service::v1::ServiceCommandResponse& response) {
    ServiceCommandResult out;
    out.status = fromProto(response.status());
    out.accepted = response.accepted();
    out.completed = response.completed();
    out.message = response.message();
    return out;
}

psb::service::v1::WriteLeaseResponse toProto(const WriteLeaseState& state,
                                             bool ok,
                                             const std::string& error) {
    psb::service::v1::WriteLeaseResponse out;
    out.set_ok(ok);
    out.set_error(error);
    out.set_held(state.held);
    out.set_lease_id(state.leaseId);
    out.set_owner_id(state.ownerId);
    out.set_owner_display_name(state.ownerDisplayName);
    out.set_credential_type(state.credentialType);
    out.set_scope(state.scope);
    out.set_participant_count(static_cast<int32_t>(state.participantCount));
    out.set_force_acquired(state.forceAcquired);
    out.set_expires_at_unix_ms(timePointToUnixMs(state.expiresAt));
    out.set_ttl_ms(static_cast<int32_t>(state.ttl.count()));
    return out;
}

WriteLeaseState fromProto(const psb::service::v1::WriteLeaseResponse& response) {
    WriteLeaseState out;
    out.held = response.held();
    out.leaseId = response.lease_id();
    out.ownerId = response.owner_id();
    out.ownerDisplayName = response.owner_display_name();
    out.credentialType = response.credential_type();
    out.scope = response.scope();
    out.participantCount = response.participant_count();
    out.forceAcquired = response.force_acquired();
    out.expiresAt = unixMsToTimePoint(response.expires_at_unix_ms());
    out.ttl = std::chrono::milliseconds(response.ttl_ms());
    return out;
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

TopologySnapshot fromProto(const psb::service::v1::TopologySnapshot& snapshot) {
    TopologySnapshot out;
    out.revision = snapshot.revision();
    out.boards.reserve(static_cast<size_t>(snapshot.boards_size()));
    for (const auto& board : snapshot.boards()) {
        TopologyBoardSnapshot tb;
        tb.busName = board.bus_name();
        tb.boardId = board.board_id();
        tb.port = board.port();
        tb.baudRate = board.baud_rate();
        tb.slaveId = board.slave_id();
        for (const auto& name : board.channel_names()) {
            tb.channelNames.push_back(name);
        }
        out.boards.push_back(std::move(tb));
    }
    out.groups.reserve(static_cast<size_t>(snapshot.groups_size()));
    for (const auto& group : snapshot.groups()) {
        TopologyGroupSnapshot tg;
        tg.groupId = group.group_id();
        tg.channels.reserve(static_cast<size_t>(group.channels_size()));
        for (const auto& channel : group.channels()) {
            TopologyGroupChannelSnapshot tgc;
            tgc.groupChannelId = channel.group_channel_id();
            tgc.alias = channel.alias();
            tgc.boardId = channel.board_id();
            tgc.channelIndex = channel.channel_index();
            tg.channels.push_back(std::move(tgc));
        }
        out.groups.push_back(std::move(tg));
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

    // Config
    out.set_configured_target_v_raw(snapshot.config.configuredTargetVRaw);
    out.set_output_enabled_cfg(snapshot.config.outputEnabledCfg);
    out.set_output_action_cfg(toProto(snapshot.config.outputAction));
    out.set_fault_command_cfg(toProto(snapshot.config.faultCommand));
    out.set_ramp_up_step_raw(snapshot.config.rampUpStepRaw);
    out.set_ramp_up_interval(snapshot.config.rampUpInterval);
    out.set_ramp_down_step_raw(snapshot.config.rampDownStepRaw);
    out.set_ramp_down_interval(snapshot.config.rampDownInterval);
    out.set_recovery_policy(toProto(snapshot.config.recoveryPolicyMode));
    out.set_auto_retry_delay(snapshot.config.autoRetryDelay);
    out.set_auto_retry_max_count(snapshot.config.autoRetryMaxCount);
    out.set_auto_retry_window(snapshot.config.autoRetryWindow);
    out.set_current_safe_band_pct(snapshot.config.currentSafeBandPct);
    out.set_i_prot_mode(toProto(snapshot.config.iProtMode));
    out.set_i_prot_output_action(toProto(snapshot.config.iProtOutputAction));
    out.set_i_limit_threshold_raw(snapshot.config.iLimitThresholdRaw);
    out.set_derate_step_raw(snapshot.config.derateStepRaw);

    // Calibration
    out.set_out_cal_k(snapshot.calibration.outCalK);
    out.set_out_cal_k_exp(snapshot.calibration.outCalKExp);
    out.set_out_cal_b(snapshot.calibration.outCalB);
    out.set_meas_v_cal_k(snapshot.calibration.measVCalK);
    out.set_meas_v_cal_k_exp(snapshot.calibration.measVCalKExp);
    out.set_meas_v_cal_b(snapshot.calibration.measVCalB);
    out.set_meas_i_cal_k(snapshot.calibration.measICalK);
    out.set_meas_i_cal_k_exp(snapshot.calibration.measICalKExp);
    out.set_meas_i_cal_b(snapshot.calibration.measICalB);

    // Live fault / ADC / timestamp
    out.set_operational_target_voltage_raw(snapshot.live.operationalTargetVoltageRaw);
    out.set_active_fault(snapshot.live.activeFault);
    out.set_fault_history(snapshot.live.faultHistory);
    out.set_last_prot_output_action(snapshot.live.lastProtOutputAction);
    out.set_retry_count(snapshot.live.retryCount);
    out.set_cooldown_sec(snapshot.live.cooldownSec);
    out.set_last_fault_timestamp(snapshot.live.lastFaultTimestamp);
    out.set_raw_adc_voltage(snapshot.live.rawAdcVoltage);
    out.set_raw_adc_current(snapshot.live.rawAdcCurrent);
    out.set_has_raw_adc_voltage(snapshot.live.hasRawAdcVoltage);
    out.set_has_raw_adc_current(snapshot.live.hasRawAdcCurrent);
    out.set_live_ch_cap_flags(snapshot.live.chCapFlags);
    out.set_updated_at_unix_ms(timePointToUnixMs(snapshot.updatedAt));
    return out;
}

ChannelSnapshot fromProto(const psb::service::v1::ChannelSnapshot& snapshot) {
    ChannelSnapshot out;
    out.boardId = snapshot.board_id();
    out.channelIndex = snapshot.channel_index();
    out.name = snapshot.name();
    out.capabilityFlags = clampUint16(snapshot.capability_flags());
    out.online = snapshot.online();

    out.live.voltageRaw = snapshot.measured_voltage_raw();
    out.live.currentRaw = snapshot.measured_current_raw();
    out.live.operationalTargetVoltageRaw =
        snapshot.operational_target_voltage_raw() != 0
            ? snapshot.operational_target_voltage_raw()
            : snapshot.target_voltage_raw();
    out.live.status = clampUint16(snapshot.status_flags());
    out.live.activeFault = clampUint16(snapshot.active_fault());
    out.live.faultHistory = clampUint16(snapshot.fault_history());
    out.live.lastProtOutputAction = clampUint16(snapshot.last_prot_output_action());
    out.live.retryCount = snapshot.retry_count();
    out.live.cooldownSec = snapshot.cooldown_sec();
    out.live.lastFaultTimestamp = snapshot.last_fault_timestamp();
    out.live.rawAdcVoltage = snapshot.raw_adc_voltage();
    out.live.rawAdcCurrent = snapshot.raw_adc_current();
    out.live.hasRawAdcVoltage = snapshot.has_raw_adc_voltage();
    out.live.hasRawAdcCurrent = snapshot.has_raw_adc_current();
    out.live.chCapFlags = snapshot.live_ch_cap_flags() != 0
                              ? clampUint16(snapshot.live_ch_cap_flags())
                              : out.capabilityFlags;

    out.config.configuredTargetVRaw = snapshot.configured_target_v_raw();
    out.config.outputEnabledCfg = snapshot.output_enabled_cfg();
    out.config.outputAction = fromProtoConfig(snapshot.output_action_cfg());
    out.config.faultCommand = fromProto(snapshot.fault_command_cfg());
    out.config.rampUpStepRaw = snapshot.ramp_up_step_raw();
    out.config.rampUpInterval = clampUint16(snapshot.ramp_up_interval());
    out.config.rampDownStepRaw = snapshot.ramp_down_step_raw();
    out.config.rampDownInterval = clampUint16(snapshot.ramp_down_interval());
    out.config.recoveryPolicyMode = fromProto(snapshot.recovery_policy());
    out.config.autoRetryDelay = clampUint16(snapshot.auto_retry_delay());
    out.config.autoRetryMaxCount = clampUint16(snapshot.auto_retry_max_count());
    out.config.autoRetryWindow = clampUint16(snapshot.auto_retry_window());
    out.config.currentSafeBandPct = clampUint16(snapshot.current_safe_band_pct());
    out.config.iProtMode = fromProto(snapshot.i_prot_mode());
    out.config.iProtOutputAction = fromProtoConfig(snapshot.i_prot_output_action());
    out.config.iLimitThresholdRaw = snapshot.i_limit_threshold_raw();
    out.config.derateStepRaw = snapshot.derate_step_raw();

    out.calibration.outCalK = snapshot.out_cal_k();
    out.calibration.outCalKExp = clampInt16(snapshot.out_cal_k_exp());
    out.calibration.outCalB = snapshot.out_cal_b();
    out.calibration.measVCalK = snapshot.meas_v_cal_k();
    out.calibration.measVCalKExp = clampInt16(snapshot.meas_v_cal_k_exp());
    out.calibration.measVCalB = snapshot.meas_v_cal_b();
    out.calibration.measICalK = snapshot.meas_i_cal_k();
    out.calibration.measICalKExp = clampInt16(snapshot.meas_i_cal_k_exp());
    out.calibration.measICalB = snapshot.meas_i_cal_b();

    out.updatedAt = unixMsToTimePoint(snapshot.updated_at_unix_ms());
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
    out.set_has_voltage_unit_exponent(true);
    out.set_voltage_unit_exponent(snapshot.systemInfo.voltageUnitExp);
    const auto extEnv = snapshot.extEnv();
    out.set_ext_env_supported(extEnv.supported);
    out.set_ext_env_temperature_raw(extEnv.temperatureRaw);
    out.set_ext_env_humidity_raw(extEnv.humidityRaw);
    out.set_ext_env_pressure_raw(extEnv.pressureRaw);
    out.set_ext_env_status(extEnv.status);
    out.set_ext_env_poll_interval_sec(extEnv.pollIntervalSec);

    out.set_operating_mode_cfg(toProto(snapshot.systemConfig.operatingMode));
    out.set_startup_channel_policy(snapshot.systemConfig.startupChannelPolicy);
    out.set_slave_addr_cfg(snapshot.systemConfig.slaveAddr);
    out.set_baud_rate_code_cfg(snapshot.systemConfig.baudRateCode);
    out.set_ext_env_poll_interval_cfg(snapshot.systemConfig.extEnvPollIntervalSec);
    out.set_updated_at_unix_ms(timePointToUnixMs(snapshot.updatedAt));

    for (const auto& channel : snapshot.channels) {
        *out.add_channels() = toProto(channel);
    }
    return out;
}

BoardSnapshot fromProto(const psb::service::v1::BoardSnapshot& snapshot) {
    BoardSnapshot out;
    out.boardId = snapshot.board_id();
    out.port = snapshot.port();
    out.baudRate = snapshot.baud_rate();
    out.slaveId = snapshot.slave_id();
    out.state = fromProto(snapshot.state());
    out.lastError = snapshot.last_error();

    out.systemInfo.protoMajor = snapshot.protocol_major();
    out.systemInfo.protoMinor = snapshot.protocol_minor();
    out.systemInfo.variantId = snapshot.variant_id();
    out.systemInfo.boardHwRevision = snapshot.hw_revision();
    out.systemInfo.fwVersion = snapshot.firmware_version();
    out.systemInfo.sysCapFlags = clampUint16(snapshot.system_capability_flags());
    out.systemInfo.supportedChannels = snapshot.supported_channels();
    out.systemInfo.activeChMask = clampUint16(snapshot.active_channel_mask());
    out.systemInfo.boardTempRaw = clampInt16(snapshot.board_temperature_raw());
    out.systemInfo.boardHumidityRaw = clampUint16(snapshot.board_humidity_raw());
    out.systemInfo.uptimeSec = snapshot.uptime_seconds();
    if (const auto op = fromProto(snapshot.active_operating_mode()); op.has_value()) {
        out.systemInfo.activeOpMode = *op;
    }
    out.systemInfo.sysStatus = clampUint16(snapshot.system_status_flags());
    out.systemInfo.faultCause = clampUint16(snapshot.fault_cause_flags());
    out.systemInfo.currentUnitExp = clampInt16(snapshot.current_unit_exponent());
    if (snapshot.has_voltage_unit_exponent()) {
        out.systemInfo.voltageUnitExp = clampInt16(snapshot.voltage_unit_exponent());
    } else if (snapshot.protocol_major() > 0 && snapshot.protocol_major() < 4) {
        out.systemInfo.voltageUnitExp = -1;
    } else {
        out.systemInfo.voltageUnitExp = -3;
    }

    if (snapshot.ext_env_supported()) {
        out.systemInfo.sysCapFlags |= SysCap::EXT_ENV_SENSOR;
        out.systemInfo.extEnvTempRaw = clampInt16(snapshot.ext_env_temperature_raw());
        out.systemInfo.extEnvHumidityRaw = clampUint16(snapshot.ext_env_humidity_raw());
        out.systemInfo.extEnvPressureRaw = clampUint16(snapshot.ext_env_pressure_raw());
        out.systemInfo.extEnvStatus = clampUint16(snapshot.ext_env_status());
        out.systemInfo.extEnvPollIntervalSec = clampUint16(snapshot.ext_env_poll_interval_sec());
    }

    if (const auto op = fromProto(snapshot.operating_mode_cfg()); op.has_value()) {
        out.systemConfig.operatingMode = *op;
    } else {
        out.systemConfig.operatingMode = out.systemInfo.activeOpMode;
    }
    out.systemConfig.startupChannelPolicy = clampUint16(snapshot.startup_channel_policy());
    out.systemConfig.slaveAddr =
        snapshot.slave_addr_cfg() != 0 ? clampUint16(snapshot.slave_addr_cfg()) : static_cast<uint16_t>(snapshot.slave_id());
    out.systemConfig.baudRateCode = clampUint16(snapshot.baud_rate_code_cfg());
    out.systemConfig.extEnvPollIntervalSec = clampUint16(snapshot.ext_env_poll_interval_cfg());
    out.updatedAt = unixMsToTimePoint(snapshot.updated_at_unix_ms());

    out.channels.reserve(static_cast<size_t>(snapshot.channels_size()));
    for (const auto& ch : snapshot.channels()) {
        out.channels.push_back(fromProto(ch));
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
    out.set_started_at_unix_ms(timePointToUnixMs(snapshot.startedAt));
    *out.mutable_topology() = toProto(snapshot.topology);
    for (const auto& board : snapshot.boards) {
        auto* protoBoard = out.add_boards();
        *protoBoard = toProto(board);
        for (const auto& tb : snapshot.topology.boards) {
            if (tb.boardId == board.boardId) {
                protoBoard->set_bus_name(tb.busName);
                for (const auto& alias : tb.channelNames) {
                    protoBoard->add_channel_aliases(alias);
                }
                break;
            }
        }
    }
    for (const auto& group : snapshot.topology.groups) {
        *out.add_groups() = toProto(group, snapshot);
    }
    return out;
}

ServiceSnapshot fromProto(const psb::service::v1::ServiceSnapshot& snapshot) {
    ServiceSnapshot out;
    out.startedAt = unixMsToTimePoint(snapshot.started_at_unix_ms());
    out.serviceInstanceId = snapshot.instance_id();
    out.configPath = snapshot.config_path();
    out.topologyPath = snapshot.topology_path();
    out.topologyRevision = snapshot.topology_revision();
    out.eventSequence = snapshot.event_sequence();
    out.oldestEventSequence = snapshot.oldest_event_sequence();
    out.eventRingCapacity = static_cast<size_t>(snapshot.event_ring_capacity());
    out.topology = fromProto(snapshot.topology());
    out.boards.reserve(static_cast<size_t>(snapshot.boards_size()));
    for (const auto& b : snapshot.boards()) {
        out.boards.push_back(fromProto(b));
    }
    return out;
}

psb::service::v1::ServiceEvent toProto(const ServiceEvent& event) {
    psb::service::v1::ServiceEvent out;
    out.set_sequence(event.sequence);
    out.set_kind(toProto(event.kind));
    out.set_source(event.source);
    out.set_text(event.text);
    out.set_timestamp_unix_ms(timePointToUnixMs(event.timestamp));
    return out;
}

ServiceEvent fromProto(const psb::service::v1::ServiceEvent& event) {
    ServiceEvent out;
    out.sequence = event.sequence();
    out.kind = fromProto(event.kind());
    out.source = event.source();
    out.text = event.text();
    out.timestamp = unixMsToTimePoint(event.timestamp_unix_ms());
    return out;
}

psb::service::v1::TopologyConfigInput toTopologyInputProto(const TopologyConfig& cfg) {
    psb::service::v1::TopologyConfigInput out;
    for (const auto& bus : cfg.buses) {
        auto* b = out.add_buses();
        b->set_name(bus.name);
        b->set_port(bus.port);
        b->set_baud_rate(bus.baudRate);
        for (const auto& board : bus.boards) {
            auto* brd = b->add_boards();
            brd->set_nickname(board.nickname);
            brd->set_slave_id(board.slaveId);
            for (const auto& alias : board.channelAliases) {
                brd->add_channel_aliases(alias);
            }
        }
    }
    for (const auto& group : cfg.groups) {
        auto* g = out.add_groups();
        g->set_name(group.name);
        for (const auto& ch : group.channels) {
            auto* c = g->add_channels();
            c->set_board(ch.boardNickname);
            c->set_channel(ch.channelIndex);
            c->set_alias(ch.alias);
        }
    }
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

psb::service::v1::InfluxSinkStatus toProto(const psb::store::InfluxSinkStatus& status) {
    psb::service::v1::InfluxSinkStatus out;
    out.set_enabled(status.enabled);
    out.set_connected(status.connected);
    out.set_pushed_rows(status.pushedRows);
    out.set_lag_rows(status.lagRows);
    out.set_last_push_ms(status.lastPushMs);
    out.set_last_error(status.lastError);
    return out;
}

psb::store::InfluxSinkStatus fromProto(const psb::service::v1::InfluxSinkStatus& status) {
    psb::store::InfluxSinkStatus out;
    out.enabled = status.enabled();
    out.connected = status.connected();
    out.pushedRows = status.pushed_rows();
    out.lagRows = status.lag_rows();
    out.lastPushMs = status.last_push_ms();
    out.lastError = status.last_error();
    return out;
}

psb::service::v1::RetentionPolicy toProto(const psb::store::RetentionConfig& cfg) {
    psb::service::v1::RetentionPolicy out;
    out.set_raw_retention_days(cfg.rawRetentionDays);
    out.set_rollup_retention_days(cfg.rollupRetentionDays);
    return out;
}

psb::store::RetentionConfig fromProto(const psb::service::v1::RetentionPolicy& policy) {
    psb::store::RetentionConfig out;
    out.rawRetentionDays = policy.raw_retention_days();
    out.rollupRetentionDays = policy.rollup_retention_days();
    return out;
}

psb::service::v1::PruneStorageResponse toProto(const psb::store::PruneResult& prune,
                                               bool ok,
                                               const std::string& error) {
    psb::service::v1::PruneStorageResponse out;
    out.set_ok(ok);
    out.set_error(error);
    out.set_deleted_channel_samples(prune.deletedChannelSamples);
    out.set_deleted_board_samples(prune.deletedBoardSamples);
    out.set_deleted_rollups(prune.deletedRollups);
    out.set_deleted_events(prune.deletedEvents);
    out.set_pruned_at_ms(prune.prunedAtMs);
    return out;
}

psb::store::PruneResult fromProto(const psb::service::v1::PruneStorageResponse& prune) {
    psb::store::PruneResult out;
    out.deletedChannelSamples = prune.deleted_channel_samples();
    out.deletedBoardSamples = prune.deleted_board_samples();
    out.deletedRollups = prune.deleted_rollups();
    out.deletedEvents = prune.deleted_events();
    out.prunedAtMs = prune.pruned_at_ms();
    return out;
}

psb::service::v1::QuerySeriesResponse toProto(const psb::store::SeriesResult& series) {
    psb::service::v1::QuerySeriesResponse out;
    out.set_board_id(series.boardId);
    out.set_ch(series.ch);
    out.set_tier(series.tier);
    out.set_current_unit_exp(series.currentUnitExp);
    out.set_has_voltage_unit_exp(true);
    out.set_voltage_unit_exp(series.voltageUnitExp);
    for (const auto& pt : series.points) {
        auto* p = out.add_points();
        p->set_ts_ms(pt.tsMs);
        p->set_sample_count(pt.sampleCount);
        p->set_v_min(pt.vMin);
        p->set_v_max(pt.vMax);
        p->set_v_avg(pt.vAvg);
        p->set_target_v(pt.targetV);
        p->set_i_min_a(pt.iMinA);
        p->set_i_max_a(pt.iMaxA);
        p->set_i_avg_a(pt.iAvgA);
        p->set_status_or(pt.statusOr);
        p->set_fault_or(pt.faultOr);
    }
    for (const auto& ev : series.env) {
        auto* e = out.add_env();
        e->set_ts_ms(ev.tsMs);
        e->set_board_temp_c(ev.boardTempC);
        e->set_board_rh_pct(ev.boardRhPct);
        if (ev.extTempC.has_value()) {
            e->set_has_ext_temp_c(true);
            e->set_ext_temp_c(*ev.extTempC);
        }
        if (ev.extRhPct.has_value()) {
            e->set_has_ext_rh_pct(true);
            e->set_ext_rh_pct(*ev.extRhPct);
        }
        if (ev.extPressHpa.has_value()) {
            e->set_has_ext_press_hpa(true);
            e->set_ext_press_hpa(*ev.extPressHpa);
        }
        e->set_ext_status(ev.extStatus);
    }
    return out;
}

psb::store::SeriesResult fromProto(const psb::service::v1::QuerySeriesResponse& series) {
    psb::store::SeriesResult out;
    out.boardId = series.board_id();
    out.ch = series.ch();
    out.tier = series.tier();
    out.currentUnitExp = series.current_unit_exp();
    out.voltageUnitExp = series.has_voltage_unit_exp() ? series.voltage_unit_exp() : -3;
    out.points.reserve(static_cast<size_t>(series.points_size()));
    for (const auto& pt : series.points()) {
        psb::store::SeriesPoint p;
        p.tsMs = pt.ts_ms();
        p.sampleCount = pt.sample_count();
        p.vMin = pt.v_min();
        p.vMax = pt.v_max();
        p.vAvg = pt.v_avg();
        p.targetV = pt.target_v();
        p.iMinA = pt.i_min_a();
        p.iMaxA = pt.i_max_a();
        p.iAvgA = pt.i_avg_a();
        p.statusOr = pt.status_or();
        p.faultOr = pt.fault_or();
        out.points.push_back(p);
    }
    out.env.reserve(static_cast<size_t>(series.env_size()));
    for (const auto& ev : series.env()) {
        psb::store::EnvSeriesPoint e;
        e.tsMs = ev.ts_ms();
        e.boardTempC = ev.board_temp_c();
        e.boardRhPct = ev.board_rh_pct();
        if (ev.has_ext_temp_c()) {
            e.extTempC = ev.ext_temp_c();
        }
        if (ev.has_ext_rh_pct()) {
            e.extRhPct = ev.ext_rh_pct();
        }
        if (ev.has_ext_press_hpa()) {
            e.extPressHpa = ev.ext_press_hpa();
        }
        e.extStatus = ev.ext_status();
        out.env.push_back(e);
    }
    return out;
}

psb::service::v1::QueryHistogramResponse toProto(const psb::store::HistogramResult& hist) {
    psb::service::v1::QueryHistogramResponse out;
    out.set_board_id(hist.boardId);
    out.set_ch(hist.ch);
    out.set_current_unit_exp(hist.currentUnitExp);
    out.set_has_voltage_unit_exp(true);
    out.set_voltage_unit_exp(hist.voltageUnitExp);
    toProtoAxisHistogram(hist.voltage, out.mutable_voltage());
    toProtoAxisHistogram(hist.current, out.mutable_current());
    return out;
}

psb::store::HistogramResult fromProto(const psb::service::v1::QueryHistogramResponse& hist) {
    psb::store::HistogramResult out;
    out.boardId = hist.board_id();
    out.ch = hist.ch();
    out.currentUnitExp = hist.current_unit_exp();
    out.voltageUnitExp = hist.has_voltage_unit_exp() ? hist.voltage_unit_exp() : -3;
    out.voltage = fromProtoAxisHistogram(hist.voltage());
    out.current = fromProtoAxisHistogram(hist.current());
    return out;
}

psb::service::v1::SearchEpisode toProto(const psb::store::SearchEpisode& ep) {
    psb::service::v1::SearchEpisode out;
    out.set_kind(ep.kind);
    out.set_board_id(ep.boardId);
    out.set_ch(ep.ch);
    out.set_start_ms(ep.startMs);
    out.set_end_ms(ep.endMs);
    out.set_duration_ms(ep.durationMs);
    out.set_sample_count(ep.sampleCount);
    out.set_peak_i_a(ep.peakIA);
    out.set_peak_v(ep.peakV);
    out.set_max_v_err_v(ep.maxVErrV);
    out.set_status_or(ep.statusOr);
    out.set_fault_or(ep.faultOr);
    out.set_summary(ep.summary);
    return out;
}

psb::store::SearchEpisode fromProto(const psb::service::v1::SearchEpisode& ep) {
    psb::store::SearchEpisode out;
    out.kind = ep.kind();
    out.boardId = ep.board_id();
    out.ch = ep.ch();
    out.startMs = ep.start_ms();
    out.endMs = ep.end_ms();
    out.durationMs = ep.duration_ms();
    out.sampleCount = ep.sample_count();
    out.peakIA = ep.peak_i_a();
    out.peakV = ep.peak_v();
    out.maxVErrV = ep.max_v_err_v();
    out.statusOr = ep.status_or();
    out.faultOr = ep.fault_or();
    out.summary = ep.summary();
    return out;
}

psb::service::v1::StoredEvent toProto(const psb::store::StoredEvent& ev) {
    psb::service::v1::StoredEvent out;
    out.set_event_id(ev.eventId);
    out.set_seq(ev.seq);
    out.set_ts_ms(ev.tsMs);
    out.set_kind(ev.kind);
    out.set_source(ev.source);
    out.set_text(ev.text);
    return out;
}

psb::store::StoredEvent fromProto(const psb::service::v1::StoredEvent& ev) {
    psb::store::StoredEvent out;
    out.eventId = ev.event_id();
    out.seq = ev.seq();
    out.tsMs = ev.ts_ms();
    out.kind = ev.kind();
    out.source = ev.source();
    out.text = ev.text();
    return out;
}

} // namespace psb::svc::grpcmap
