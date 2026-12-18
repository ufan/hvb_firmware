#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "psb_service.grpc.pb.h"
#include "topology_config.h"
#include "types.h"

#include <grpcpp/support/status_code_enum.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace grpc {
class Channel;
class ClientContext;
} // namespace grpc

namespace psb::svc {

struct GatewayCommandContext {
    std::string operatorId;
    std::string displayName;
    std::string credentialType;
    std::vector<std::string> roles;
    std::string expectedLeaseId;
};

struct GrpcClientOptions {
    std::string target;
    std::string apiKey;
    bool useTls = false;
    std::string tlsRootCertsPem;
    std::string tlsCertPem;
    std::string tlsKeyPem;
    int defaultTimeoutMs = 1500;
    int longTimeoutMs = 15000;
};

class GrpcCommandError : public std::runtime_error {
public:
    GrpcCommandError(grpc::StatusCode code, const std::string& message);

    grpc::StatusCode code() const;

private:
    grpc::StatusCode m_code;
};

class GrpcClient {
public:
    explicit GrpcClient(const std::string& targetOrSocketPath);
    explicit GrpcClient(GrpcClientOptions options);

    const GrpcClientOptions& options() const { return m_options; }

    // Discovery & status
    psb::service::v1::HealthResponse health();
    psb::service::v1::GetAuthStatusResponse getAuthStatus(const std::string& apiKeyOverride = {});
    psb::service::v1::TopologySnapshot topology();
    psb::service::v1::ServiceSnapshot snapshot();
    psb::service::v1::BoardSnapshot getBoard(const std::string& boardId);
    psb::service::v1::GroupSnapshot getGroup(const std::string& groupId);
    psb::service::v1::ListSerialPortsResponse listSerialPorts();
    psb::service::v1::ScanSerialPortResponse scanSerialPort(const std::string& port,
                                                            int baudRate,
                                                            int startSlaveId,
                                                            int endSlaveId,
                                                            const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ExportTopologyTomlResponse exportTopologyToml();

    // Board & channel commands
    psb::service::v1::ServiceCommandResponse connectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse connectBoard(const std::string& boardId,
                                                          const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse reconnectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse reconnectBoard(const std::string& boardId,
                                                            const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse disconnectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse disconnectBoard(const std::string& boardId,
                                                             const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setOperatingMode(const std::string& boardId,
                                                              psb::OpMode mode);
    psb::service::v1::ServiceCommandResponse setOperatingMode(const std::string& boardId,
                                                              psb::OpMode mode,
                                                              const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setStartupChannelPolicy(
        const std::string& boardId,
        uint16_t policy,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse setExtEnvPollInterval(const std::string& boardId,
                                                                   uint16_t intervalSec);
    psb::service::v1::ServiceCommandResponse setExtEnvPollInterval(const std::string& boardId,
                                                                   uint16_t intervalSec,
                                                                   const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setConfiguredTargetVoltage(const std::string& boardId,
                                                                         int channelIndex,
                                                                         int32_t raw);
    psb::service::v1::ServiceCommandResponse setConfiguredTargetVoltage(
        const std::string& boardId,
        int channelIndex,
        int32_t raw,
        const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendOutputAction(const std::string& boardId,
                                                              int channelIndex,
                                                              psb::OutputAction action);
    psb::service::v1::ServiceCommandResponse sendOutputAction(const std::string& boardId,
                                                              int channelIndex,
                                                              psb::OutputAction action,
                                                              const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command);
    psb::service::v1::ServiceCommandResponse sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command,
        const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendParamAction(const std::string& boardId,
                                                             std::optional<int> channelIndex,
                                                             psb::ParamAction action);
    psb::service::v1::ServiceCommandResponse sendParamAction(const std::string& boardId,
                                                             std::optional<int> channelIndex,
                                                             psb::ParamAction action,
                                                             const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setChannelRampConfig(
        const std::string& boardId,
        int channelIndex,
        uint32_t upStepRaw,
        uint16_t upInterval,
        uint32_t downStepRaw,
        uint16_t downInterval,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse setChannelCurrentProtection(
        const std::string& boardId,
        int channelIndex,
        psb::ProtectionMode mode,
        psb::OutputAction outputAction,
        int32_t thresholdRaw,
        uint16_t safeBandPct,
        uint32_t derateStepRaw,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse setChannelRecovery(
        const std::string& boardId,
        int channelIndex,
        psb::RecoveryPolicy policy,
        uint16_t delay,
        uint16_t maxCount,
        uint16_t window,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::AllOutputsOffResponse allOutputsOff(
        bool immediate,
        const std::string& boardIdFilter = {},
        const std::string& groupIdFilter = {},
        const GatewayCommandContext* ctx = nullptr);

    // Topology mutations
    psb::service::v1::ServiceCommandResponse replaceTopology(
        const TopologyConfig& topology,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse replaceTopologyToml(
        const std::string& toml,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse renameBoard(
        const std::string& previousBoardId,
        const std::string& nextBoardId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& channelAliases,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse renameGroup(
        const std::string& previousGroupId,
        const std::string& nextGroupId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse renameGroupChannel(
        const std::string& groupId,
        const std::string& previousAlias,
        const std::string& nextAlias,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse addGroup(
        const std::string& groupId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse addGroupChannel(
        const std::string& groupId,
        const std::string& boardId,
        int channelIndex,
        const std::string& alias,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse removeBoard(
        const std::string& boardId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse addBoard(
        const std::string& busName,
        const std::string& port,
        int baudRate,
        int slaveId,
        const std::string& boardId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse removeGroup(
        const std::string& groupId,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse removeGroupChannel(
        const std::string& groupId,
        const std::string& alias,
        bool persist,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::ServiceCommandResponse saveTopology(
        const GatewayCommandContext* ctx = nullptr);

    // Write leases
    psb::service::v1::WriteLeaseResponse getWriteLease();
    psb::service::v1::WriteLeaseResponse acquireWriteLease(const GatewayCommandContext& op,
                                                           const std::string& participantId);
    psb::service::v1::WriteLeaseResponse renewWriteLease(const GatewayCommandContext& op,
                                                         const std::string& participantId);
    psb::service::v1::WriteLeaseResponse releaseWriteLease(const GatewayCommandContext& op);
    psb::service::v1::WriteLeaseResponse closeWriteLeaseParticipant(
        const GatewayCommandContext& op,
        const std::string& participantId);
    psb::service::v1::WriteLeaseResponse forceReleaseWriteLease(const GatewayCommandContext& op,
                                                                const std::string& reason);
    psb::service::v1::WriteLeaseResponse forceAcquireWriteLease(const GatewayCommandContext& op,
                                                                const std::string& reason);

    // Events
    std::vector<psb::service::v1::ServiceEvent> getEvents(uint64_t afterSequence, size_t limit);
    std::vector<psb::service::v1::ServiceEvent> events(uint64_t afterSequence,
                                                       size_t limit,
                                                       std::chrono::milliseconds timeout);
    void subscribeEvents(grpc::ClientContext& ctx,
                         uint64_t afterSequence,
                         const std::function<bool(const psb::service::v1::ServiceEvent&)>& onEvent);
    int watch(uint64_t afterSequence);

    // TelemetryStore & export RPCs
    psb::service::v1::GetStorageHealthResponse getStorageHealth();
    psb::service::v1::QuerySeriesResponse querySeries(const std::string& boardId,
                                                      int ch,
                                                      int64_t fromMs,
                                                      int64_t toMs,
                                                      int maxBuckets = 1000);
    psb::service::v1::QueryHistogramResponse queryHistogram(const std::string& boardId,
                                                            int ch,
                                                            int64_t fromMs,
                                                            int64_t toMs,
                                                            int binCount = 40);
    psb::service::v1::SearchEpisodesResponse searchEpisodes(const std::string& boardId,
                                                            int ch,
                                                            const std::string& kind,
                                                            int64_t fromMs,
                                                            int64_t toMs,
                                                            int iThresholdRaw = 50,
                                                            int vErrThresholdRaw = 20,
                                                            const std::string& textQuery = {},
                                                            int limit = 100);
    psb::service::v1::QueryStoredEventsResponse queryStoredEvents(int64_t fromMs,
                                                                  int64_t toMs,
                                                                  int limit = 200);
    psb::service::v1::RetentionPolicy getRetentionPolicy();
    psb::service::v1::RetentionPolicyResponse setRetentionPolicy(
        const psb::service::v1::RetentionPolicy& policy,
        const GatewayCommandContext* ctx = nullptr);
    psb::service::v1::PruneStorageResponse pruneStorage(
        bool compact = true,
        const GatewayCommandContext* ctx = nullptr);
    std::string exportCsv(const std::string& boardId,
                          int ch,
                          int64_t fromMs,
                          int64_t toMs);
    std::string exportSqliteBackup();

    void resetChannel();

private:
    std::shared_ptr<psb::service::v1::PsbService::Stub> acquireStub();
    void recreateChannelLocked();
    void resetChannelIfSameStub(const std::shared_ptr<psb::service::v1::PsbService::Stub>& used);
    void prepareContext(grpc::ClientContext& ctx,
                        int timeoutMs,
                        const GatewayCommandContext* gw = nullptr,
                        const std::string& apiKeyOverride = {}) const;

    template <typename Fn>
    void callReadUnary(Fn&& fn,
                       int timeoutMs = -1,
                       const std::string& apiKeyOverride = {}) {
        const int effTimeout = timeoutMs > 0 ? timeoutMs : m_options.defaultTimeoutMs;
        for (int attempt = 0; attempt < 2; ++attempt) {
            auto stub = acquireStub();
            grpc::ClientContext ctx;
            prepareContext(ctx, effTimeout, nullptr, apiKeyOverride);
            const grpc::Status status = fn(*stub, ctx);
            if (status.ok()) {
                return;
            }
            if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
                resetChannelIfSameStub(stub);
                if (attempt == 0) {
                    continue;
                }
            }
            throw GrpcCommandError(status.error_code(), status.error_message());
        }
    }

    GrpcClientOptions m_options;
    mutable std::mutex m_channelMutex;
    std::shared_ptr<grpc::Channel> m_channel;
    std::shared_ptr<psb::service::v1::PsbService::Stub> m_stub;
};

} // namespace psb::svc
