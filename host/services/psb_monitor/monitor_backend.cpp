// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "monitor_backend.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <unistd.h>

namespace psb::monitor {

namespace {

std::atomic<uint64_t> g_tempTopoCounter{0};

std::string makeTempTopologyPath() {
    const auto seq = ++g_tempTopoCounter;
    const auto pid = static_cast<long>(::getpid());
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    auto dir = std::filesystem::temp_directory_path();
    return (dir / ("psb_monitor_topo_" + std::to_string(pid) + "_" +
                   std::to_string(seq) + "_" + std::to_string(ts) + ".toml"))
        .string();
}

} // namespace

InProcessServiceBackend::InProcessServiceBackend(MonitorConfig config)
    : m_config(std::move(config)) {}

InProcessServiceBackend::~InProcessServiceBackend() {
    stop();
    if (!m_tempTopologyPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(m_tempTopologyPath, ec);
    }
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

    if (!m_config.topologyPath.empty()) {
        svcCfg.topologyPath = m_config.topologyPath;
    } else if (!m_config.port.empty()) {
        auto topo = MonitorConfig::synthesizeSingleBoardTopology(m_config);
        m_tempTopologyPath = makeTempTopologyPath();
        if (!topo.save(m_tempTopologyPath)) {
            errorOut = "failed to write synthesized single-board topology to " + m_tempTopologyPath;
            return false;
        }
        svcCfg.topologyPath = m_tempTopologyPath;
    } else {
        errorOut = "either --port <dev> or --topology <toml> must be specified";
        return false;
    }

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

std::vector<AllOffItemResult> InProcessServiceBackend::allHvOff(bool immediate) {
    std::vector<AllOffItemResult> results;
    if (!m_runtime) {
        return results;
    }
    const auto action = immediate ? psb::OutputAction::DisableImmediate
                                  : psb::OutputAction::DisableGraceful;
    const auto snap = m_runtime->snapshot();
    for (const auto& board : snap.boards) {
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

} // namespace psb::monitor
