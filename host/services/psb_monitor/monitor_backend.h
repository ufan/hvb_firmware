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
    virtual std::vector<AllOffItemResult> allHvOff(bool immediate) = 0;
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
    std::vector<AllOffItemResult> allHvOff(bool immediate) override;

private:
    static psb::svc::ServiceAccessPolicy localPolicy();
    static psb::svc::ServiceRequestContext localMutatingContext();

    MonitorConfig m_config;
    std::string m_tempTopologyPath;
    std::unique_ptr<psb::svc::ServiceRuntime> m_runtime;
};

} // namespace psb::monitor
