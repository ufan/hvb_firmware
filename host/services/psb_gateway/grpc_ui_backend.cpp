// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_ui_backend.h"

#include "grpc_mapping.h"
#include "openmetrics_format.h"
#include "service_runtime.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace psb::gateway {

namespace {

psb::svc::GatewayCommandContext makeGatewayContext(const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext out;
    if (req.operatorIdentity.has_value()) {
        out.operatorId = req.operatorIdentity->id;
        out.displayName = req.operatorIdentity->displayName;
        out.credentialType = psb::svc::toString(req.operatorIdentity->credentialType);
        out.roles.reserve(req.operatorIdentity->roles.size());
        for (const auto r : req.operatorIdentity->roles) {
            out.roles.emplace_back(psb::svc::toString(r));
        }
    } else {
        out.operatorId = "gateway";
        out.displayName = "Gateway";
        out.credentialType = "shared";
        out.roles = {"operator"};
    }
    out.expectedLeaseId = req.expectedLeaseId;
    return out;
}

psb::svc::GatewayCommandContext makeGatewayContext(const psb::svc::ServiceRequestContext& ctx) {
    psb::svc::GatewayCommandContext out;
    out.operatorId = ctx.operatorId;
    out.displayName = ctx.operatorDisplayName;
    out.credentialType = ctx.credentialType;
    out.roles = ctx.roles;
    out.expectedLeaseId = ctx.expectedLeaseId;
    return out;
}

std::string effectiveParticipantId(const psb::ui::UiMutationRequest& req) {
    if (!req.participantId.empty()) {
        return req.participantId;
    }
    if (req.operatorIdentity.has_value() && !req.operatorIdentity->id.empty()) {
        return req.operatorIdentity->id;
    }
    return "ui";
}

psb::svc::ServiceCommandResult mapCommandException(const psb::svc::GrpcCommandError& err) {
    const std::string msg = err.what();
    switch (err.code()) {
    case grpc::StatusCode::INVALID_ARGUMENT:
        return {psb::svc::ServiceCommandStatus::Failed, false, false, msg};
    case grpc::StatusCode::PERMISSION_DENIED:
    case grpc::StatusCode::UNAUTHENTICATED:
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, msg};
    case grpc::StatusCode::NOT_FOUND:
        return {psb::svc::ServiceCommandStatus::NotFound, false, false, msg};
    case grpc::StatusCode::FAILED_PRECONDITION:
        if (msg.find("lease") != std::string::npos) {
            return {psb::svc::ServiceCommandStatus::Rejected, false, false, msg};
        }
        return {psb::svc::ServiceCommandStatus::Failed, true, false, msg};
    case grpc::StatusCode::UNAVAILABLE:
    default:
        return {psb::svc::ServiceCommandStatus::Failed, false, false, msg};
    }
}

template <typename Fn>
psb::svc::ServiceCommandResult runCommandRpc(Fn&& fn) {
    try {
        return psb::svc::grpcmap::fromProto(fn());
    } catch (const psb::svc::GrpcCommandError& err) {
        return mapCommandException(err);
    } catch (const std::exception& err) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, err.what()};
    }
}

template <typename Fn>
psb::ui::UiLeaseResult runLeaseRpc(Fn&& fn) {
    psb::ui::UiLeaseResult out;
    try {
        const auto resp = fn();
        out.ok = resp.ok();
        out.error = resp.error();
        out.state = psb::svc::grpcmap::fromProto(resp);
    } catch (const std::exception& err) {
        out.ok = false;
        out.error = err.what();
    }
    return out;
}

} // namespace

GrpcUiBackend::GrpcUiBackend(GatewayConfig config, std::shared_ptr<psb::svc::GrpcClient> client)
    : m_config(std::move(config)), m_client(std::move(client)) {}

psb::ui::UiHealthInfo GrpcUiBackend::health() const {
    psb::ui::UiHealthInfo out;
    try {
        const auto h = m_client->health();
        out.ok = (h.status() == "ok");
        out.status = h.status();
        out.instanceId = h.instance_id();
        out.boardsOnline = static_cast<int>(h.online_board_count());
        out.boardsTotal = static_cast<int>(h.board_count());
        out.topologyRevision = h.topology_revision();
        out.eventSequence = h.event_sequence();
        if (h.started_at_unix_ms() > 0) {
            const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count();
            out.uptimeMs = std::max<int64_t>(0, nowMs - h.started_at_unix_ms());
        }
        try {
            const auto sh = m_client->getStorageHealth();
            out.sampleCount = sh.sample_count();
            out.dbSizeBytes = sh.db_size_bytes();
            out.influx = psb::svc::grpcmap::fromProto(sh.influx());
            out.retention = psb::svc::grpcmap::fromProto(sh.retention());
            out.lastPrune = psb::svc::grpcmap::fromProto(sh.last_prune());
        } catch (const std::exception&) {
        }
    } catch (const std::exception&) {
        out.ok = false;
        out.status = "unavailable";
    }
    return out;
}

psb::svc::ServiceSnapshot GrpcUiBackend::snapshot() const {
    try {
        return psb::svc::grpcmap::fromProto(m_client->snapshot());
    } catch (const std::exception&) {
        return {};
    }
}

psb::store::InfluxSinkStatus GrpcUiBackend::influxStatus() const {
    try {
        return psb::svc::grpcmap::fromProto(m_client->getStorageHealth().influx());
    } catch (const std::exception&) {
        return {};
    }
}

psb::TopologyConfig GrpcUiBackend::topologyConfig() const {
    try {
        const auto resp = m_client->exportTopologyToml();
        auto parsed = psb::TopologyConfig::parseToml(resp.toml());
        return parsed.value_or(psb::TopologyConfig{});
    } catch (const std::exception&) {
        return {};
    }
}

std::string GrpcUiBackend::topologyPath() const {
    try {
        return m_client->exportTopologyToml().topology_path();
    } catch (const std::exception&) {
        return {};
    }
}

psb::svc::EventReplay GrpcUiBackend::eventsAfter(uint64_t afterSequence) const {
    psb::svc::EventReplay out;
    try {
        const auto evs = m_client->getEvents(afterSequence, 0);
        out.status = psb::svc::EventReplayStatus::Ok;
        out.events.reserve(evs.size());
        for (const auto& ev : evs) {
            out.events.push_back(psb::svc::grpcmap::fromProto(ev));
        }
    } catch (const psb::svc::GrpcCommandError& err) {
        if (err.code() == grpc::StatusCode::OUT_OF_RANGE) {
            out.status = psb::svc::EventReplayStatus::OutOfRange;
        }
    } catch (const std::exception&) {
    }
    return out;
}

uint64_t GrpcUiBackend::latestEventSequence() const {
    try {
        return m_client->health().event_sequence();
    } catch (const std::exception&) {
        return 0;
    }
}

psb::ui::UiAuthStatus GrpcUiBackend::authStatus(const std::string& apiKey,
                                                bool /*peerIsLocal*/) const {
    const auto auth = psb::svc::authenticateApiKey(m_config.operatorAuthPolicy(), apiKey);
    psb::ui::UiAuthStatus out;
    out.authRequired = m_config.requireApiKey;
    out.allowWrites = m_config.allowWrites;
    out.allowSharedWriteLease = m_config.allowSharedWriteLease;
    out.authenticated = auth.authenticated;
    out.operatorIdentity = auth.identity;
    if (!m_config.requireApiKey && m_config.allowWrites) {
        out.operatorIdentity.roles = {psb::svc::OperatorRole::Operator,
                                      psb::svc::OperatorRole::Maintainer};
    }
    out.canRead = psb::svc::canRead(out.operatorIdentity);
    out.canWrite = m_config.allowWrites && psb::svc::canWrite(out.operatorIdentity);
    out.canForceLease = psb::svc::canForceLease(out.operatorIdentity);
    return out;
}

bool GrpcUiBackend::prepareMutationContext(const psb::ui::UiMutationRequest& req,
                                           psb::svc::GatewayCommandContext& ctxOut,
                                           std::string& errorOut) {
    ctxOut = makeGatewayContext(req);
    if (!m_config.requireApiKey && m_config.allowWrites && ctxOut.expectedLeaseId.empty()) {
        try {
            const auto leaseResp = m_client->acquireWriteLease(ctxOut, effectiveParticipantId(req));
            if (!leaseResp.ok() || leaseResp.lease_id().empty()) {
                errorOut = leaseResp.error().empty() ? "write lease required" : leaseResp.error();
                return false;
            }
            ctxOut.expectedLeaseId = leaseResp.lease_id();
        } catch (const std::exception& err) {
            errorOut = err.what();
            return false;
        }
    }
    return true;
}

psb::svc::WriteLeaseState GrpcUiBackend::writeLeaseStatus() {
    try {
        return psb::svc::grpcmap::fromProto(m_client->getWriteLease());
    } catch (const std::exception&) {
        return {};
    }
}

psb::ui::UiLeaseResult GrpcUiBackend::acquireWriteLease(const psb::ui::UiMutationRequest& req) {
    const auto ctx = makeGatewayContext(req);
    const std::string pid = effectiveParticipantId(req);
    return runLeaseRpc([&]() { return m_client->acquireWriteLease(ctx, pid); });
}

psb::ui::UiLeaseResult GrpcUiBackend::renewWriteLease(const psb::ui::UiMutationRequest& req) {
    const auto ctx = makeGatewayContext(req);
    const std::string pid = effectiveParticipantId(req);
    return runLeaseRpc([&]() { return m_client->renewWriteLease(ctx, pid); });
}

psb::ui::UiLeaseResult GrpcUiBackend::releaseWriteLease(const psb::ui::UiMutationRequest& req) {
    const auto ctx = makeGatewayContext(req);
    return runLeaseRpc([&]() { return m_client->releaseWriteLease(ctx); });
}

psb::ui::UiLeaseResult GrpcUiBackend::closeWriteLeaseParticipant(
    const psb::ui::UiMutationRequest& req) {
    const auto ctx = makeGatewayContext(req);
    const std::string pid = effectiveParticipantId(req);
    return runLeaseRpc([&]() { return m_client->closeWriteLeaseParticipant(ctx, pid); });
}

psb::ui::UiLeaseResult GrpcUiBackend::forceAcquireWriteLease(const psb::ui::UiMutationRequest& req,
                                                             const std::string& reason) {
    const auto ctx = makeGatewayContext(req);
    return runLeaseRpc([&]() { return m_client->forceAcquireWriteLease(ctx, reason); });
}

psb::ui::UiLeaseResult GrpcUiBackend::forceReleaseWriteLease(const psb::ui::UiMutationRequest& req,
                                                             const std::string& reason) {
    const auto ctx = makeGatewayContext(req);
    return runLeaseRpc([&]() { return m_client->forceReleaseWriteLease(ctx, reason); });
}

std::vector<psb::svc::SerialPortEntry> GrpcUiBackend::listSerialPorts() const {
    std::vector<psb::svc::SerialPortEntry> out;
    try {
        const auto resp = m_client->listSerialPorts();
        out.reserve(static_cast<size_t>(resp.ports_size()));
        for (const auto& p : resp.ports()) {
            psb::svc::SerialPortEntry entry;
            entry.port = p.port();
            entry.inUse = p.in_use();
            entry.busName = p.bus_name();
            entry.baudRate = p.baud_rate();
            out.push_back(std::move(entry));
        }
    } catch (const std::exception&) {
    }
    return out;
}

std::vector<int> GrpcUiBackend::availableBaudRates() const {
    try {
        const auto resp = m_client->listSerialPorts();
        if (resp.available_baud_rates_size() > 0) {
            return std::vector<int>(resp.available_baud_rates().begin(),
                                    resp.available_baud_rates().end());
        }
    } catch (const std::exception&) {
    }
    return psb::svc::ServiceRuntime::availableBaudRates();
}

psb::svc::SerialScanResult GrpcUiBackend::scanSerialPort(const std::string& port,
                                                         int baudRate,
                                                         int startSlaveId,
                                                         int endSlaveId,
                                                         const psb::ui::UiMutationRequest& req) {
    psb::svc::SerialScanResult out;
    psb::svc::GatewayCommandContext ctx;
    if (!prepareMutationContext(req, ctx, out.error)) {
        out.ok = false;
        return out;
    }
    try {
        const auto resp = m_client->scanSerialPort(port, baudRate, startSlaveId, endSlaveId, &ctx);
        out.ok = resp.ok();
        out.error = resp.error();
        out.discovered.reserve(static_cast<size_t>(resp.discovered_size()));
        for (const auto& d : resp.discovered()) {
            psb::DiscoveredBoard item;
            item.slaveId = d.slave_id();
            item.variantId = d.variant_id();
            item.variantName = d.variant_name();
            item.hwRevision = d.hw_revision();
            item.hwRevisionLabel = d.hw_revision_label();
            item.fwVersion = d.fw_version();
            item.supportedChannels = d.supported_channels();
            out.discovered.push_back(std::move(item));
        }
    } catch (const std::exception& err) {
        out.ok = false;
        out.error = err.what();
    }
    return out;
}

psb::svc::ServiceCommandResult GrpcUiBackend::replaceTopology(
    psb::TopologyConfig topology,
    bool persist,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    const std::string toml = topology.toTomlString();
    return runCommandRpc([&]() { return m_client->replaceTopologyToml(toml, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::saveTopology(const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->saveTopology(&ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::addBoard(const std::string& busName,
                                                       const std::string& port,
                                                       int baudRate,
                                                       int slaveId,
                                                       const std::string& boardId,
                                                       bool persist,
                                                       const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->addBoard(busName, port, baudRate, slaveId, boardId, persist, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::removeBoard(const std::string& boardId,
                                                          bool persist,
                                                          const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->removeBoard(boardId, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::renameBoard(const std::string& previousBoardId,
                                                          const std::string& nextBoardId,
                                                          bool persist,
                                                          const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->renameBoard(previousBoardId, nextBoardId, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setBoardChannelAliases(
    const std::string& boardId,
    const std::vector<std::string>& channelAliases,
    bool persist,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->setBoardChannelAliases(boardId, channelAliases, persist, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::addGroup(const std::string& groupId,
                                                       bool persist,
                                                       const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->addGroup(groupId, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::removeGroup(const std::string& groupId,
                                                          bool persist,
                                                          const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->removeGroup(groupId, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::renameGroup(const std::string& previousGroupId,
                                                          const std::string& nextGroupId,
                                                          bool persist,
                                                          const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->renameGroup(previousGroupId, nextGroupId, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::addGroupChannel(
    const std::string& groupId,
    const std::string& boardId,
    int channelIndex,
    const std::string& alias,
    bool persist,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->addGroupChannel(groupId, boardId, channelIndex, alias, persist, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::removeGroupChannel(
    const std::string& groupId,
    const std::string& alias,
    bool persist,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->removeGroupChannel(groupId, alias, persist, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::renameGroupChannel(
    const std::string& groupId,
    const std::string& previousAlias,
    const std::string& nextAlias,
    bool persist,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->renameGroupChannel(groupId, previousAlias, nextAlias, persist, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::connectBoard(const std::string& boardId,
                                                           const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->connectBoard(boardId, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::reconnectBoard(
    const std::string& boardId,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->reconnectBoard(boardId, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::disconnectBoard(
    const std::string& boardId,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->disconnectBoard(boardId, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setOperatingMode(
    const std::string& boardId,
    psb::OpMode mode,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->setOperatingMode(boardId, mode, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setStartupChannelPolicy(
    const std::string& boardId,
    uint16_t startupPolicy,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->setStartupChannelPolicy(boardId, startupPolicy, &ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t seconds,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() { return m_client->setExtEnvPollInterval(boardId, seconds, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::sendParamAction(
    const std::string& boardId,
    std::optional<int> channelIndex,
    psb::ParamAction action,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->sendParamAction(boardId, channelIndex, action, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setConfiguredTargetVoltage(
    const std::string& boardId,
    int channelIndex,
    int32_t raw,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->setConfiguredTargetVoltage(boardId, channelIndex, raw, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::sendOutputAction(
    const std::string& boardId,
    int channelIndex,
    psb::OutputAction action,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->sendOutputAction(boardId, channelIndex, action, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc(
        [&]() { return m_client->sendChannelFaultCommand(boardId, channelIndex, command, ctx); });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setChannelRampConfig(
    const std::string& boardId,
    int channelIndex,
    uint32_t upStepRaw,
    uint16_t upInterval,
    uint32_t downStepRaw,
    uint16_t downInterval,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->setChannelRampConfig(
            boardId, channelIndex, upStepRaw, upInterval, downStepRaw, downInterval, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setChannelCurrentProtection(
    const std::string& boardId,
    int channelIndex,
    psb::ProtectionMode mode,
    psb::OutputAction action,
    int32_t thresholdRaw,
    uint16_t safeBandPct,
    uint32_t derateStepRaw,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->setChannelCurrentProtection(
            boardId, channelIndex, mode, action, thresholdRaw, safeBandPct, derateStepRaw, &ctx);
    });
}

psb::svc::ServiceCommandResult GrpcUiBackend::setChannelRecovery(
    const std::string& boardId,
    int channelIndex,
    psb::RecoveryPolicy recPolicy,
    uint16_t delay,
    uint16_t maxCount,
    uint16_t window,
    const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false, leaseErr};
    }
    return runCommandRpc([&]() {
        return m_client->setChannelRecovery(
            boardId, channelIndex, recPolicy, delay, maxCount, window, &ctx);
    });
}

std::vector<psb::svc::AllOffItemResult> GrpcUiBackend::allOutputsOff(
    bool immediate,
    const std::string& boardId,
    const std::string& groupId,
    const psb::svc::ServiceRequestContext& ctx) {
    const auto gw = makeGatewayContext(ctx);
    try {
        const auto resp = m_client->allOutputsOff(immediate, boardId, groupId, &gw);
        std::vector<psb::svc::AllOffItemResult> out;
        out.reserve(static_cast<size_t>(resp.items_size()));
        for (const auto& item : resp.items()) {
            psb::svc::AllOffItemResult r;
            r.boardId = item.board_id();
            r.channelIndex = item.channel_index();
            r.result = psb::svc::grpcmap::fromProto(item.result());
            out.push_back(std::move(r));
        }
        return out;
    } catch (const psb::svc::GrpcCommandError& err) {
        return {{boardId.empty() ? "all" : boardId, -1, mapCommandException(err)}};
    } catch (const std::exception& err) {
        return {{boardId.empty() ? "all" : boardId,
                 -1,
                 {psb::svc::ServiceCommandStatus::Failed, false, false, err.what()}}};
    }
}

psb::store::SeriesResult GrpcUiBackend::querySeries(const std::string& boardId,
                                                    int ch,
                                                    int64_t fromMs,
                                                    int64_t toMs,
                                                    int maxBuckets) const {
    try {
        return psb::svc::grpcmap::fromProto(
            m_client->querySeries(boardId, ch, fromMs, toMs, maxBuckets));
    } catch (const std::exception&) {
        psb::store::SeriesResult empty;
        empty.boardId = boardId;
        empty.ch = ch;
        return empty;
    }
}

psb::store::HistogramResult GrpcUiBackend::queryHistogram(const std::string& boardId,
                                                          int ch,
                                                          int64_t fromMs,
                                                          int64_t toMs,
                                                          int binCount) const {
    try {
        return psb::svc::grpcmap::fromProto(
            m_client->queryHistogram(boardId, ch, fromMs, toMs, binCount));
    } catch (const std::exception&) {
        psb::store::HistogramResult empty;
        empty.boardId = boardId;
        empty.ch = ch;
        return empty;
    }
}

std::vector<psb::store::SearchEpisode> GrpcUiBackend::searchEpisodes(
    const std::string& boardId,
    int ch,
    const std::string& kind,
    int64_t fromMs,
    int64_t toMs,
    int iThresholdRaw,
    int vErrThresholdRaw,
    const std::string& textQuery,
    int limit) const {
    std::vector<psb::store::SearchEpisode> out;
    try {
        const auto resp = m_client->searchEpisodes(
            boardId, ch, kind, fromMs, toMs, iThresholdRaw, vErrThresholdRaw, textQuery, limit);
        out.reserve(static_cast<size_t>(resp.episodes_size()));
        for (const auto& ep : resp.episodes()) {
            out.push_back(psb::svc::grpcmap::fromProto(ep));
        }
    } catch (const std::exception&) {
    }
    return out;
}

std::vector<psb::store::StoredEvent> GrpcUiBackend::queryEvents(int64_t fromMs,
                                                                int64_t toMs,
                                                                int limit) const {
    std::vector<psb::store::StoredEvent> out;
    try {
        const auto resp = m_client->queryStoredEvents(fromMs, toMs, limit);
        out.reserve(static_cast<size_t>(resp.events_size()));
        for (const auto& ev : resp.events()) {
            out.push_back(psb::svc::grpcmap::fromProto(ev));
        }
    } catch (const std::exception&) {
    }
    return out;
}

psb::store::RetentionConfig GrpcUiBackend::getRetentionConfig() const {
    try {
        return psb::svc::grpcmap::fromProto(m_client->getRetentionPolicy());
    } catch (const std::exception&) {
        return {};
    }
}

psb::store::PruneResult GrpcUiBackend::lastPruneResult() const {
    try {
        return psb::svc::grpcmap::fromProto(m_client->getStorageHealth().last_prune());
    } catch (const std::exception&) {
        return {};
    }
}

bool GrpcUiBackend::setRetentionConfig(const psb::store::RetentionConfig& cfg,
                                       const psb::ui::UiMutationRequest& req,
                                       std::string& errorOut) {
    psb::svc::GatewayCommandContext ctx;
    if (!prepareMutationContext(req, ctx, errorOut)) {
        return false;
    }
    try {
        const auto resp = m_client->setRetentionPolicy(psb::svc::grpcmap::toProto(cfg), &ctx);
        if (!resp.ok()) {
            errorOut = resp.error().empty() ? "failed to update retention policy" : resp.error();
            return false;
        }
        return true;
    } catch (const std::exception& err) {
        errorOut = err.what();
        return false;
    }
}

psb::store::PruneResult GrpcUiBackend::pruneStorageNow(const psb::ui::UiMutationRequest& req) {
    psb::svc::GatewayCommandContext ctx;
    std::string leaseErr;
    if (!prepareMutationContext(req, ctx, leaseErr)) {
        return {};
    }
    try {
        return psb::svc::grpcmap::fromProto(m_client->pruneStorage(true, &ctx));
    } catch (const std::exception&) {
        return {};
    }
}

std::string GrpcUiBackend::exportCsv(const std::string& boardId,
                                     int ch,
                                     int64_t fromMs,
                                     int64_t toMs) const {
    try {
        return m_client->exportCsv(boardId, ch, fromMs, toMs);
    } catch (const std::exception&) {
        return {};
    }
}

bool GrpcUiBackend::exportSqliteSnapshot(std::string& bytesOut, std::string& errorOut) {
    try {
        bytesOut = m_client->exportSqliteBackup();
        if (bytesOut.empty()) {
            errorOut = "empty sqlite backup stream";
            return false;
        }
        return true;
    } catch (const std::exception& err) {
        errorOut = err.what();
        return false;
    }
}

std::string GrpcUiBackend::formatMetrics() const {
    try {
        const auto snap = snapshot();
        const auto sh = m_client->getStorageHealth();
        return psb::store::formatOpenMetrics(
            snap,
            psb::svc::grpcmap::fromProto(sh.influx()),
            sh.sample_count(),
            sh.db_size_bytes());
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace psb::gateway
