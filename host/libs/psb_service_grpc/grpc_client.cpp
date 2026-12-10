// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_client.h"

#include "grpc_mapping.h"

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace psb::svc {

namespace {

std::string normalizeGrpcTarget(const std::string& raw) {
    if (raw.empty()) {
        return "unix:/run/psb/psb-svc.sock";
    }
    if (raw.rfind("unix:", 0) == 0 || raw.find("://") != std::string::npos) {
        return raw;
    }
    if (raw.front() == '/') {
        return "unix:" + raw;
    }
    return raw;
}

std::string loadPemOrInline(const std::string& spec) {
    if (spec.empty()) {
        return {};
    }
    if (spec.find("-----BEGIN") != std::string::npos) {
        return spec;
    }
    std::ifstream in(spec, std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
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
    throw GrpcCommandError(status.error_code(), status.error_message());
}

} // namespace

GrpcCommandError::GrpcCommandError(grpc::StatusCode code, const std::string& message)
    : std::runtime_error(message), m_code(code) {}

grpc::StatusCode GrpcCommandError::code() const { return m_code; }

GrpcClient::GrpcClient(const std::string& targetOrSocketPath) {
    m_options.target = targetOrSocketPath;
    std::lock_guard<std::mutex> lock(m_channelMutex);
    recreateChannelLocked();
}

GrpcClient::GrpcClient(GrpcClientOptions options)
    : m_options(std::move(options)) {
    std::lock_guard<std::mutex> lock(m_channelMutex);
    recreateChannelLocked();
}

void GrpcClient::resetChannel() {
    std::lock_guard<std::mutex> lock(m_channelMutex);
    recreateChannelLocked();
}

void GrpcClient::recreateChannelLocked() {
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
    args.SetInt(GRPC_ARG_INITIAL_RECONNECT_BACKOFF_MS, 50);
    args.SetInt(GRPC_ARG_MAX_RECONNECT_BACKOFF_MS, 150);
    args.SetInt(GRPC_ARG_DNS_MIN_TIME_BETWEEN_RESOLUTIONS_MS, 50);
    // Keepalive matches server settings cleanly without setting MIN_RECONNECT_BACKOFF_MS.

    std::shared_ptr<grpc::ChannelCredentials> creds;
    if (m_options.useTls || !m_options.tlsRootCertsPem.empty() || !m_options.tlsCertPem.empty()) {
        grpc::SslCredentialsOptions sslOpts;
        sslOpts.pem_root_certs = loadPemOrInline(m_options.tlsRootCertsPem);
        sslOpts.pem_cert_chain = loadPemOrInline(m_options.tlsCertPem);
        sslOpts.pem_private_key = loadPemOrInline(m_options.tlsKeyPem);
        creds = grpc::SslCredentials(sslOpts);
    } else {
        creds = grpc::InsecureChannelCredentials();
    }

    m_channel = grpc::CreateCustomChannel(normalizeGrpcTarget(m_options.target), creds, args);
    m_stub = psb::service::v1::PsbService::NewStub(m_channel);
}

std::shared_ptr<psb::service::v1::PsbService::Stub> GrpcClient::acquireStub() {
    std::lock_guard<std::mutex> lock(m_channelMutex);
    if (!m_stub) {
        recreateChannelLocked();
    }
    return m_stub;
}

void GrpcClient::resetChannelIfSameStub(
    const std::shared_ptr<psb::service::v1::PsbService::Stub>& used) {
    std::lock_guard<std::mutex> lock(m_channelMutex);
    if (m_stub == used) {
        recreateChannelLocked();
    }
}

void GrpcClient::prepareContext(grpc::ClientContext& ctx,
                                int timeoutMs,
                                const GatewayCommandContext* gw,
                                const std::string& apiKeyOverride) const {
    if (timeoutMs > 0) {
        ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::milliseconds(timeoutMs));
    }
    const std::string& effectiveKey = !apiKeyOverride.empty() ? apiKeyOverride : m_options.apiKey;
    if (!effectiveKey.empty()) {
        ctx.AddMetadata("x-psb-api-key", effectiveKey);
    }
    if (gw != nullptr) {
        applyGatewayMetadata(ctx, *gw);
    }
}

psb::service::v1::HealthResponse GrpcClient::health() {
    psb::service::v1::HealthRequest req;
    psb::service::v1::HealthResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.Health(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::GetAuthStatusResponse GrpcClient::getAuthStatus(
    const std::string& apiKeyOverride) {
    psb::service::v1::GetAuthStatusRequest req;
    psb::service::v1::GetAuthStatusResponse resp;
    callReadUnary(
        [&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
            return stub.GetAuthStatus(&ctx, req, &resp);
        },
        m_options.defaultTimeoutMs,
        apiKeyOverride);
    return resp;
}

psb::service::v1::TopologySnapshot GrpcClient::topology() {
    psb::service::v1::GetTopologyRequest req;
    psb::service::v1::TopologySnapshot resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetTopology(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::ServiceSnapshot GrpcClient::snapshot() {
    psb::service::v1::GetSnapshotRequest req;
    psb::service::v1::ServiceSnapshot resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetSnapshot(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::BoardSnapshot GrpcClient::getBoard(const std::string& boardId) {
    psb::service::v1::GetBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::BoardSnapshot resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetBoard(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::GroupSnapshot GrpcClient::getGroup(const std::string& groupId) {
    psb::service::v1::GetGroupRequest req;
    req.set_group_id(groupId);
    psb::service::v1::GroupSnapshot resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetGroup(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::ListSerialPortsResponse GrpcClient::listSerialPorts() {
    psb::service::v1::ListSerialPortsRequest req;
    psb::service::v1::ListSerialPortsResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.ListSerialPorts(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::ScanSerialPortResponse GrpcClient::scanSerialPort(
    const std::string& port,
    int baudRate,
    int startSlaveId,
    int endSlaveId,
    const GatewayCommandContext* gw) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    prepareContext(ctx, m_options.longTimeoutMs, gw);
    psb::service::v1::ScanSerialPortRequest req;
    req.set_port(port);
    req.set_baud_rate(baudRate);
    req.set_start_slave_id(startSlaveId);
    req.set_end_slave_id(endSlaveId);
    psb::service::v1::ScanSerialPortResponse resp;
    const auto status = stub->ScanSerialPort(&ctx, req, &resp);
    if (!status.ok()) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return resp;
}

psb::service::v1::ExportTopologyTomlResponse GrpcClient::exportTopologyToml() {
    psb::service::v1::ExportTopologyTomlRequest req;
    psb::service::v1::ExportTopologyTomlResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.ExportTopologyToml(&ctx, req, &resp);
    });
    return resp;
}

#define PSB_RUN_CMD(STUB_CALL, REQ_OBJ, RESP_OBJ, GW_PTR) \
    do { \
        auto stub = acquireStub(); \
        grpc::ClientContext ctx; \
        prepareContext(ctx, m_options.defaultTimeoutMs, (GW_PTR)); \
        const auto status = stub->STUB_CALL(&ctx, (REQ_OBJ), &(RESP_OBJ)); \
        if (!status.ok() && status.error_code() == grpc::StatusCode::UNAVAILABLE) { \
            resetChannelIfSameStub(stub); \
        } \
        return finishCommandRpc(status, (RESP_OBJ)); \
    } while (false)

psb::service::v1::ServiceCommandResponse GrpcClient::disconnectBoard(const std::string& boardId) {
    psb::service::v1::DisconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(DisconnectBoard, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::disconnectBoard(
    const std::string& boardId,
    const GatewayCommandContext& command) {
    psb::service::v1::DisconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(DisconnectBoard, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::connectBoard(const std::string& boardId) {
    psb::service::v1::ConnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ConnectBoard, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::connectBoard(
    const std::string& boardId,
    const GatewayCommandContext& command) {
    psb::service::v1::ConnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ConnectBoard, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::reconnectBoard(const std::string& boardId) {
    psb::service::v1::ReconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ReconnectBoard, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::reconnectBoard(
    const std::string& boardId,
    const GatewayCommandContext& command) {
    psb::service::v1::ReconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ReconnectBoard, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setOperatingMode(const std::string& boardId,
                                                                      psb::OpMode mode) {
    psb::service::v1::SetOperatingModeRequest req;
    req.set_board_id(boardId);
    req.set_mode(grpcmap::toProto(mode));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetOperatingMode, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setOperatingMode(
    const std::string& boardId,
    psb::OpMode mode,
    const GatewayCommandContext& command) {
    psb::service::v1::SetOperatingModeRequest req;
    req.set_board_id(boardId);
    req.set_mode(grpcmap::toProto(mode));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetOperatingMode, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setStartupChannelPolicy(
    const std::string& boardId,
    uint16_t policy,
    const GatewayCommandContext* gw) {
    psb::service::v1::SetStartupChannelPolicyRequest req;
    req.set_board_id(boardId);
    req.set_startup_policy(policy);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetStartupChannelPolicy, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t intervalSec) {
    psb::service::v1::SetExtEnvPollIntervalRequest req;
    req.set_board_id(boardId);
    req.set_interval_sec(intervalSec);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetExtEnvPollInterval, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t intervalSec,
    const GatewayCommandContext& command) {
    psb::service::v1::SetExtEnvPollIntervalRequest req;
    req.set_board_id(boardId);
    req.set_interval_sec(intervalSec);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetExtEnvPollInterval, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setConfiguredTargetVoltage(
    const std::string& boardId,
    int channelIndex,
    int16_t raw) {
    psb::service::v1::SetConfiguredTargetVoltageRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_target_voltage_raw(raw);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetConfiguredTargetVoltage, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setConfiguredTargetVoltage(
    const std::string& boardId,
    int channelIndex,
    int16_t raw,
    const GatewayCommandContext& command) {
    psb::service::v1::SetConfiguredTargetVoltageRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_target_voltage_raw(raw);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetConfiguredTargetVoltage, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendOutputAction(const std::string& boardId,
                                                                      int channelIndex,
                                                                      psb::OutputAction action) {
    psb::service::v1::SendOutputActionRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_action(grpcmap::toProto(action));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendOutputAction, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendOutputAction(
    const std::string& boardId,
    int channelIndex,
    psb::OutputAction action,
    const GatewayCommandContext& command) {
    psb::service::v1::SendOutputActionRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_action(grpcmap::toProto(action));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendOutputAction, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command) {
    psb::service::v1::SendChannelFaultCommandRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_command(grpcmap::toProto(command));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendChannelFaultCommand, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command,
    const GatewayCommandContext& ctxCmd) {
    psb::service::v1::SendChannelFaultCommandRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_command(grpcmap::toProto(command));
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendChannelFaultCommand, req, resp, &ctxCmd);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendParamAction(
    const std::string& boardId,
    std::optional<int> channelIndex,
    psb::ParamAction action) {
    psb::service::v1::SendParamActionRequest req;
    req.set_board_id(boardId);
    if (channelIndex.has_value()) {
        req.set_scope(psb::service::v1::PARAM_SCOPE_CHANNEL);
        req.set_channel_index(*channelIndex);
    } else {
        req.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    }
    switch (action) {
    case psb::ParamAction::Save:
        req.set_action(psb::service::v1::PARAM_ACTION_SAVE);
        break;
    case psb::ParamAction::Load:
        req.set_action(psb::service::v1::PARAM_ACTION_LOAD);
        break;
    case psb::ParamAction::FactoryReset:
        req.set_action(psb::service::v1::PARAM_ACTION_FACTORY_RESET);
        break;
    case psb::ParamAction::SoftwareReset:
        req.set_action(psb::service::v1::PARAM_ACTION_SOFTWARE_RESET);
        break;
    default:
        req.set_action(psb::service::v1::PARAM_ACTION_UNSPECIFIED);
        break;
    }
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendParamAction, req, resp, nullptr);
}

psb::service::v1::ServiceCommandResponse GrpcClient::sendParamAction(
    const std::string& boardId,
    std::optional<int> channelIndex,
    psb::ParamAction action,
    const GatewayCommandContext& command) {
    psb::service::v1::SendParamActionRequest req;
    req.set_board_id(boardId);
    if (channelIndex.has_value()) {
        req.set_scope(psb::service::v1::PARAM_SCOPE_CHANNEL);
        req.set_channel_index(*channelIndex);
    } else {
        req.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    }
    switch (action) {
    case psb::ParamAction::Save:
        req.set_action(psb::service::v1::PARAM_ACTION_SAVE);
        break;
    case psb::ParamAction::Load:
        req.set_action(psb::service::v1::PARAM_ACTION_LOAD);
        break;
    case psb::ParamAction::FactoryReset:
        req.set_action(psb::service::v1::PARAM_ACTION_FACTORY_RESET);
        break;
    case psb::ParamAction::SoftwareReset:
        req.set_action(psb::service::v1::PARAM_ACTION_SOFTWARE_RESET);
        break;
    default:
        req.set_action(psb::service::v1::PARAM_ACTION_UNSPECIFIED);
        break;
    }
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SendParamAction, req, resp, &command);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setChannelRampConfig(
    const std::string& boardId,
    int channelIndex,
    uint16_t upStepRaw,
    uint16_t upInterval,
    uint16_t downStepRaw,
    uint16_t downInterval,
    const GatewayCommandContext* gw) {
    psb::service::v1::SetChannelRampConfigRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_up_step_raw(upStepRaw);
    req.set_up_interval(upInterval);
    req.set_down_step_raw(downStepRaw);
    req.set_down_interval(downInterval);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetChannelRampConfig, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setChannelCurrentProtection(
    const std::string& boardId,
    int channelIndex,
    psb::ProtectionMode mode,
    psb::OutputAction outputAction,
    int16_t thresholdRaw,
    uint16_t safeBandPct,
    uint16_t derateStepRaw,
    const GatewayCommandContext* gw) {
    psb::service::v1::SetChannelCurrentProtectionRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_mode(grpcmap::toProto(mode));
    req.set_output_action(grpcmap::toProto(outputAction));
    req.set_threshold_raw(thresholdRaw);
    req.set_safe_band_pct(safeBandPct);
    req.set_derate_step_raw(derateStepRaw);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetChannelCurrentProtection, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setChannelRecovery(
    const std::string& boardId,
    int channelIndex,
    psb::RecoveryPolicy policy,
    uint16_t delay,
    uint16_t maxCount,
    uint16_t window,
    const GatewayCommandContext* gw) {
    psb::service::v1::SetChannelRecoveryRequest req;
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_policy(grpcmap::toProto(policy));
    req.set_auto_retry_delay(delay);
    req.set_auto_retry_max_count(maxCount);
    req.set_auto_retry_window(window);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetChannelRecovery, req, resp, gw);
}

psb::service::v1::AllOutputsOffResponse GrpcClient::allOutputsOff(
    bool immediate,
    const std::string& boardIdFilter,
    const std::string& groupIdFilter,
    const GatewayCommandContext* gw) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    prepareContext(ctx, m_options.defaultTimeoutMs, gw);
    psb::service::v1::AllOutputsOffRequest req;
    req.set_immediate(immediate);
    req.set_board_id_filter(boardIdFilter);
    req.set_group_id_filter(groupIdFilter);
    psb::service::v1::AllOutputsOffResponse resp;
    const auto status = stub->AllOutputsOff(&ctx, req, &resp);
    if (!status.ok()) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceCommandResponse GrpcClient::replaceTopology(
    const TopologyConfig& topology,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::ReplaceTopologyRequest req;
    *req.mutable_topology() = grpcmap::toTopologyInputProto(topology);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ReplaceTopology, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::replaceTopologyToml(
    const std::string& toml,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::ReplaceTopologyTomlRequest req;
    req.set_toml(toml);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(ReplaceTopologyToml, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameBoard(
    const std::string& previousBoardId,
    const std::string& nextBoardId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RenameBoardRequest req;
    req.set_previous_board_id(previousBoardId);
    req.set_next_board_id(nextBoardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RenameBoard, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::setBoardChannelAliases(
    const std::string& boardId,
    const std::vector<std::string>& channelAliases,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::SetBoardChannelAliasesRequest req;
    req.set_board_id(boardId);
    for (const auto& alias : channelAliases) {
        req.add_channel_aliases(alias);
    }
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SetBoardChannelAliases, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameGroup(
    const std::string& previousGroupId,
    const std::string& nextGroupId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RenameGroupRequest req;
    req.set_previous_group_id(previousGroupId);
    req.set_next_group_id(nextGroupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RenameGroup, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::renameGroupChannel(
    const std::string& groupId,
    const std::string& previousAlias,
    const std::string& nextAlias,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RenameGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_previous_alias(previousAlias);
    req.set_next_alias(nextAlias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RenameGroupChannel, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addGroup(
    const std::string& groupId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::AddGroupRequest req;
    req.set_group_id(groupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(AddGroup, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addGroupChannel(
    const std::string& groupId,
    const std::string& boardId,
    int channelIndex,
    const std::string& alias,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::AddGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_board_id(boardId);
    req.set_channel_index(channelIndex);
    req.set_alias(alias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(AddGroupChannel, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeBoard(
    const std::string& boardId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RemoveBoardRequest req;
    req.set_board_id(boardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RemoveBoard, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::addBoard(
    const std::string& busName,
    const std::string& port,
    int baudRate,
    int slaveId,
    const std::string& boardId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::AddBoardRequest req;
    req.set_bus_name(busName);
    req.set_port(port);
    req.set_baud_rate(baudRate);
    req.set_slave_id(slaveId);
    req.set_board_id(boardId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(AddBoard, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeGroup(
    const std::string& groupId,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RemoveGroupRequest req;
    req.set_group_id(groupId);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RemoveGroup, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::removeGroupChannel(
    const std::string& groupId,
    const std::string& alias,
    bool persist,
    const GatewayCommandContext* gw) {
    psb::service::v1::RemoveGroupChannelRequest req;
    req.set_group_id(groupId);
    req.set_alias(alias);
    req.set_persist(persist);
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(RemoveGroupChannel, req, resp, gw);
}

psb::service::v1::ServiceCommandResponse GrpcClient::saveTopology(
    const GatewayCommandContext* gw) {
    psb::service::v1::SaveTopologyRequest req;
    psb::service::v1::ServiceCommandResponse resp;
    PSB_RUN_CMD(SaveTopology, req, resp, gw);
}

#undef PSB_RUN_CMD

psb::service::v1::WriteLeaseResponse GrpcClient::getWriteLease() {
    psb::service::v1::GetWriteLeaseRequest req;
    psb::service::v1::WriteLeaseResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetWriteLease(&ctx, req, &resp);
    });
    return resp;
}

#define PSB_RUN_LEASE(STUB_CALL, REQ_OBJ, RESP_OBJ, GW_PTR) \
    do { \
        auto stub = acquireStub(); \
        grpc::ClientContext ctx; \
        prepareContext(ctx, m_options.defaultTimeoutMs, (GW_PTR)); \
        const auto status = stub->STUB_CALL(&ctx, (REQ_OBJ), &(RESP_OBJ)); \
        if (!status.ok() && status.error_code() == grpc::StatusCode::UNAVAILABLE) { \
            resetChannelIfSameStub(stub); \
        } \
        return finishLeaseRpc(status, (RESP_OBJ)); \
    } while (false)

psb::service::v1::WriteLeaseResponse GrpcClient::acquireWriteLease(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    psb::service::v1::AcquireWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(AcquireWriteLease, req, resp, &op);
}

psb::service::v1::WriteLeaseResponse GrpcClient::renewWriteLease(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    psb::service::v1::RenewWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    req.set_expected_lease_id(op.expectedLeaseId);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(RenewWriteLease, req, resp, &op);
}

psb::service::v1::WriteLeaseResponse GrpcClient::releaseWriteLease(
    const GatewayCommandContext& op) {
    psb::service::v1::ReleaseWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(ReleaseWriteLease, req, resp, &op);
}

psb::service::v1::WriteLeaseResponse GrpcClient::closeWriteLeaseParticipant(
    const GatewayCommandContext& op,
    const std::string& participantId) {
    psb::service::v1::CloseWriteLeaseParticipantRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_participant_id(participantId);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(CloseWriteLeaseParticipant, req, resp, &op);
}

psb::service::v1::WriteLeaseResponse GrpcClient::forceReleaseWriteLease(
    const GatewayCommandContext& op,
    const std::string& reason) {
    psb::service::v1::ForceReleaseWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_reason(reason);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(ForceReleaseWriteLease, req, resp, &op);
}

psb::service::v1::WriteLeaseResponse GrpcClient::forceAcquireWriteLease(
    const GatewayCommandContext& op,
    const std::string& reason) {
    psb::service::v1::ForceAcquireWriteLeaseRequest req;
    *req.mutable_operator_() = toProtoOperator(op);
    req.set_reason(reason);
    psb::service::v1::WriteLeaseResponse resp;
    PSB_RUN_LEASE(ForceAcquireWriteLease, req, resp, &op);
}

#undef PSB_RUN_LEASE

std::vector<psb::service::v1::ServiceEvent> GrpcClient::getEvents(uint64_t afterSequence,
                                                                   size_t limit) {
    psb::service::v1::GetEventsRequest req;
    req.set_after_sequence(afterSequence);
    req.set_limit(static_cast<uint32_t>(limit));
    psb::service::v1::GetEventsResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetEvents(&ctx, req, &resp);
    });
    return std::vector<psb::service::v1::ServiceEvent>(resp.events().begin(), resp.events().end());
}

void GrpcClient::subscribeEvents(
    grpc::ClientContext& ctx,
    uint64_t afterSequence,
    const std::function<bool(const psb::service::v1::ServiceEvent&)>& onEvent) {
    auto stub = acquireStub();
    if (!m_options.apiKey.empty()) {
        ctx.AddMetadata("x-psb-api-key", m_options.apiKey);
    }
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        if (!onEvent(event)) {
            ctx.TryCancel();
            break;
        }
    }
    const auto status = reader->Finish();
    if (!status.ok() && status.error_code() != grpc::StatusCode::CANCELLED) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
}

std::vector<psb::service::v1::ServiceEvent> GrpcClient::events(uint64_t afterSequence,
                                                               size_t limit,
                                                               std::chrono::milliseconds timeout) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    prepareContext(ctx, static_cast<int>(timeout.count()), nullptr);
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = stub->SubscribeEvents(&ctx, req);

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
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return events;
}

int GrpcClient::watch(uint64_t afterSequence) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    if (!m_options.apiKey.empty()) {
        ctx.AddMetadata("x-psb-api-key", m_options.apiKey);
    }
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        std::cout << event.sequence() << " " << event.source() << " " << event.text() << "\n";
    }
    auto status = reader->Finish();
    if (!status.ok()) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        std::cerr << status.error_message() << "\n";
    }
    return status.ok() ? 0 : 1;
}

psb::service::v1::GetStorageHealthResponse GrpcClient::getStorageHealth() {
    psb::service::v1::GetStorageHealthRequest req;
    psb::service::v1::GetStorageHealthResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetStorageHealth(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::QuerySeriesResponse GrpcClient::querySeries(const std::string& boardId,
                                                              int ch,
                                                              int64_t fromMs,
                                                              int64_t toMs,
                                                              int maxBuckets) {
    psb::service::v1::QuerySeriesRequest req;
    req.set_board_id(boardId);
    req.set_ch(ch);
    req.set_from_ms(fromMs);
    req.set_to_ms(toMs);
    req.set_max_buckets(maxBuckets);
    psb::service::v1::QuerySeriesResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.QuerySeries(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::QueryHistogramResponse GrpcClient::queryHistogram(const std::string& boardId,
                                                                    int ch,
                                                                    int64_t fromMs,
                                                                    int64_t toMs,
                                                                    int binCount) {
    psb::service::v1::QueryHistogramRequest req;
    req.set_board_id(boardId);
    req.set_ch(ch);
    req.set_from_ms(fromMs);
    req.set_to_ms(toMs);
    req.set_bin_count(binCount);
    psb::service::v1::QueryHistogramResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.QueryHistogram(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::SearchEpisodesResponse GrpcClient::searchEpisodes(const std::string& boardId,
                                                                    int ch,
                                                                    const std::string& kind,
                                                                    int64_t fromMs,
                                                                    int64_t toMs,
                                                                    int iThresholdRaw,
                                                                    int vErrThresholdRaw,
                                                                    const std::string& textQuery,
                                                                    int limit) {
    psb::service::v1::SearchEpisodesRequest req;
    req.set_board_id(boardId);
    req.set_ch(ch);
    req.set_kind(kind);
    req.set_from_ms(fromMs);
    req.set_to_ms(toMs);
    req.set_i_threshold_raw(iThresholdRaw);
    req.set_v_err_threshold_raw(vErrThresholdRaw);
    req.set_text_query(textQuery);
    req.set_limit(limit);
    psb::service::v1::SearchEpisodesResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.SearchEpisodes(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::QueryStoredEventsResponse GrpcClient::queryStoredEvents(int64_t fromMs,
                                                                          int64_t toMs,
                                                                          int limit) {
    psb::service::v1::QueryStoredEventsRequest req;
    req.set_from_ms(fromMs);
    req.set_to_ms(toMs);
    req.set_limit(limit);
    psb::service::v1::QueryStoredEventsResponse resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.QueryStoredEvents(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::RetentionPolicy GrpcClient::getRetentionPolicy() {
    psb::service::v1::GetRetentionPolicyRequest req;
    psb::service::v1::RetentionPolicy resp;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        return stub.GetRetentionPolicy(&ctx, req, &resp);
    });
    return resp;
}

psb::service::v1::RetentionPolicyResponse GrpcClient::setRetentionPolicy(
    const psb::service::v1::RetentionPolicy& policy,
    const GatewayCommandContext* gw) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    prepareContext(ctx, m_options.defaultTimeoutMs, gw);
    psb::service::v1::SetRetentionPolicyRequest req;
    *req.mutable_policy() = policy;
    psb::service::v1::RetentionPolicyResponse resp;
    const auto status = stub->SetRetentionPolicy(&ctx, req, &resp);
    if (!status.ok()) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return resp;
}

psb::service::v1::PruneStorageResponse GrpcClient::pruneStorage(bool compact,
                                                                const GatewayCommandContext* gw) {
    auto stub = acquireStub();
    grpc::ClientContext ctx;
    prepareContext(ctx, m_options.longTimeoutMs, gw);
    psb::service::v1::PruneStorageRequest req;
    req.set_compact(compact);
    psb::service::v1::PruneStorageResponse resp;
    const auto status = stub->PruneStorage(&ctx, req, &resp);
    if (!status.ok()) {
        if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
            resetChannelIfSameStub(stub);
        }
        throw GrpcCommandError(status.error_code(), status.error_message());
    }
    return resp;
}

std::string GrpcClient::exportCsv(const std::string& boardId,
                                  int ch,
                                  int64_t fromMs,
                                  int64_t toMs) {
    psb::service::v1::ExportCsvRequest req;
    req.set_board_id(boardId);
    req.set_ch(ch);
    req.set_from_ms(fromMs);
    req.set_to_ms(toMs);

    std::string out;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        out.clear();
        auto reader = stub.ExportCsv(&ctx, req);
        psb::service::v1::ExportChunk chunk;
        while (reader->Read(&chunk)) {
            out.append(chunk.data());
        }
        return reader->Finish();
    }, m_options.longTimeoutMs);
    return out;
}

std::string GrpcClient::exportSqliteBackup() {
    psb::service::v1::ExportSqliteBackupRequest req;
    std::string out;
    callReadUnary([&](psb::service::v1::PsbService::Stub& stub, grpc::ClientContext& ctx) {
        out.clear();
        auto reader = stub.ExportSqliteBackup(&ctx, req);
        psb::service::v1::ExportChunk chunk;
        while (reader->Read(&chunk)) {
            out.append(chunk.data());
        }
        return reader->Finish();
    }, m_options.longTimeoutMs);
    return out;
}

} // namespace psb::svc
