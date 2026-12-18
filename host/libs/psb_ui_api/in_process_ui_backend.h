#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "operator_auth.h"
#include "service_runtime.h"
#include "store_runtime_attachment.h"
#include "telemetry_store.h"
#include "ui_backend.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace psb::ui {

struct InProcessUiConfig {
    std::string instanceId = "psb-monitor";

    // Single-board quick-start options (used when topologyPath is empty and file doesn't exist)
    std::string port;
    int slaveId = 1;
    int baudRate = 115200;
    std::string boardName = "jw_hvb";

    // Multi-board topology file (takes precedence over --port when set)
    std::string topologyPath;

    // SQLite WAL telemetry database (or ":memory:" / ephemeral = true)
    std::string dbPath = "./psb_monitor.sqlite";
    bool ephemeral = false;
    int rawRetentionDays = 7;
    int rollupRetentionDays = 90;
    int pruneIntervalSec = 3600;

    // Polling & connection settings
    int pollIntervalMs = 1000;
    int pollFailureOfflineThreshold = 3;
    int connectTimeoutMs = 3000;
    int reconnectInitialBackoffMs = 1000;
    int reconnectMaxBackoffMs = 5000;
    size_t eventRingCapacity = 500;

    // Optional InfluxDB v2 remote push sink
    bool influxEnabled = false;
    std::string influxConfigPath;
    psb::store::InfluxSinkConfig influx;

    // Auth & write-lease policy (defaults to unauthenticated single-desktop usage)
    bool authRequired = false;
    bool allowRemoteWrites = true;
    bool allowSharedWriteLease = true;
    psb::svc::OperatorAuthPolicy authPolicy;

    static InProcessUiConfig defaults();
    static psb::TopologyConfig synthesizeSingleBoardTopology(const InProcessUiConfig& cfg);
    static std::string resolveTopologyPath(const InProcessUiConfig& cfg);
};

class InProcessUiBackend final : public IPsbUiBackend {
public:
    InProcessUiBackend() = default;
    ~InProcessUiBackend() override;

    InProcessUiBackend(const InProcessUiBackend&) = delete;
    InProcessUiBackend& operator=(const InProcessUiBackend&) = delete;

    bool init(const InProcessUiConfig& cfg, std::string& errorOut);
    bool start();
    void stop();

    psb::svc::ServiceRuntime* runtime() { return m_runtime.get(); }
    const psb::svc::ServiceRuntime* runtime() const { return m_runtime.get(); }
    psb::store::TelemetryStore* store() { return m_store.get(); }
    const psb::store::TelemetryStore* store() const { return m_store.get(); }

    UiHealthInfo health() const override;
    psb::svc::ServiceSnapshot snapshot() const override;
    psb::store::InfluxSinkStatus influxStatus() const override;
    psb::TopologyConfig topologyConfig() const override;
    std::string topologyPath() const override;
    psb::svc::EventReplay eventsAfter(uint64_t afterSequence) const override;
    uint64_t latestEventSequence() const override;

    UiAuthStatus authStatus(const std::string& apiKey, bool peerIsLocal) const override;
    psb::svc::WriteLeaseState writeLeaseStatus() override;
    UiLeaseResult acquireWriteLease(const UiMutationRequest& req) override;
    UiLeaseResult renewWriteLease(const UiMutationRequest& req) override;
    UiLeaseResult releaseWriteLease(const UiMutationRequest& req) override;
    UiLeaseResult closeWriteLeaseParticipant(const UiMutationRequest& req) override;
    UiLeaseResult forceAcquireWriteLease(const UiMutationRequest& req,
                                         const std::string& reason) override;
    UiLeaseResult forceReleaseWriteLease(const UiMutationRequest& req,
                                         const std::string& reason) override;

    std::vector<psb::svc::SerialPortEntry> listSerialPorts() const override;
    std::vector<int> availableBaudRates() const override;
    psb::svc::SerialScanResult scanSerialPort(const std::string& port,
                                              int baudRate,
                                              int startSlaveId,
                                              int endSlaveId,
                                              const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult replaceTopology(psb::TopologyConfig topology,
                                                   bool persist,
                                                   const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult saveTopology(const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addBoard(const std::string& busName,
                                            const std::string& port,
                                            int baudRate,
                                            int slaveId,
                                            const std::string& boardId,
                                            bool persist,
                                            const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeBoard(const std::string& boardId,
                                               bool persist,
                                               const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameBoard(const std::string& previousBoardId,
                                               const std::string& nextBoardId,
                                               bool persist,
                                               const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& channelAliases,
        bool persist,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addGroup(const std::string& groupId,
                                            bool persist,
                                            const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeGroup(const std::string& groupId,
                                               bool persist,
                                               const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameGroup(const std::string& previousGroupId,
                                               const std::string& nextGroupId,
                                               bool persist,
                                               const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult addGroupChannel(const std::string& groupId,
                                                   const std::string& boardId,
                                                   int channelIndex,
                                                   const std::string& alias,
                                                   bool persist,
                                                   const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult removeGroupChannel(const std::string& groupId,
                                                      const std::string& alias,
                                                      bool persist,
                                                      const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult renameGroupChannel(const std::string& groupId,
                                                      const std::string& previousAlias,
                                                      const std::string& nextAlias,
                                                      bool persist,
                                                      const UiMutationRequest& req = {}) override;

    psb::svc::ServiceCommandResult connectBoard(const std::string& boardId,
                                                const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult reconnectBoard(const std::string& boardId,
                                                  const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult disconnectBoard(const std::string& boardId,
                                                   const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setOperatingMode(const std::string& boardId,
                                                    psb::OpMode mode,
                                                    const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setStartupChannelPolicy(
        const std::string& boardId,
        uint16_t startupPolicy,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setExtEnvPollInterval(
        const std::string& boardId,
        uint16_t seconds,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendParamAction(const std::string& boardId,
                                                   std::optional<int> channelIndex,
                                                   psb::ParamAction action,
                                                   const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setConfiguredTargetVoltage(
        const std::string& boardId,
        int channelIndex,
        int32_t raw,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendOutputAction(const std::string& boardId,
                                                    int channelIndex,
                                                    psb::OutputAction action,
                                                    const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelRampConfig(
        const std::string& boardId,
        int channelIndex,
        uint32_t upStepRaw,
        uint16_t upInterval,
        uint32_t downStepRaw,
        uint16_t downInterval,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelCurrentProtection(
        const std::string& boardId,
        int channelIndex,
        psb::ProtectionMode mode,
        psb::OutputAction action,
        int32_t thresholdRaw,
        uint16_t safeBandPct,
        uint32_t derateStepRaw,
        const UiMutationRequest& req = {}) override;
    psb::svc::ServiceCommandResult setChannelRecovery(
        const std::string& boardId,
        int channelIndex,
        psb::RecoveryPolicy recPolicy,
        uint16_t delay,
        uint16_t maxCount,
        uint16_t window,
        const UiMutationRequest& req = {}) override;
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
                            const UiMutationRequest& req,
                            std::string& errorOut) override;
    psb::store::PruneResult pruneStorageNow(const UiMutationRequest& req = {}) override;
    UiInfluxConfig getInfluxConfig() const override;
    bool setInfluxConfig(const UiInfluxConfigUpdate& cfg,
                         const UiMutationRequest& req,
                         std::string& errorOut) override;
    std::string exportCsv(const std::string& boardId,
                          int ch,
                          int64_t fromMs,
                          int64_t toMs) const override;
    bool exportSqliteSnapshot(std::string& bytesOut, std::string& errorOut) override;
    std::string formatMetrics() const override;

private:
    psb::svc::ServiceAccessPolicy accessPolicy() const;
    psb::svc::ServiceRequestContext makeMutatingContext(const UiMutationRequest& req) const;
    std::string effectiveParticipantId(const UiMutationRequest& req,
                                       const psb::svc::OperatorIdentity& identity) const;

    InProcessUiConfig m_config;
    std::string m_resolvedTopologyPath;
    bool m_ownsTempTopologyFile = false;
    bool m_started = false;
    std::chrono::steady_clock::time_point m_startedAt{};

    std::unique_ptr<psb::store::TelemetryStore> m_store;
    mutable std::mutex m_influxMutex;
    bool m_influxEnabled = false;
    psb::store::InfluxSinkConfig m_influxConfig;
    std::shared_ptr<psb::store::InfluxPushSink> m_influxSink;
    std::unique_ptr<psb::svc::ServiceRuntime> m_runtime;
    std::shared_ptr<psb::store::StoreRuntimeAttachment> m_storeAttachment;
};

} // namespace psb::ui
