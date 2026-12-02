#include "grpc_client.h"

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace psb::svc {

namespace {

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

psb::service::v1::ChannelFaultCommand toProto(psb::ChannelFaultCommand command) {
    switch (command) {
    case psb::ChannelFaultCommand::None:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED;
    case psb::ChannelFaultCommand::ClearActiveFaultBlock:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE;
    case psb::ChannelFaultCommand::ClearFaultHistory:
        return psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_HISTORY;
    }
    return psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED;
}

psb::service::v1::ParamAction toProto(psb::ParamAction action) {
    switch (action) {
    case psb::ParamAction::None:
        return psb::service::v1::PARAM_ACTION_UNSPECIFIED;
    case psb::ParamAction::Save:
        return psb::service::v1::PARAM_ACTION_SAVE;
    case psb::ParamAction::Load:
        return psb::service::v1::PARAM_ACTION_LOAD;
    case psb::ParamAction::FactoryReset:
        return psb::service::v1::PARAM_ACTION_FACTORY_RESET;
    case psb::ParamAction::SoftwareReset:
        return psb::service::v1::PARAM_ACTION_SOFTWARE_RESET;
    }
    return psb::service::v1::PARAM_ACTION_UNSPECIFIED;
}

psb::service::v1::TopologyConfigInput toProto(const TopologyConfig& topology) {
    psb::service::v1::TopologyConfigInput out;
    for (const auto& bus : topology.buses) {
        auto* busOut = out.add_buses();
        busOut->set_name(bus.name);
        busOut->set_port(bus.port);
        busOut->set_baud_rate(bus.baudRate);
        for (const auto& board : bus.boards) {
            auto* boardOut = busOut->add_boards();
            boardOut->set_nickname(board.nickname);
            boardOut->set_slave_id(board.slaveId);
            for (const auto& alias : board.channelAliases) {
                boardOut->add_channel_aliases(alias);
            }
        }
    }
    for (const auto& group : topology.groups) {
        auto* groupOut = out.add_groups();
        groupOut->set_name(group.name);
        for (const auto& channel : group.channels) {
            auto* channelOut = groupOut->add_channels();
            channelOut->set_board(channel.boardNickname);
            channelOut->set_channel(channel.channelIndex);
            channelOut->set_alias(channel.alias);
        }
    }
    return out;
}

psb::service::v1::OperatorContext toProtoOperator(const GatewayCommandContext& command) {
    psb::service::v1::OperatorContext out;
    out.set_operator_id(command.operatorId);
    out.set_display_name(command.displayName);
    out.set_credential_type(command.credentialType);
    out.set_client_kind("gateway");
    for (const auto& role : command.roles) {
        out.add_roles(role);
    }
    return out;
}

void applyGatewayMetadata(grpc::ClientContext& ctx, const GatewayCommandContext& command) {
    ctx.AddMetadata("x-psb-client-kind", "gateway");
    ctx.AddMetadata("x-psb-operator-id", command.operatorId);
    ctx.AddMetadata("x-psb-operator-display-name", command.displayName);
    ctx.AddMetadata("x-psb-credential-type", command.credentialType);
    ctx.AddMetadata("x-psb-expected-lease-id", command.expectedLeaseId);
    for (const auto& role : command.roles) {
        ctx.AddMetadata("x-psb-operator-role", role);
    }
}

psb::service::v1::ServiceCommandResponse finishCommandRpc(
    const grpc::Status& status,
    const psb::service::v1::ServiceCommandResponse& response) {
    if (status.ok()) {
        return response;
    }
    throw GrpcCommandError(status.error_code(), status.error_message());
}

psb::service::v1::WriteLeaseResponse finishLeaseRpc(
    const grpc::Status& status,
    const psb::service::v1::WriteLeaseResponse& response) {
    if (status.ok()) {
        return response;
    }
    throw std::runtime_error(status.error_message());
}

} // namespace

GrpcCommandError::GrpcCommandError(grpc::StatusCode code, const std::string& message)
    : std::runtime_error(message),
      m_code(code) {}

grpc::StatusCode GrpcCommandError::code() const {
    return m_code;
}

GrpcClient::GrpcClient(const std::string& socketPath) {
    auto channel = grpc::CreateChannel("unix:" + socketPath, grpc::InsecureChannelCredentials());
    m_stub = psb::service::v1::PsbService::NewStub(channel);
}

psb::service::v1::HealthResponse GrpcClient::health() {
    grpc::ClientContext ctx;
    psb::service::v1::HealthRequest req;
    psb::service::v1::HealthResponse resp;
    auto status = m_stub->Health(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::TopologySnapshot GrpcClient::topology() {
    grpc::ClientContext ctx;
    psb::service::v1::GetTopologyRequest req;
    psb::service::v1::TopologySnapshot resp;
    auto status = m_stub->GetTopology(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceSnapshot GrpcClient::snapshot() {
    grpc::ClientContext ctx;
    psb::service::v1::GetSnapshotRequest req;
    psb::service::v1::ServiceSnapshot resp;
    auto status = m_stub->GetSnapshot(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceCommandResponse GrpcClient::disconnectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::DisconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->DisconnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::disconnectBoard(const std::string& boardId,
                                                                      const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::DisconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->DisconnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::connectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::ConnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ConnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::connectBoard(const std::string& boardId,
                                                                  const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::ConnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ConnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::reconnectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::ReconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ReconnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::reconnectBoard(const std::string& boardId,
                                                                    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::ReconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ReconnectBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setOperatingMode(const std::string& boardId,
                                                                      psb::OpMode mode) {
    grpc::ClientContext ctx;
    psb::service::v1::SetOperatingModeRequest req;
    req.set_board_id(boardId);
    req.set_mode(toProto(mode));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetOperatingMode(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setOperatingMode(
    const std::string& boardId,
    psb::OpMode mode,
    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::SetOperatingModeRequest req;
    req.set_board_id(boardId);
    req.set_mode(toProto(mode));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetOperatingMode(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t intervalSec) {
    grpc::ClientContext ctx;
    psb::service::v1::SetExtEnvPollIntervalRequest req;
    req.set_board_id(boardId);
    req.set_interval_sec(intervalSec);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetExtEnvPollInterval(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t intervalSec,
    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::SetExtEnvPollIntervalRequest req;
    req.set_board_id(boardId);
    req.set_interval_sec(intervalSec);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetExtEnvPollInterval(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setConfiguredTargetVoltage(const std::string& boardId,
                                                                                int channelIndex,
                                                                                int16_t raw) {
    grpc::ClientContext ctx;
    psb::service::v1::SetConfiguredTargetVoltageRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_target_voltage_raw(raw);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetConfiguredTargetVoltage(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setConfiguredTargetVoltage(
    const std::string& boardId,
    int channelIndex,
    int16_t raw,
    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::SetConfiguredTargetVoltageRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_target_voltage_raw(raw);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SetConfiguredTargetVoltage(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendOutputAction(const std::string& boardId,
                                                                      int channelIndex,
                                                                      psb::OutputAction action) {
    grpc::ClientContext ctx;
    psb::service::v1::SendOutputActionRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_action(toProto(action));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendOutputAction(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendOutputAction(
    const std::string& boardId,
    int channelIndex,
    psb::OutputAction action,
    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::SendOutputActionRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_action(toProto(action));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendOutputAction(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command) {
    grpc::ClientContext ctx;
    psb::service::v1::SendChannelFaultCommandRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_command(toProto(command));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendChannelFaultCommand(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command,
    const GatewayCommandContext& gatewayCommand) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, gatewayCommand);
    psb::service::v1::SendChannelFaultCommandRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_command(toProto(command));
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendChannelFaultCommand(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendParamAction(const std::string& boardId,
                                                                     std::optional<int> channelIndex,
                                                                     psb::ParamAction action) {
    grpc::ClientContext ctx;
    psb::service::v1::SendParamActionRequest req;
    req.set_board_id(boardId);
    req.set_action(toProto(action));
    if (channelIndex.has_value()) {
        req.set_scope(psb::service::v1::PARAM_SCOPE_CHANNEL);
        req.set_channel_index(*channelIndex);
    } else {
        req.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    }
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendParamAction(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendParamAction(
    const std::string& boardId,
    std::optional<int> channelIndex,
    psb::ParamAction action,
    const GatewayCommandContext& command) {
    grpc::ClientContext ctx;
    applyGatewayMetadata(ctx, command);
    psb::service::v1::SendParamActionRequest req;
    req.set_board_id(boardId);
    req.set_action(toProto(action));
    if (channelIndex.has_value()) {
        req.set_scope(psb::service::v1::PARAM_SCOPE_CHANNEL);
        req.set_channel_index(*channelIndex);
    } else {
        req.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    }
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SendParamAction(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::replaceTopology(const TopologyConfig& topology,
                                                                     bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::ReplaceTopologyRequest req;
    *req.mutable_topology() = toProto(topology);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ReplaceTopology(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameBoard(const std::string& previousBoardId,
                                                                 const std::string& nextBoardId,
                                                                 bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RenameBoardRequest req;
    req.set_previous_board_id(previousBoardId);
    req.set_next_board_id(nextBoardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RenameBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameGroup(const std::string& previousGroupId,
                                                                 const std::string& nextGroupId,
                                                                 bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RenameGroupRequest req;
    req.set_previous_group_id(previousGroupId);
    req.set_next_group_id(nextGroupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RenameGroup(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameGroupChannel(const std::string& groupId,
                                                                        const std::string& previousAlias,
                                                                        const std::string& nextAlias,
                                                                        bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RenameGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_previous_alias(previousAlias);
    req.set_next_alias(nextAlias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RenameGroupChannel(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addGroup(const std::string& groupId,
                                                              bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::AddGroupRequest req;
    req.set_group_id(groupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->AddGroup(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addGroupChannel(const std::string& groupId,
                                                                     const std::string& boardId,
                                                                     int channelIndex,
                                                                     const std::string& alias,
                                                                     bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::AddGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_alias(alias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->AddGroupChannel(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeBoard(const std::string& boardId,
                                                                 bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RemoveBoardRequest req;
    req.set_board_id(boardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RemoveBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addBoard(const std::string& busName,
                                                              const std::string& port,
                                                              int baudRate,
                                                              int slaveId,
                                                              const std::string& boardId,
                                                              bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::AddBoardRequest req;
    req.set_bus_name(busName);
    req.set_port(port);
    req.set_baud_rate(baudRate);
    req.set_slave_id(slaveId);
    req.set_board_id(boardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->AddBoard(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeGroup(const std::string& groupId,
                                                                 bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RemoveGroupRequest req;
    req.set_group_id(groupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RemoveGroup(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeGroupChannel(const std::string& groupId,
                                                                        const std::string& alias,
                                                                        bool persist) {
    grpc::ClientContext ctx;
    psb::service::v1::RemoveGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_alias(alias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->RemoveGroupChannel(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::ServiceCommandResponse GrpcClient::saveTopology() {
    grpc::ClientContext ctx;
    psb::service::v1::SaveTopologyRequest req;
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->SaveTopology(&ctx, req, &resp);
    return finishCommandRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::getWriteLease() {
    grpc::ClientContext ctx;
    psb::service::v1::GetWriteLeaseRequest req;
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->GetWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::acquireWriteLease(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    grpc::ClientContext ctx;
    psb::service::v1::AcquireWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->AcquireWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::renewWriteLease(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    grpc::ClientContext ctx;
    psb::service::v1::RenewWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    req.set_expected_lease_id(op.expectedLeaseId);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->RenewWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::releaseWriteLease(
    const GatewayCommandContext& op) {
    grpc::ClientContext ctx;
    psb::service::v1::ReleaseWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->ReleaseWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::closeWriteLeaseParticipant(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    grpc::ClientContext ctx;
    psb::service::v1::CloseWriteLeaseParticipantRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->CloseWriteLeaseParticipant(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::forceReleaseWriteLease(
    const GatewayCommandContext& op,
    const std::string& reason) {
    grpc::ClientContext ctx;
    psb::service::v1::ForceReleaseWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_reason(reason);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->ForceReleaseWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

psb::service::v1::WriteLeaseResponse GrpcClient::forceAcquireWriteLease(
    const GatewayCommandContext& op,
    const std::string& reason) {
    grpc::ClientContext ctx;
    psb::service::v1::ForceAcquireWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_reason(reason);
    psb::service::v1::WriteLeaseResponse resp;
    auto status = m_stub->ForceAcquireWriteLease(&ctx, req, &resp);
    return finishLeaseRpc(status, resp);
}

std::vector<psb::service::v1::ServiceEvent> GrpcClient::getEvents(uint64_t afterSequence,
                                                                   size_t limit) {
    grpc::ClientContext ctx;
    ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(2));
    psb::service::v1::GetEventsRequest req;
    req.set_after_sequence(afterSequence);
    req.set_limit(static_cast<uint32_t>(limit));
    psb::service::v1::GetEventsResponse resp;
    const auto status = m_stub->GetEvents(&ctx, req, &resp);
    if (!status.ok()) {
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return std::vector<psb::service::v1::ServiceEvent>(resp.events().begin(), resp.events().end());
}

void GrpcClient::subscribeEvents(
    grpc::ClientContext& ctx,
    uint64_t afterSequence,
    const std::function<bool(const psb::service::v1::ServiceEvent&)>& onEvent) {
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = m_stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        if (!onEvent(event)) {
            ctx.TryCancel();
            break;
        }
    }
    const auto status = reader->Finish();
    if (!status.ok() && status.error_code() != grpc::StatusCode::CANCELLED) {
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
}

std::vector<psb::service::v1::ServiceEvent> GrpcClient::events(uint64_t afterSequence,
                                                               size_t limit,
                                                               std::chrono::milliseconds timeout) {
    grpc::ClientContext ctx;
    ctx.set_deadline(std::chrono::system_clock::now() + timeout);
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = m_stub->SubscribeEvents(&ctx, req);

    std::vector<psb::service::v1::ServiceEvent> events;
    psb::service::v1::ServiceEvent event;
    while ((limit == 0 || events.size() < limit) && reader->Read(&event)) {
        events.push_back(event);
    }

    if (limit > 0 && events.size() >= limit) {
        ctx.TryCancel();
    }
    const auto status = reader->Finish();
    if (!status.ok() && status.error_code() != grpc::StatusCode::DEADLINE_EXCEEDED &&
        status.error_code() != grpc::StatusCode::CANCELLED) {
        throw std::runtime_error(status.error_message());
    }
    return events;
}

int GrpcClient::watch(uint64_t afterSequence) {
    grpc::ClientContext ctx;
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = m_stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        std::cout << event.sequence() << " " << event.source() << " " << event.text() << "\n";
    }
    auto status = reader->Finish();
    if (!status.ok()) {
        std::cerr << status.error_message() << "\n";
    }
    return status.ok() ? 0 : 1;
}

} // namespace psb::svc
