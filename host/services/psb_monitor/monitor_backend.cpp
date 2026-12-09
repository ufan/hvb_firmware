// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "monitor_backend.h"

#include <filesystem>

namespace psb::monitor {

InProcessServiceBackend::InProcessServiceBackend(MonitorConfig config)
    : m_config(std::move(config)) {}

InProcessServiceBackend::~InProcessServiceBackend() {
    stop();
}

psb::svc::ServiceAccessPolicy InProcessServiceBackend::localPolicy() {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = false;
    return policy;
}

psb::svc::ServiceRequestContext InProcessServiceBackend::localMutatingContext() {
    psb::svc::ServiceRequestContext ctx(
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "psb-monitor");
    ctx.clientKind = "psb-monitor";
    ctx.operatorId = "local-operator";
    ctx.operatorDisplayName = "PSB Monitor";
    return ctx;
}

bool InProcessServiceBackend::init(std::string& errorOut) {
    psb::svc::ServiceConfig svcCfg = psb::svc::ServiceConfig::defaults();
    svcCfg.instanceId = "psb-monitor";
    svcCfg.pollIntervalMs = m_config.pollIntervalMs > 0 ? m_config.pollIntervalMs : 1000;
    svcCfg.allowLocalMutatingOperations = true;
    svcCfg.allowRemoteMutatingOperations = false;

    m_resolvedTopologyPath = MonitorConfig::resolveTopologyPath(m_config);
    {
        std::error_code ec;
        const auto parent = std::filesystem::path(m_resolvedTopologyPath).parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
        }
    }

    if (m_config.topologyPath.empty() && !m_config.port.empty()) {
        if (!std::filesystem::exists(m_resolvedTopologyPath)) {
            const auto topo = MonitorConfig::synthesizeSingleBoardTopology(m_config);
            if (!topo.save(m_resolvedTopologyPath)) {
                errorOut = "failed to write synthesized single-board topology to " + m_resolvedTopologyPath;
                return false;
            }
        }
    } else if (!std::filesystem::exists(m_resolvedTopologyPath)) {
        const psb::TopologyConfig emptyTopo;
        if (!emptyTopo.save(m_resolvedTopologyPath)) {
            errorOut = "failed to write default topology to " + m_resolvedTopologyPath;
            return false;
        }
    }

    svcCfg.topologyPath = m_resolvedTopologyPath;

    auto created = psb::svc::ServiceRuntime::create(svcCfg);
    if (!created.has_value() || !(*created)) {
        errorOut = "failed to initialize ServiceRuntime from topology: " + svcCfg.topologyPath;
        return false;
    }
    m_runtime = std::move(*created);
    return true;
}

bool InProcessServiceBackend::start() {
    if (!m_runtime) {
        return false;
    }
    m_runtime->start();
    return true;
}

void InProcessServiceBackend::stop() {
    if (m_runtime) {
        m_runtime->stop();
    }
}

psb::svc::ServiceSnapshot InProcessServiceBackend::snapshot() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->snapshot();
}

psb::svc::EventReplay InProcessServiceBackend::eventsAfter(uint64_t afterSequence) const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->events().replayAfter(afterSequence);
}

uint64_t InProcessServiceBackend::latestEventSequence() const {
    if (!m_runtime) {
        return 0;
    }
    return m_runtime->events().latestSequence();
}

psb::svc::ServiceCommandResult InProcessServiceBackend::connectBoard(const std::string& boardId) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->connectBoard(localPolicy(), localMutatingContext(), boardId);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::reconnectBoard(const std::string& boardId) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->reconnectBoard(localPolicy(), localMutatingContext(), boardId);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::disconnectBoard(const std::string& boardId) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->disconnectBoard(localPolicy(), localMutatingContext(), boardId);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setOperatingMode(const std::string& boardId,
                                                                         psb::OpMode mode) {
    if (mode == psb::OpMode::Calibration) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false,
                "calibration mode is permanently disabled in psb-monitor"};
    }
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setOperatingMode(localPolicy(), localMutatingContext(), boardId, mode);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setExtEnvPollInterval(
    const std::string& boardId, uint16_t seconds) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setExtEnvPollInterval(localPolicy(), localMutatingContext(), boardId, seconds);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setConfiguredTargetVoltage(
    const std::string& boardId, int channelIndex, int16_t raw) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setConfiguredTargetVoltage(
        localPolicy(), localMutatingContext(), boardId, channelIndex, raw);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::sendOutputAction(
    const std::string& boardId, int channelIndex, psb::OutputAction action) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendOutputAction(
        localPolicy(), localMutatingContext(), boardId, channelIndex, action);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::sendChannelFaultCommand(
    const std::string& boardId, int channelIndex, psb::ChannelFaultCommand command) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendChannelFaultCommand(
        localPolicy(), localMutatingContext(), boardId, channelIndex, command);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::sendParamAction(
    const std::string& boardId, std::optional<int> channelIndex, psb::ParamAction action) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendParamAction(
        localPolicy(), localMutatingContext(), boardId, channelIndex, action);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setStartupChannelPolicy(
    const std::string& boardId, uint16_t startupPolicy) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setStartupChannelPolicy(
        localPolicy(), localMutatingContext(), boardId, startupPolicy);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setChannelRampConfig(
    const std::string& boardId,
    int channelIndex,
    uint16_t upStepRaw,
    uint16_t upInterval,
    uint16_t downStepRaw,
    uint16_t downInterval) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelRampConfig(localPolicy(),
                                           localMutatingContext(),
                                           boardId,
                                           channelIndex,
                                           upStepRaw,
                                           upInterval,
                                           downStepRaw,
                                           downInterval);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setChannelCurrentProtection(
    const std::string& boardId,
    int channelIndex,
    psb::ProtectionMode mode,
    psb::OutputAction action,
    int16_t thresholdRaw,
    uint16_t safeBandPct,
    uint16_t derateStepRaw) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelCurrentProtection(localPolicy(),
                                                  localMutatingContext(),
                                                  boardId,
                                                  channelIndex,
                                                  mode,
                                                  action,
                                                  thresholdRaw,
                                                  safeBandPct,
                                                  derateStepRaw);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setChannelRecovery(
    const std::string& boardId,
    int channelIndex,
    psb::RecoveryPolicy recPolicy,
    uint16_t delay,
    uint16_t maxCount,
    uint16_t window) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelRecovery(
        localPolicy(), localMutatingContext(), boardId, channelIndex, recPolicy, delay, maxCount, window);
}

std::vector<AllOffItemResult> InProcessServiceBackend::allHvOff(bool immediate) {
    return allHvOffScoped(immediate, {}, {});
}

std::vector<AllOffItemResult> InProcessServiceBackend::allHvOffScoped(
    bool immediate,
    const std::string& boardId,
    const std::string& groupId) {
    std::vector<AllOffItemResult> results;
    if (!m_runtime) {
        return results;
    }
    const auto action = immediate ? psb::OutputAction::DisableImmediate
                                  : psb::OutputAction::DisableGraceful;
    const auto snap = m_runtime->snapshot();

    if (!groupId.empty()) {
        for (const auto& grp : snap.topology.groups) {
            if (grp.groupId != groupId) {
                continue;
            }
            for (const auto& gc : grp.channels) {
                bool boardOnline = false;
                for (const auto& board : snap.boards) {
                    if (board.boardId == gc.boardId &&
                        board.state == psb::svc::BoardConnectionState::Online) {
                        boardOnline = true;
                        break;
                    }
                }
                if (!boardOnline) {
                    continue;
                }
                auto res = sendOutputAction(gc.boardId, gc.channelIndex, action);
                results.push_back({gc.boardId, gc.channelIndex, std::move(res)});
            }
            break;
        }
        return results;
    }

    for (const auto& board : snap.boards) {
        if (!boardId.empty() && board.boardId != boardId) {
            continue;
        }
        if (board.state != psb::svc::BoardConnectionState::Online) {
            continue;
        }
        for (const auto& ch : board.channels) {
            auto res = sendOutputAction(board.boardId, ch.channelIndex, action);
            results.push_back({board.boardId, ch.channelIndex, std::move(res)});
        }
    }
    return results;
}

psb::TopologyConfig InProcessServiceBackend::topologyConfig() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->topologyConfig();
}

std::string InProcessServiceBackend::topologyPath() const {
    return m_resolvedTopologyPath;
}

std::vector<psb::svc::ServiceRuntime::SerialPortEntry> InProcessServiceBackend::listSerialPorts() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->listSerialPorts();
}

std::vector<int> InProcessServiceBackend::availableBaudRates() const {
    return psb::svc::ServiceRuntime::availableBaudRates();
}

psb::svc::ServiceRuntime::SerialScanResult InProcessServiceBackend::scanSerialPort(
    const std::string& port,
    int baudRate,
    int startSlaveId,
    int endSlaveId) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    return m_runtime->scanSerialPort(
        localPolicy(), localMutatingContext(), port, baudRate, startSlaveId, endSlaveId);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::replaceTopology(
    psb::TopologyConfig topology,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->replaceTopology(
        localPolicy(), localMutatingContext(), std::move(topology), persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::saveTopology() {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->saveTopology(localPolicy(), localMutatingContext());
}

psb::svc::ServiceCommandResult InProcessServiceBackend::addBoard(
    const std::string& busName,
    const std::string& port,
    int baudRate,
    int slaveId,
    const std::string& boardId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addBoard(
        localPolicy(), localMutatingContext(), busName, port, baudRate, slaveId, boardId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::removeBoard(
    const std::string& boardId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeBoard(localPolicy(), localMutatingContext(), boardId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::renameBoard(
    const std::string& previousBoardId,
    const std::string& nextBoardId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->renameBoard(
        localPolicy(), localMutatingContext(), previousBoardId, nextBoardId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::setBoardChannelAliases(
    const std::string& boardId,
    const std::vector<std::string>& aliases,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setBoardChannelAliases(
        localPolicy(), localMutatingContext(), boardId, aliases, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::addGroup(
    const std::string& groupId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addGroup(localPolicy(), localMutatingContext(), groupId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::removeGroup(
    const std::string& groupId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeGroup(localPolicy(), localMutatingContext(), groupId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::renameGroup(
    const std::string& previousGroupId,
    const std::string& nextGroupId,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->renameGroup(
        localPolicy(), localMutatingContext(), previousGroupId, nextGroupId, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::addGroupChannel(
    const std::string& groupId,
    const std::string& boardId,
    int channelIndex,
    const std::string& alias,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addGroupChannel(
        localPolicy(), localMutatingContext(), groupId, boardId, channelIndex, alias, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::removeGroupChannel(
    const std::string& groupId,
    const std::string& alias,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeGroupChannel(
        localPolicy(), localMutatingContext(), groupId, alias, persist);
}

psb::svc::ServiceCommandResult InProcessServiceBackend::renameGroupChannel(
    const std::string& groupId,
    const std::string& previousAlias,
    const std::string& nextAlias,
    bool persist) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->renameGroupChannel(
        localPolicy(), localMutatingContext(), groupId, previousAlias, nextAlias, persist);
}

} // namespace psb::monitor
