#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_config.h"
#include "grpc_client.h"
#include "ui_backend.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace psb::gateway {

class GrpcUiBackend final : public psb::ui::IPsbUiBackend {
public:
    GrpcUiBackend(GatewayConfig config, std::shared_ptr<psb::svc::GrpcClient> client);

    psb::ui::UiHealthInfo health() const override;
    psb::svc::ServiceSnapshot snapshot() const override;
    psb::store::InfluxSinkStatus influxStatus() const override;
    psb::TopologyConfig topologyConfig() const override;
    std::string topologyPath() const override;
    psb::svc::EventReplay eventsAfter(uint64_t afterSequence) const override;
    uint64_t latestEventSequence() const override;

    psb::ui::UiAuthStatus authStatus(const std::string& apiKey, bool peerIsLocal) const override;
    psb::svc::WriteLeaseState writeLeaseStatus() override;
    psb::ui::UiLeaseResult acquireWriteLease(const psb::ui::UiMutationRequest& req) override;
    psb::ui::UiLeaseResult renewWriteLease(const psb::ui::UiMutationRequest& req) override;
    psb::ui::UiLeaseResult releaseWriteLease(const psb::ui::UiMutationRequest& req) override;
    psb::ui::UiLeaseResult closeWriteLeaseParticipant(
        const psb::ui::UiMutationRequest& req) override;
    psb::ui::UiLeaseResult forceAcquireWriteLease(const psb::ui::UiMutationRequest& req,
                                                  const std::string& reason) override;
    psb::ui::UiLeaseResult forceReleaseWriteLease(const psb::ui::UiMutationRequest& req,
                                                  const std::string& reason) override;

    std::vector<psb::svc::SerialPortEntry> listSerialPorts() const override;
    std::vector<int> availableBaudRates() const override;
    psb::svc::SerialScanResult scanSerialPort(const std::string& port,
                                              int baudRate,
                                              int startSlaveId,
                                              int endSlaveId,
                                              const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult replaceTopology(
        psb::TopologyConfig topology,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult saveTopology(const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addBoard(const std::string& busName,
                                            const std::string& port,
                                            int baudRate,
                                            int slaveId,
                                            const std::string& boardId,
                                            bool persist,
                                            const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeBoard(
        const std::string& boardId,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameBoard(
        const std::string& previousBoardId,
        const std::string& nextBoardId,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& channelAliases,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addGroup(
        const std::string& groupId,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeGroup(
        const std::string& groupId,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameGroup(
        const std::string& previousGroupId,
        const std::string& nextGroupId,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addGroupChannel(
        const std::string& groupId,
        const std::string& boardId,
        int channelIndex,
        const std::string& alias,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeGroupChannel(
        const std::string& groupId,
        const std::string& alias,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameGroupChannel(
        const std::string& groupId,
        const std::string& previousAlias,
        const std::string& nextAlias,
        bool persist,
        const psb::ui::UiMutationRequest& req = {}) override;

    psb::svc::ServiceCommandResult connectBoard(
        const std::string& boardId,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult reconnectBoard(
        const std::string& boardId,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult disconnectBoard(
        const std::string& boardId,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setOperatingMode(
        const std::string& boardId,
        psb::OpMode mode,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setStartupChannelPolicy(
        const std::string& boardId,
        uint16_t startupPolicy,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setExtEnvPollInterval(
        const std::string& boardId,
        uint16_t seconds,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendParamAction(
        const std::string& boardId,
        std::optional<int> channelIndex,
        psb::ParamAction action,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setConfiguredTargetVoltage(
        const std::string& boardId,
        int channelIndex,
        int16_t raw,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendOutputAction(
        const std::string& boardId,
        int channelIndex,
        psb::OutputAction action,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelRampConfig(
        const std::string& boardId,
        int channelIndex,
        uint16_t upStepRaw,
        uint16_t upInterval,
        uint16_t downStepRaw,
        uint16_t downInterval,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelCurrentProtection(
        const std::string& boardId,
        int channelIndex,
        psb::ProtectionMode mode,
        psb::OutputAction action,
        int16_t thresholdRaw,
        uint16_t safeBandPct,
        uint16_t derateStepRaw,
        const psb::ui::UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelRecovery(
        const std::string& boardId,
        int channelIndex,
        psb::RecoveryPolicy recPolicy,
        uint16_t delay,
        uint16_t maxCount,
        uint16_t window,
        const psb::ui::UiMutationRequest& req = {}) override;
    std::vector<psb::svc::AllOffItemResult> allOutputsOff(
        bool immediate,
        const std::string& boardId,
        const std::string& groupId,
        const psb::svc::ServiceRequestContext& ctx) override;

    psb::store::SeriesResult querySeries(const std::string& boardId,
                                         int ch,
                                         int64_t fromMs,
                                         int64_t toMs,
                                         int maxBuckets) const override;
    psb::store::HistogramResult queryHistogram(const std::string& boardId,
                                               int ch,
                                               int64_t fromMs,
                                               int64_t toMs,
                                               int binCount) const override;
    std::vector<psb::store::SearchEpisode> searchEpisodes(
        const std::string& boardId,
        int ch,
        const std::string& kind,
        int64_t fromMs,
        int64_t toMs,
        int iThresholdRaw,
        int vErrThresholdRaw,
        const std::string& textQuery,
        int limit) const override;
    std::vector<psb::store::StoredEvent> queryEvents(int64_t fromMs,
                                                     int64_t toMs,
                                                     int limit) const override;
    psb::store::RetentionConfig getRetentionConfig() const override;
    psb::store::PruneResult lastPruneResult() const override;
    bool setRetentionConfig(const psb::store::RetentionConfig& cfg,
                            const psb::ui::UiMutationRequest& req,
                            std::string& errorOut) override;
    psb::store::PruneResult pruneStorageNow(const psb::ui::UiMutationRequest& req = {}) override;
    std::string exportCsv(const std::string& boardId,
                          int ch,
                          int64_t fromMs,
                          int64_t toMs) const override;
    bool exportSqliteSnapshot(std::string& bytesOut, std::string& errorOut) override;
    std::string formatMetrics() const override;

private:
    bool prepareMutationContext(const psb::ui::UiMutationRequest& req,
                                psb::svc::GatewayCommandContext& ctxOut,
                                std::string& errorOut);

    GatewayConfig m_config;
    std::shared_ptr<psb::svc::GrpcClient> m_client;
};

} // namespace psb::gateway
