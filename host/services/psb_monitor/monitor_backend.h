#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "monitor_config.h"
#include "service_command.h"
#include "service_event.h"
#include "service_runtime.h"
#include "service_snapshot.h"
#include "types.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace psb::monitor {

struct AllOffItemResult {
    std::string boardId;
    int channelIndex = 0;
    psb::svc::ServiceCommandResult result;
};

class IMonitorBackend {
public:
    virtual ~IMonitorBackend() = default;

    virtual bool start() = 0;
    virtual void stop() = 0;

    virtual psb::svc::ServiceSnapshot snapshot() const = 0;
    virtual psb::svc::EventReplay eventsAfter(uint64_t afterSequence) const = 0;
    virtual uint64_t latestEventSequence() const = 0;

    virtual psb::svc::ServiceCommandResult connectBoard(const std::string& boardId) = 0;
    virtual psb::svc::ServiceCommandResult reconnectBoard(const std::string& boardId) = 0;
    virtual psb::svc::ServiceCommandResult disconnectBoard(const std::string& boardId) = 0;
    virtual psb::svc::ServiceCommandResult setOperatingMode(const std::string& boardId,
                                                            psb::OpMode mode) = 0;
    virtual psb::svc::ServiceCommandResult setExtEnvPollInterval(const std::string& boardId,
                                                                 uint16_t seconds) = 0;
    virtual psb::svc::ServiceCommandResult setConfiguredTargetVoltage(const std::string& boardId,
                                                                      int channelIndex,
                                                                      int16_t raw) = 0;
    virtual psb::svc::ServiceCommandResult sendOutputAction(const std::string& boardId,
                                                            int channelIndex,
                                                            psb::OutputAction action) = 0;
    virtual psb::svc::ServiceCommandResult sendChannelFaultCommand(const std::string& boardId,
                                                                   int channelIndex,
                                                                   psb::ChannelFaultCommand command) = 0;
    virtual psb::svc::ServiceCommandResult sendParamAction(const std::string& boardId,
                                                           std::optional<int> channelIndex,
                                                           psb::ParamAction action) = 0;
    virtual psb::svc::ServiceCommandResult setStartupChannelPolicy(const std::string& boardId,
                                                                   uint16_t startupPolicy) {
        (void)boardId;
        (void)startupPolicy;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult setChannelRampConfig(const std::string& boardId,
                                                                int channelIndex,
                                                                uint16_t upStepRaw,
                                                                uint16_t upInterval,
                                                                uint16_t downStepRaw,
                                                                uint16_t downInterval) {
        (void)boardId;
        (void)channelIndex;
        (void)upStepRaw;
        (void)upInterval;
        (void)downStepRaw;
        (void)downInterval;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult setChannelCurrentProtection(const std::string& boardId,
                                                                       int channelIndex,
                                                                       psb::ProtectionMode mode,
                                                                       psb::OutputAction action,
                                                                       int16_t thresholdRaw,
                                                                       uint16_t safeBandPct,
                                                                       uint16_t derateStepRaw) {
        (void)boardId;
        (void)channelIndex;
        (void)mode;
        (void)action;
        (void)thresholdRaw;
        (void)safeBandPct;
        (void)derateStepRaw;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult setChannelRecovery(const std::string& boardId,
                                                              int channelIndex,
                                                              psb::RecoveryPolicy recPolicy,
                                                              uint16_t delay,
                                                              uint16_t maxCount,
                                                              uint16_t window) {
        (void)boardId;
        (void)channelIndex;
        (void)recPolicy;
        (void)delay;
        (void)maxCount;
        (void)window;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual std::vector<AllOffItemResult> allHvOff(bool immediate) = 0;
    virtual std::vector<AllOffItemResult> allHvOffScoped(bool immediate,
                                                         const std::string& boardId,
                                                         const std::string& groupId) {
        if (boardId.empty() && groupId.empty()) {
            return allHvOff(immediate);
        }
        (void)boardId;
        (void)groupId;
        return allHvOff(immediate);
    }

    virtual psb::TopologyConfig topologyConfig() const { return {}; }
    virtual std::string topologyPath() const { return {}; }
    virtual std::vector<psb::svc::ServiceRuntime::SerialPortEntry> listSerialPorts() const { return {}; }
    virtual std::vector<int> availableBaudRates() const { return {}; }
    virtual psb::svc::ServiceRuntime::SerialScanResult scanSerialPort(const std::string& port,
                                                                      int baudRate,
                                                                      int startSlaveId,
                                                                      int endSlaveId) {
        (void)port;
        (void)baudRate;
        (void)startSlaveId;
        (void)endSlaveId;
        return {false, "not supported", {}};
    }
    virtual psb::svc::ServiceCommandResult replaceTopology(psb::TopologyConfig topology,
                                                           bool persist = true) {
        (void)topology;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult saveTopology() {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult addBoard(const std::string& busName,
                                                    const std::string& port,
                                                    int baudRate,
                                                    int slaveId,
                                                    const std::string& boardId,
                                                    bool persist = true) {
        (void)busName;
        (void)port;
        (void)baudRate;
        (void)slaveId;
        (void)boardId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult removeBoard(const std::string& boardId,
                                                       bool persist = true) {
        (void)boardId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult renameBoard(const std::string& previousBoardId,
                                                       const std::string& nextBoardId,
                                                       bool persist = true) {
        (void)previousBoardId;
        (void)nextBoardId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& aliases,
        bool persist = true) {
        (void)boardId;
        (void)aliases;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult addGroup(const std::string& groupId,
                                                    bool persist = true) {
        (void)groupId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult removeGroup(const std::string& groupId,
                                                       bool persist = true) {
        (void)groupId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult renameGroup(const std::string& previousGroupId,
                                                       const std::string& nextGroupId,
                                                       bool persist = true) {
        (void)previousGroupId;
        (void)nextGroupId;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult addGroupChannel(const std::string& groupId,
                                                           const std::string& boardId,
                                                           int channelIndex,
                                                           const std::string& alias,
                                                           bool persist = true) {
        (void)groupId;
        (void)boardId;
        (void)channelIndex;
        (void)alias;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult removeGroupChannel(const std::string& groupId,
                                                              const std::string& alias,
                                                              bool persist = true) {
        (void)groupId;
        (void)alias;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
    virtual psb::svc::ServiceCommandResult renameGroupChannel(const std::string& groupId,
                                                              const std::string& previousAlias,
                                                              const std::string& nextAlias,
                                                              bool persist = true) {
        (void)groupId;
        (void)previousAlias;
        (void)nextAlias;
        (void)persist;
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "not supported"};
    }
};

class InProcessServiceBackend final : public IMonitorBackend {
public:
    explicit InProcessServiceBackend(MonitorConfig config);
    ~InProcessServiceBackend() override;

    bool init(std::string& errorOut);
    bool start() override;
    void stop() override;

    psb::svc::ServiceSnapshot snapshot() const override;
    psb::svc::EventReplay eventsAfter(uint64_t afterSequence) const override;
    uint64_t latestEventSequence() const override;

    psb::svc::ServiceCommandResult connectBoard(const std::string& boardId) override;
    psb::svc::ServiceCommandResult reconnectBoard(const std::string& boardId) override;
    psb::svc::ServiceCommandResult disconnectBoard(const std::string& boardId) override;
    psb::svc::ServiceCommandResult setOperatingMode(const std::string& boardId,
                                                    psb::OpMode mode) override;
    psb::svc::ServiceCommandResult setExtEnvPollInterval(const std::string& boardId,
                                                         uint16_t seconds) override;
    psb::svc::ServiceCommandResult setConfiguredTargetVoltage(const std::string& boardId,
                                                              int channelIndex,
                                                              int16_t raw) override;
    psb::svc::ServiceCommandResult sendOutputAction(const std::string& boardId,
                                                    int channelIndex,
                                                    psb::OutputAction action) override;
    psb::svc::ServiceCommandResult sendChannelFaultCommand(const std::string& boardId,
                                                           int channelIndex,
                                                           psb::ChannelFaultCommand command) override;
    psb::svc::ServiceCommandResult sendParamAction(const std::string& boardId,
                                                   std::optional<int> channelIndex,
                                                   psb::ParamAction action) override;
    psb::svc::ServiceCommandResult setStartupChannelPolicy(const std::string& boardId,
                                                           uint16_t startupPolicy) override;
    psb::svc::ServiceCommandResult setChannelRampConfig(const std::string& boardId,
                                                        int channelIndex,
                                                        uint16_t upStepRaw,
                                                        uint16_t upInterval,
                                                        uint16_t downStepRaw,
                                                        uint16_t downInterval) override;
    psb::svc::ServiceCommandResult setChannelCurrentProtection(const std::string& boardId,
                                                               int channelIndex,
                                                               psb::ProtectionMode mode,
                                                               psb::OutputAction action,
                                                               int16_t thresholdRaw,
                                                               uint16_t safeBandPct,
                                                               uint16_t derateStepRaw) override;
    psb::svc::ServiceCommandResult setChannelRecovery(const std::string& boardId,
                                                      int channelIndex,
                                                      psb::RecoveryPolicy recPolicy,
                                                      uint16_t delay,
                                                      uint16_t maxCount,
                                                      uint16_t window) override;
    std::vector<AllOffItemResult> allHvOff(bool immediate) override;
    std::vector<AllOffItemResult> allHvOffScoped(bool immediate,
                                                 const std::string& boardId,
                                                 const std::string& groupId) override;

    psb::TopologyConfig topologyConfig() const override;
    std::string topologyPath() const override;
    std::vector<psb::svc::ServiceRuntime::SerialPortEntry> listSerialPorts() const override;
    std::vector<int> availableBaudRates() const override;
    psb::svc::ServiceRuntime::SerialScanResult scanSerialPort(const std::string& port,
                                                              int baudRate,
                                                              int startSlaveId,
                                                              int endSlaveId) override;
    psb::svc::ServiceCommandResult replaceTopology(psb::TopologyConfig topology,
                                                   bool persist = true) override;
    psb::svc::ServiceCommandResult saveTopology() override;
    psb::svc::ServiceCommandResult addBoard(const std::string& busName,
                                            const std::string& port,
                                            int baudRate,
                                            int slaveId,
                                            const std::string& boardId,
                                            bool persist = true) override;
    psb::svc::ServiceCommandResult removeBoard(const std::string& boardId,
                                               bool persist = true) override;
    psb::svc::ServiceCommandResult renameBoard(const std::string& previousBoardId,
                                               const std::string& nextBoardId,
                                               bool persist = true) override;
    psb::svc::ServiceCommandResult setBoardChannelAliases(
        const std::string& boardId,
        const std::vector<std::string>& aliases,
        bool persist = true) override;
    psb::svc::ServiceCommandResult addGroup(const std::string& groupId,
                                            bool persist = true) override;
    psb::svc::ServiceCommandResult removeGroup(const std::string& groupId,
                                               bool persist = true) override;
    psb::svc::ServiceCommandResult renameGroup(const std::string& previousGroupId,
                                               const std::string& nextGroupId,
                                               bool persist = true) override;
    psb::svc::ServiceCommandResult addGroupChannel(const std::string& groupId,
                                                   const std::string& boardId,
                                                   int channelIndex,
                                                   const std::string& alias,
                                                   bool persist = true) override;
    psb::svc::ServiceCommandResult removeGroupChannel(const std::string& groupId,
                                                      const std::string& alias,
                                                      bool persist = true) override;
    psb::svc::ServiceCommandResult renameGroupChannel(const std::string& groupId,
                                                      const std::string& previousAlias,
                                                      const std::string& nextAlias,
                                                      bool persist = true) override;

private:
    static psb::svc::ServiceAccessPolicy localPolicy();
    static psb::svc::ServiceRequestContext localMutatingContext();

    MonitorConfig m_config;
    std::string m_resolvedTopologyPath;
    std::unique_ptr<psb::svc::ServiceRuntime> m_runtime;
};

} // namespace psb::monitor
