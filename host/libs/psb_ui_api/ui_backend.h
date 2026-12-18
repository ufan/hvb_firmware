#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "operator_auth.h"
#include "service_command.h"
#include "service_event.h"
#include "service_policy.h"
#include "service_runtime.h"
#include "service_snapshot.h"
#include "telemetry_store.h"
#include "topology_config.h"
#include "types.h"
#include "write_lease.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace psb::ui {

struct UiInfluxConfig {
    bool editable = false;
    bool enabled = false;
    std::string url;
    std::string org = "jianwei";
    std::string bucket = "psb_test";
    bool hasToken = false;
    int batchSize = 500;
    int intervalMs = 2000;
    double requestTimeoutSec = 5.0;
    std::string configPath;
};

struct UiInfluxConfigUpdate {
    bool enabled = false;
    std::string url;
    std::string org;
    std::string bucket;
    bool updateToken = false;
    std::string token;
    int batchSize = 500;
    int intervalMs = 2000;
    double requestTimeoutSec = 5.0;
    bool persist = true;
};

struct UiHealthInfo {
    bool ok = true;
    std::string status = "ok";
    std::string instanceId;
    int64_t uptimeMs = 0;
    int boardsOnline = 0;
    int boardsTotal = 0;
    int64_t sampleCount = 0;
    int64_t dbSizeBytes = 0;
    uint64_t topologyRevision = 0;
    uint64_t eventSequence = 0;
    psb::store::InfluxSinkStatus influx;
    psb::store::RetentionConfig retention;
    psb::store::PruneResult lastPrune;
};

struct UiAuthStatus {
    bool authRequired = false;
    bool authenticated = true;
    bool allowWrites = true;
    bool allowSharedWriteLease = true;
    bool canRead = true;
    bool canWrite = true;
    bool canForceLease = false;
    std::string reason;
    psb::svc::OperatorIdentity operatorIdentity;
};

struct UiLeaseResult {
    bool ok = false;
    std::string error;
    psb::svc::WriteLeaseState state;
};

struct UiMutationRequest {
    std::string apiKey;
    std::string expectedLeaseId;
    std::string participantId;
    std::optional<psb::svc::OperatorIdentity> operatorIdentity;
    bool peerIsLocal = true;
    std::string clientIdentity;
};

class IPsbUiBackend {
public:
    virtual ~IPsbUiBackend() = default;

    // Status, Snapshot & Topology Read
    virtual UiHealthInfo health() const = 0;
    virtual psb::svc::ServiceSnapshot snapshot() const = 0;
    virtual psb::store::InfluxSinkStatus influxStatus() const { return {}; }
    virtual psb::TopologyConfig topologyConfig() const = 0;
    virtual std::string topologyPath() const = 0;
    virtual psb::svc::EventReplay eventsAfter(uint64_t afterSequence) const = 0;
    virtual uint64_t latestEventSequence() const = 0;

    // Auth & Write Lease
    virtual UiAuthStatus authStatus(const std::string& apiKey, bool peerIsLocal) const = 0;
    virtual psb::svc::WriteLeaseState writeLeaseStatus() = 0;
    virtual UiLeaseResult acquireWriteLease(const UiMutationRequest& req) = 0;
    virtual UiLeaseResult renewWriteLease(const UiMutationRequest& req) = 0;
    virtual UiLeaseResult releaseWriteLease(const UiMutationRequest& req) = 0;
    virtual UiLeaseResult closeWriteLeaseParticipant(const UiMutationRequest& req) = 0;
    virtual UiLeaseResult forceAcquireWriteLease(const UiMutationRequest& req,
                                                 const std::string& reason) = 0;
    virtual UiLeaseResult forceReleaseWriteLease(const UiMutationRequest& req,
                                                 const std::string& reason) = 0;

    // Serial & Topology Mutations
    virtual std::vector<psb::svc::SerialPortEntry> listSerialPorts() const = 0;
    virtual std::vector<int> availableBaudRates() const = 0;
    virtual psb::svc::SerialScanResult scanSerialPort(const std::string& port,
                                                      int baudRate,
                                                      int startSlaveId,
                                                      int endSlaveId,
                                                      const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult replaceTopology(psb::TopologyConfig topology,
                                                           bool persist,
                                                           const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult saveTopology(const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult addBoard(const std::string& busName,
                                                    const std::string& port,
                                                    int baudRate,
                                                    int slaveId,
                                                    const std::string& boardId,
                                                    bool persist,
                                                    const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult removeBoard(const std::string& boardId,
                                                       bool persist,
                                                       const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult renameBoard(const std::string& previousBoardId,
                                                       const std::string& nextBoardId,
                                                       bool persist,
                                                       const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& channelAliases,
        bool persist,
        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult addGroup(const std::string& groupId,
                                                    bool persist,
                                                    const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult removeGroup(const std::string& groupId,
                                                       bool persist,
                                                       const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult renameGroup(const std::string& previousGroupId,
                                                       const std::string& nextGroupId,
                                                       bool persist,
                                                       const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult addGroupChannel(const std::string& groupId,
                                                           const std::string& boardId,
                                                           int channelIndex,
                                                           const std::string& alias,
                                                           bool persist,
                                                           const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult removeGroupChannel(const std::string& groupId,
                                                              const std::string& alias,
                                                              bool persist,
                                                              const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult renameGroupChannel(const std::string& groupId,
                                                              const std::string& previousAlias,
                                                              const std::string& nextAlias,
                                                              bool persist,
                                                              const UiMutationRequest& req = {}) = 0;

    // Board & Channel Controls
    virtual psb::svc::ServiceCommandResult connectBoard(const std::string& boardId,
                                                        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult reconnectBoard(const std::string& boardId,
                                                          const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult disconnectBoard(const std::string& boardId,
                                                           const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setOperatingMode(const std::string& boardId,
                                                            psb::OpMode mode,
                                                            const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setStartupChannelPolicy(const std::string& boardId,
                                                                   uint16_t startupPolicy,
                                                                   const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setExtEnvPollInterval(const std::string& boardId,
                                                                 uint16_t seconds,
                                                                 const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult sendParamAction(const std::string& boardId,
                                                           std::optional<int> channelIndex,
                                                           psb::ParamAction action,
                                                           const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setConfiguredTargetVoltage(
        const std::string& boardId,
        int channelIndex,
        int32_t raw,
        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult sendOutputAction(const std::string& boardId,
                                                            int channelIndex,
                                                            psb::OutputAction action,
                                                            const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command,
        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setChannelRampConfig(
        const std::string& boardId,
        int channelIndex,
        uint32_t upStepRaw,
        uint16_t upInterval,
        uint32_t downStepRaw,
        uint16_t downInterval,
        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setChannelCurrentProtection(
        const std::string& boardId,
        int channelIndex,
        psb::ProtectionMode mode,
        psb::OutputAction action,
        int32_t thresholdRaw,
        uint16_t safeBandPct,
        uint32_t derateStepRaw,
        const UiMutationRequest& req = {}) = 0;
    virtual psb::svc::ServiceCommandResult setChannelRecovery(
        const std::string& boardId,
        int channelIndex,
        psb::RecoveryPolicy recPolicy,
        uint16_t delay,
        uint16_t maxCount,
        uint16_t window,
        const UiMutationRequest& req = {}) = 0;
    virtual std::vector<psb::svc::AllOffItemResult> allOutputsOff(
        bool immediate,
        const std::string& boardId,
        const std::string& groupId,
        const psb::svc::ServiceRequestContext& ctx) = 0;

    // History, Storage & Export
    virtual psb::store::SeriesResult querySeries(const std::string& boardId,
                                                 int ch,
                                                 int64_t fromMs,
                                                 int64_t toMs,
                                                 int maxBuckets) const = 0;
    virtual psb::store::HistogramResult queryHistogram(const std::string& boardId,
                                                       int ch,
                                                       int64_t fromMs,
                                                       int64_t toMs,
                                                       int binCount) const = 0;
    virtual std::vector<psb::store::SearchEpisode> searchEpisodes(
        const std::string& boardId,
        int ch,
        const std::string& kind,
        int64_t fromMs,
        int64_t toMs,
        int iThresholdRaw,
        int vErrThresholdRaw,
        const std::string& textQuery,
        int limit) const = 0;
    virtual std::vector<psb::store::StoredEvent> queryEvents(int64_t fromMs,
                                                             int64_t toMs,
                                                             int limit) const = 0;
    virtual psb::store::RetentionConfig getRetentionConfig() const = 0;
    virtual psb::store::PruneResult lastPruneResult() const = 0;
    virtual bool setRetentionConfig(const psb::store::RetentionConfig& cfg,
                                    const UiMutationRequest& req,
                                    std::string& errorOut) = 0;
    virtual psb::store::PruneResult pruneStorageNow(const UiMutationRequest& req = {}) = 0;
    virtual UiInfluxConfig getInfluxConfig() const { return {}; }
    virtual bool setInfluxConfig(const UiInfluxConfigUpdate& /*cfg*/,
                                 const UiMutationRequest& /*req*/,
                                 std::string& errorOut) {
        errorOut = "InfluxDB push configuration is read-only on this backend";
        return false;
    }
    virtual std::string exportCsv(const std::string& boardId,
                                  int ch,
                                  int64_t fromMs,
                                  int64_t toMs) const = 0;
    virtual bool exportSqliteSnapshot(std::string& bytesOut, std::string& errorOut) = 0;
    virtual std::string formatMetrics() const = 0;
};

} // namespace psb::ui
