#include "service_runtime.h"

#include "psb_serial_bus.h"
#include "service_commands.h"
#include "service_topology.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

namespace psb::svc {

ServiceRuntime::ServiceRuntime(ServiceConfig config)
    : m_config(std::move(config)),
      m_startedAt(std::chrono::system_clock::now()),
      m_events(m_config.eventRingCapacity) {}

ServiceRuntime::~ServiceRuntime() {
    stop();
}

void ServiceRuntime::setCommandAuditSink(ServiceCommandAuditSink sink) {
    m_auditor.setSink(std::move(sink));
}

std::optional<std::unique_ptr<ServiceRuntime>> ServiceRuntime::create(const ServiceConfig& config) {
    auto loaded = loadServiceTopology(config.topologyPath);
    if (!loaded.has_value()) {
        return std::nullopt;
    }

    auto runtime = std::unique_ptr<ServiceRuntime>(new ServiceRuntime(config));
    runtime->m_topologyConfig = std::move(*loaded);
    for (const auto& bus : runtime->m_topologyConfig.buses) {
        runtime->ensureSharedBusLocked(bus.port, bus.baudRate);
    }
    runtime->m_topology = makeTopologySnapshot(runtime->m_topologyConfig, runtime->m_topologyRevision);
    runtime->m_boards = createBoardRuntimes(runtime->m_topology,
                                            runtime->m_config.pollFailureOfflineThreshold,
                                            runtime->m_buses);

    runtime->m_events.append(ServiceEventKind::ServiceStarted, "psb-svc", "service started");
    runtime->m_events.append(ServiceEventKind::TopologyLoaded,
                             config.topologyPath,
                             std::to_string(runtime->m_topology.boards.size()) + " board(s)");
    return runtime;
}

void ServiceRuntime::attachBoardEventSink(BoardRuntime& board) {
    board.setEventSink([this](ServiceEventKind kind, const std::string& source, const std::string& text) {
        m_events.append(kind, source, text);
    });
}

bool ServiceRuntime::connectBoardForOrchestration(BoardRuntime& board) {
    const auto id = board.boardId();
    m_events.append(ServiceEventKind::BoardConnecting, id, "connecting");
    if (board.connect(m_config.connectTimeoutMs)) {
        m_events.append(ServiceEventKind::BoardOnline, id, "online");
        return true;
    }
    const auto snap = board.snapshot();
    m_events.append(ServiceEventKind::BoardOffline, id, snap.lastError);
    return false;
}

void ServiceRuntime::start() {
    std::vector<std::shared_ptr<BoardRuntime>> boardsToStart;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_started) {
            return;
        }
        m_started = true;
        boardsToStart = m_boards;
    }

    std::vector<std::shared_ptr<BoardRuntime>> onlineBoards;
    for (const auto& board : boardsToStart) {
        attachBoardEventSink(*board);
        if (connectBoardForOrchestration(*board)) {
            onlineBoards.push_back(board);
        }
    }

    for (const auto& board : onlineBoards) {
        board->startPolling(m_config.pollIntervalMs);
    }
}

void ServiceRuntime::stop() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started) {
        return;
    }
    for (auto& board : m_boards) {
        board->stop();
    }
    m_events.append(ServiceEventKind::ServiceStopping, "psb-svc", "service stopping");
    m_started = false;
}

WriteLeaseDecision ServiceRuntime::acquireWriteLease(const ServiceRequestContext& request,
                                                     const std::string& participantId) {
    return m_writeGate.acquire(request, participantId);
}

WriteLeaseDecision ServiceRuntime::renewWriteLease(const ServiceRequestContext& request,
                                                   const std::string& participantId) {
    return m_writeGate.renew(request, participantId);
}

WriteLeaseDecision ServiceRuntime::releaseWriteLease(const ServiceRequestContext& request) {
    return m_writeGate.release(request);
}

WriteLeaseDecision ServiceRuntime::closeWriteLeaseParticipant(const ServiceRequestContext& request,
                                                              const std::string& participantId) {
    return m_writeGate.closeParticipant(request, participantId);
}

WriteLeaseDecision ServiceRuntime::forceReleaseWriteLease(const ServiceRequestContext& request,
                                                          const std::string& reason) {
    return m_writeGate.forceRelease(request, reason, m_events);
}

WriteLeaseDecision ServiceRuntime::forceAcquireWriteLease(const ServiceRequestContext& request,
                                                          const std::string& reason) {
    return m_writeGate.forceAcquire(request, reason, m_events);
}

WriteLeaseState ServiceRuntime::writeLeaseStatus() {
    return m_writeGate.status();
}

/* requires m_mutex */
std::shared_ptr<BoardRuntime> ServiceRuntime::findBoardLocked(const std::string& boardId) const {
    for (const auto& board : m_boards) {
        if (board->boardId() == boardId) {
            return board;
        }
    }
    return nullptr;
}

/* requires m_mutex */
std::shared_ptr<SharedSerialBus> ServiceRuntime::ensureSharedBusLocked(const std::string& port,
                                                                       int baudRate) {
    const auto key = makeSerialBusKey(port, baudRate);
    auto& entry = m_buses[key];
    if (!entry) {
        entry = std::make_shared<SharedSerialBus>();
        entry->port = port;
        entry->baudRate = baudRate;
    }
    return entry;
}

/* requires m_mutex */
void ServiceRuntime::pruneUnusedBusesLocked() {
    std::set<std::string> configuredKeys;
    for (const auto& bus : m_topologyConfig.buses) {
        configuredKeys.insert(makeSerialBusKey(bus.port, bus.baudRate));
    }

    for (auto it = m_buses.begin(); it != m_buses.end(); ) {
        if (configuredKeys.find(it->first) != configuredKeys.end()) {
            ++it;
            continue;
        }
        bool hasActive = false;
        if (it->second) {
            std::lock_guard<std::mutex> busLock(it->second->mutex);
            hasActive = (it->second->activeSessions > 0);
        }
        if (!hasActive) {
            it = m_buses.erase(it);
        } else {
            ++it;
        }
    }
}

/* requires m_mutex */
ServiceCommandResult ServiceRuntime::acceptCommandLocked(const ServiceAccessPolicy& policy,
                                                         ServiceRequestContext request,
                                                         const std::string& target,
                                                         std::string acceptedMessage) {
    auto auth = m_writeGate.authorizeMutatingCommand(policy, std::move(request));
    if (!auth.accepted) {
        return auth;
    }
    m_events.append(ServiceEventKind::CommandAccepted, target, std::move(acceptedMessage));
    return auth;
}

/* requires m_mutex */
ServiceCommandResult ServiceRuntime::acceptBoardCommandLocked(const ServiceAccessPolicy& policy,
                                                              ServiceRequestContext request,
                                                              const std::string& boardId,
                                                              std::string acceptedMessage,
                                                              std::shared_ptr<BoardRuntime>& target) {
    const auto auth = m_writeGate.authorizeMutatingCommand(policy, std::move(request));
    if (!auth.accepted) {
        return auth;
    }
    target = findBoardLocked(boardId);
    if (!target) {
        return {ServiceCommandStatus::NotFound, false, false, "board not found"};
    }
    m_events.append(ServiceEventKind::CommandAccepted, boardId, std::move(acceptedMessage));
    return auth;
}

ServiceCommandResult ServiceRuntime::runBoardCommand(
    std::string command,
    const ServiceAccessPolicy& policy,
    const ServiceRequestContext& request,
    const std::string& boardId,
    std::string acceptedMessage,
    const std::function<ServiceCommandResult(BoardRuntime&, const ServiceCommandResult&, bool)>& executor) {
    std::shared_ptr<BoardRuntime> target;
    bool serviceStarted = false;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = acceptBoardCommandLocked(policy, request, boardId, std::move(acceptedMessage), target);
        if (auth.accepted && target) {
            serviceStarted = m_started;
        }
    }
    if (!auth.accepted || !target) {
        return m_auditor.record(std::move(command), boardId, auth, request, m_events);
    }
    return m_auditor.record(std::move(command),
                            boardId,
                            executor(*target, auth, serviceStarted),
                            request,
                            m_events);
}

ServiceCommandResult ServiceRuntime::connectBoard(const ServiceAccessPolicy& policy,
                                                  ServiceRequestContext request,
                                                  const std::string& boardId) {
    return runBoardCommand("connect", policy, request, boardId, "connect accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool started) {
                               return executeBoardConnect(board, boardId, auth, started,
                                                          m_config.connectTimeoutMs,
                                                          m_config.pollIntervalMs, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::reconnectBoard(const ServiceAccessPolicy& policy,
                                                    ServiceRequestContext request,
                                                    const std::string& boardId) {
    return runBoardCommand("reconnect", policy, request, boardId, "reconnect accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool started) {
                               return executeBoardReconnect(board, boardId, auth, started,
                                                            m_config.connectTimeoutMs,
                                                            m_config.pollIntervalMs, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::disconnectBoard(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId) {
    return runBoardCommand("disconnect", policy, request, boardId, "disconnect accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               return executeBoardDisconnect(board, boardId, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::setOperatingMode(const ServiceAccessPolicy& policy,
                                                      ServiceRequestContext request,
                                                      const std::string& boardId,
                                                      psb::OpMode mode) {
    std::shared_ptr<BoardRuntime> target;
    ServiceCommandResult found;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        found = m_writeGate.authorizeMutatingCommand(policy, request);
        if (found.accepted) {
            target = findBoardLocked(boardId);
            if (target && mode != psb::OpMode::Calibration) {
                m_events.append(ServiceEventKind::CommandAccepted,
                                boardId,
                                "set operating mode accepted");
            }
        }
    }

    if (!found.accepted) {
        return m_auditor.record("set-operating-mode", boardId, found, request, m_events);
    }
    if (!target) {
        return m_auditor.record("set-operating-mode",
                                boardId,
                                {ServiceCommandStatus::NotFound, false, false, "board not found"},
                                request,
                                m_events);
    }
    if (mode == psb::OpMode::Calibration) {
        return m_auditor.record("set-operating-mode",
                                boardId,
                                {ServiceCommandStatus::Rejected,
                                 false,
                                 false,
                                 "calibration is outside psb-svc"},
                                request,
                                m_events);
    }

    return m_auditor.record("set-operating-mode",
                            boardId,
                            executeSetOperatingMode(*target, boardId, mode, found, m_events),
                            request,
                            m_events);
}

ServiceCommandResult ServiceRuntime::setExtEnvPollInterval(const ServiceAccessPolicy& policy,
                                                           ServiceRequestContext request,
                                                           const std::string& boardId,
                                                           uint16_t seconds) {
    return runBoardCommand("set-ext-env-poll-interval",
                           policy,
                           request,
                           boardId,
                           "set ext env poll interval accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               if (seconds > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
                                   const std::string msg = "ext env poll interval out of range (0..3600 s)";
                                   m_events.append(ServiceEventKind::CommandFinished, boardId, msg);
                                   return withOverrideMetadata(
                                       {ServiceCommandStatus::Failed, true, false, msg},
                                       auth);
                               }
                               return executeSetExtEnvPollInterval(board, boardId, seconds, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::setConfiguredTargetVoltage(const ServiceAccessPolicy& policy,
                                                                ServiceRequestContext request,
                                                                const std::string& boardId,
                                                                int channelIndex,
                                                                int16_t raw) {
    return runBoardCommand("set-channel-target", policy, request, boardId, "set channel target accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               return executeSetConfiguredTargetVoltage(board, boardId, channelIndex,
                                                                        raw, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::sendOutputAction(const ServiceAccessPolicy& policy,
                                                      ServiceRequestContext request,
                                                      const std::string& boardId,
                                                      int channelIndex,
                                                      psb::OutputAction action) {
    return runBoardCommand("send-output-action", policy, request, boardId, "send output action accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               return executeSendOutputAction(board, boardId, channelIndex,
                                                              action, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::sendChannelFaultCommand(const ServiceAccessPolicy& policy,
                                                             ServiceRequestContext request,
                                                             const std::string& boardId,
                                                             int channelIndex,
                                                             psb::ChannelFaultCommand command) {
    return runBoardCommand("send-channel-fault-command", policy, request, boardId,
                           "send channel fault command accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               return executeSendChannelFaultCommand(board, boardId, channelIndex,
                                                                     command, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::sendParamAction(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId,
                                                     std::optional<int> channelIndex,
                                                     psb::ParamAction action) {
    return runBoardCommand("send-param-action", policy, request, boardId, "send param action accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               return executeSendParamAction(board, boardId, channelIndex,
                                                             action, auth, m_events);
                           });
}

ServiceCommandResult ServiceRuntime::setStartupChannelPolicy(const ServiceAccessPolicy& policy,
                                                             ServiceRequestContext request,
                                                             const std::string& boardId,
                                                             uint16_t startupPolicy) {
    return runBoardCommand("set-startup-channel-policy", policy, request, boardId,
                           "set startup channel policy accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               std::string error;
                               if (!board.setStartupChannelPolicy(startupPolicy, error)) {
                                   m_events.append(ServiceEventKind::CommandFinished, boardId, error);
                                   return withOverrideMetadata(
                                       {ServiceCommandStatus::Failed, true, false, error}, auth);
                               }
                               const std::string msg = "startup channel policy updated";
                               m_events.append(ServiceEventKind::CommandFinished, boardId, msg);
                               return withOverrideMetadata(
                                   {ServiceCommandStatus::Completed, true, true, msg}, auth);
                           });
}

ServiceCommandResult ServiceRuntime::setChannelRampConfig(const ServiceAccessPolicy& policy,
                                                          ServiceRequestContext request,
                                                          const std::string& boardId,
                                                          int channelIndex,
                                                          uint16_t upStepRaw,
                                                          uint16_t upInterval,
                                                          uint16_t downStepRaw,
                                                          uint16_t downInterval) {
    return runBoardCommand("set-channel-ramp", policy, request, boardId,
                           "set channel ramp accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               std::string error;
                               if (!board.setChannelRampConfig(channelIndex, upStepRaw, upInterval,
                                                               downStepRaw, downInterval, error)) {
                                   m_events.append(ServiceEventKind::CommandFinished, boardId, error);
                                   return withOverrideMetadata(
                                       {ServiceCommandStatus::Failed, true, false, error}, auth);
                               }
                               const std::string msg =
                                   "CH" + std::to_string(channelIndex) + " ramp config updated";
                               m_events.append(ServiceEventKind::CommandFinished, boardId, msg);
                               return withOverrideMetadata(
                                   {ServiceCommandStatus::Completed, true, true, msg}, auth);
                           });
}

ServiceCommandResult ServiceRuntime::setChannelCurrentProtection(const ServiceAccessPolicy& policy,
                                                                 ServiceRequestContext request,
                                                                 const std::string& boardId,
                                                                 int channelIndex,
                                                                 psb::ProtectionMode mode,
                                                                 psb::OutputAction action,
                                                                 int16_t thresholdRaw,
                                                                 uint16_t safeBandPct,
                                                                 uint16_t derateStepRaw) {
    return runBoardCommand("set-channel-protection", policy, request, boardId,
                           "set channel protection accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               std::string error;
                               if (!board.setChannelCurrentProtection(channelIndex, mode, action,
                                                                      thresholdRaw, safeBandPct,
                                                                      derateStepRaw, error)) {
                                   m_events.append(ServiceEventKind::CommandFinished, boardId, error);
                                   return withOverrideMetadata(
                                       {ServiceCommandStatus::Failed, true, false, error}, auth);
                               }
                               const std::string msg =
                                   "CH" + std::to_string(channelIndex) + " current protection updated";
                               m_events.append(ServiceEventKind::CommandFinished, boardId, msg);
                               return withOverrideMetadata(
                                   {ServiceCommandStatus::Completed, true, true, msg}, auth);
                           });
}

ServiceCommandResult ServiceRuntime::setChannelRecovery(const ServiceAccessPolicy& policy,
                                                        ServiceRequestContext request,
                                                        const std::string& boardId,
                                                        int channelIndex,
                                                        psb::RecoveryPolicy recPolicy,
                                                        uint16_t delay,
                                                        uint16_t maxCount,
                                                        uint16_t window) {
    return runBoardCommand("set-channel-recovery", policy, request, boardId,
                           "set channel recovery accepted",
                           [&](BoardRuntime& board, const ServiceCommandResult& auth, bool) {
                               std::string error;
                               if (!board.setChannelRecovery(channelIndex, recPolicy, delay,
                                                             maxCount, window, error)) {
                                   m_events.append(ServiceEventKind::CommandFinished, boardId, error);
                                   return withOverrideMetadata(
                                       {ServiceCommandStatus::Failed, true, false, error}, auth);
                               }
                               const std::string msg =
                                   "CH" + std::to_string(channelIndex) + " recovery config updated";
                               m_events.append(ServiceEventKind::CommandFinished, boardId, msg);
                               return withOverrideMetadata(
                                   {ServiceCommandStatus::Completed, true, true, msg}, auth);
                           });
}

ServiceCommandResult ServiceRuntime::replaceTopology(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     TopologyConfig topology,
                                                     bool persist) {
    return applyTopologyChange("replace-topology", "topology", policy, std::move(topology),
                               persist, request, std::nullopt, std::nullopt, "");
}

ServiceCommandResult ServiceRuntime::mutateTopology(
    std::string command,
    const std::string& initialTarget,
    const ServiceAccessPolicy& policy,
    const ServiceRequestContext& request,
    bool persist,
    const std::function<TopologyMutationOutcome(TopologyConfig&)>& mutator) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = m_writeGate.authorizeMutatingCommand(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return m_auditor.record(std::move(command), initialTarget, auth, request, m_events);
    }

    auto outcome = mutator(topology);
    if (!outcome.ok()) {
        return m_auditor.record(std::move(command),
                                initialTarget,
                                {ServiceCommandStatus::Failed, false, false, outcome.error},
                                request,
                                m_events);
    }

    return applyTopologyChange(std::move(command), outcome.target, policy, std::move(topology),
                               persist, request, baseRevision, outcome.eventKind,
                               std::move(outcome.eventText));
}

ServiceCommandResult ServiceRuntime::renameBoard(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& previousBoardId,
                                                 const std::string& nextBoardId,
                                                 bool persist) {
    return mutateTopology("rename-board", previousBoardId, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateRenameBoard(t, previousBoardId, nextBoardId);
                          });
}

ServiceCommandResult ServiceRuntime::setBoardChannelAliases(
    const ServiceAccessPolicy& policy,
    ServiceRequestContext request,
    const std::string& boardId,
    const std::vector<std::string>& channelAliases,
    bool persist) {
    return mutateTopology("set-board-channel-aliases", boardId, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateSetBoardChannelAliases(t, boardId, channelAliases);
                          });
}

ServiceCommandResult ServiceRuntime::renameGroup(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& previousGroupId,
                                                 const std::string& nextGroupId,
                                                 bool persist) {
    return mutateTopology("rename-group", previousGroupId, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateRenameGroup(t, previousGroupId, nextGroupId);
                          });
}

ServiceCommandResult ServiceRuntime::renameGroupChannel(const ServiceAccessPolicy& policy,
                                                        ServiceRequestContext request,
                                                        const std::string& groupId,
                                                        const std::string& previousAlias,
                                                        const std::string& nextAlias,
                                                        bool persist) {
    return mutateTopology("rename-group-channel", groupId + "/" + previousAlias, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateRenameGroupChannel(t, groupId, previousAlias, nextAlias);
                          });
}

ServiceCommandResult ServiceRuntime::addGroup(const ServiceAccessPolicy& policy,
                                              ServiceRequestContext request,
                                              const std::string& groupId,
                                              bool persist) {
    return mutateTopology("add-group", groupId, policy, request, persist,
                          [&](TopologyConfig& t) { return mutateAddGroup(t, groupId); });
}

ServiceCommandResult ServiceRuntime::addGroupChannel(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& groupId,
                                                     const std::string& boardId,
                                                     int channelIndex,
                                                     const std::string& alias,
                                                     bool persist) {
    const auto initialTarget = groupChannelCommandTarget(groupId, channelIndex, alias);
    return mutateTopology("add-group-channel", initialTarget, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateAddGroupChannel(t, groupId, boardId, channelIndex, alias);
                          });
}

ServiceCommandResult ServiceRuntime::removeBoard(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& boardId,
                                                 bool persist) {
    return mutateTopology("remove-board", boardId, policy, request, persist,
                          [&](TopologyConfig& t) { return mutateRemoveBoard(t, boardId); });
}

ServiceCommandResult ServiceRuntime::addBoard(const ServiceAccessPolicy& policy,
                                              ServiceRequestContext request,
                                              const std::string& busName,
                                              const std::string& port,
                                              int baudRate,
                                              int slaveId,
                                              const std::string& boardId,
                                              bool persist) {
    return mutateTopology("add-board", boardId, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateAddBoard(t, busName, port, baudRate, slaveId, boardId);
                          });
}

ServiceCommandResult ServiceRuntime::removeGroup(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& groupId,
                                                 bool persist) {
    return mutateTopology("remove-group", groupId, policy, request, persist,
                          [&](TopologyConfig& t) { return mutateRemoveGroup(t, groupId); });
}

ServiceCommandResult ServiceRuntime::removeGroupChannel(const ServiceAccessPolicy& policy,
                                                        ServiceRequestContext request,
                                                        const std::string& groupId,
                                                        const std::string& alias,
                                                        bool persist) {
    return mutateTopology("remove-group-channel", groupId + "/" + alias, policy, request, persist,
                          [&](TopologyConfig& t) {
                              return mutateRemoveGroupChannel(t, groupId, alias);
                          });
}

ServiceCommandResult ServiceRuntime::saveTopology(const ServiceAccessPolicy& policy,
                                                  ServiceRequestContext request) {
    const std::string commandTarget = "topology";
    TopologyConfig topology;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = acceptCommandLocked(policy, request, commandTarget, "save topology accepted");
        if (auth.accepted) {
            topology = m_topologyConfig;
        }
    }
    if (!auth.accepted) {
        return m_auditor.record("save-topology", commandTarget, auth, request, m_events);
    }

    return m_auditor.record("save-topology",
                            commandTarget,
                            executeSaveTopology(topology, m_config.topologyPath,
                                                commandTarget, auth, m_events),
                            request,
                            m_events);
}

ServiceCommandResult ServiceRuntime::applyTopologyChange(std::string command,
                                                         const std::string& target,
                                                         const ServiceAccessPolicy& policy,
                                                         TopologyConfig topology,
                                                         bool persist,
                                                         const ServiceRequestContext& request,
                                                         std::optional<uint64_t> baseRevision,
                                                         std::optional<ServiceEventKind> eventKind,
                                                         std::string eventText) {
    const std::string completedMessage =
        command == "replace-topology" ? "topology replaced" : "topology updated";
    std::vector<std::shared_ptr<BoardRuntime>> boardsToStop;
    std::vector<std::shared_ptr<BoardRuntime>> boardsToConnect;
    ServiceCommandResult result;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        result = m_writeGate.authorizeMutatingCommand(policy, request);
        if (result.accepted) {
            const auto validationError = validateTopologyForService(topology);
            if (baseRevision.has_value() && *baseRevision != m_topologyRevision) {
                result = {ServiceCommandStatus::Failed, false, false, "topology changed; retry command"};
            } else if (!validationError.empty()) {
                result = {ServiceCommandStatus::Failed, false, false, validationError};
            } else {
                m_events.append(ServiceEventKind::CommandAccepted, target, command + " accepted");
                // Keep persist+publish atomic for this slice; move file I/O out only with a durable commit model.
                if (persist && !saveServiceTopology(topology, m_config.topologyPath)) {
                    result = withOverrideMetadata(
                        {ServiceCommandStatus::Failed, true, false, "topology save failed"},
                        result);
                    m_events.append(ServiceEventKind::CommandFinished, target, result.message);
                } else {
                    const auto nextRevision = m_topologyRevision + 1;
                    auto nextSnapshot = makeTopologySnapshot(topology, nextRevision);

                    for (const auto& bus : topology.buses) {
                        ensureSharedBusLocked(bus.port, bus.baudRate);
                    }

                    std::vector<bool> oldUsed(m_boards.size(), false);
                    std::vector<TopologyBoardSnapshot> oldTopos;
                    oldTopos.reserve(m_boards.size());
                    for (const auto& b : m_boards) {
                        oldTopos.push_back(b->topology());
                    }

                    std::vector<std::shared_ptr<BoardRuntime>> nextBoards(nextSnapshot.boards.size());

                    // Pass 1: exact (boardId, port, baudRate, slaveId) match — keep live BoardRuntime uninterrupted.
                    for (size_t i = 0; i < nextSnapshot.boards.size(); ++i) {
                        const auto& targetTopo = nextSnapshot.boards[i];
                        for (size_t j = 0; j < m_boards.size(); ++j) {
                            if (oldUsed[j]) {
                                continue;
                            }
                            if (oldTopos[j].boardId == targetTopo.boardId &&
                                oldTopos[j].port == targetTopo.port &&
                                oldTopos[j].baudRate == targetTopo.baudRate &&
                                oldTopos[j].slaveId == targetTopo.slaveId) {
                                oldUsed[j] = true;
                                m_boards[j]->updateChannelAliases(targetTopo.channelNames, targetTopo.busName);
                                nextBoards[i] = m_boards[j];
                                break;
                            }
                        }
                    }

                    // Pass 2: same (port, baudRate, slaveId) endpoint with boardId rename — rename in-place.
                    for (size_t i = 0; i < nextSnapshot.boards.size(); ++i) {
                        if (nextBoards[i]) {
                            continue;
                        }
                        const auto& targetTopo = nextSnapshot.boards[i];
                        for (size_t j = 0; j < m_boards.size(); ++j) {
                            if (oldUsed[j]) {
                                continue;
                            }
                            if (oldTopos[j].port == targetTopo.port &&
                                oldTopos[j].baudRate == targetTopo.baudRate &&
                                oldTopos[j].slaveId == targetTopo.slaveId) {
                                oldUsed[j] = true;
                                m_boards[j]->rename(targetTopo.boardId, targetTopo.channelNames, targetTopo.busName);
                                nextBoards[i] = m_boards[j];
                                break;
                            }
                        }
                    }

                    // Pass 3: stop removed or endpoint-changed boards BEFORE opening newly added boards.
                    for (size_t j = 0; j < m_boards.size(); ++j) {
                        if (!oldUsed[j]) {
                            boardsToStop.push_back(m_boards[j]);
                        }
                    }

                    // Pass 4: construct BoardRuntime only for newly added or endpoint-changed boards.
                    for (size_t i = 0; i < nextSnapshot.boards.size(); ++i) {
                        if (nextBoards[i]) {
                            continue;
                        }
                        const auto& targetTopo = nextSnapshot.boards[i];
                        auto sharedBus = ensureSharedBusLocked(targetTopo.port, targetTopo.baudRate);
                        auto board = std::make_shared<BoardRuntime>(targetTopo,
                                                                    std::move(sharedBus),
                                                                    m_config.pollFailureOfflineThreshold);
                        if (m_started) {
                            attachBoardEventSink(*board);
                            boardsToConnect.push_back(board);
                        }
                        nextBoards[i] = std::move(board);
                    }

                    m_topologyConfig = std::move(topology);
                    m_topologyRevision = nextRevision;
                    m_topology = std::move(nextSnapshot);
                    m_boards = std::move(nextBoards);
                    m_events.append(ServiceEventKind::TopologyLoaded,
                                    m_config.topologyPath,
                                    std::to_string(m_topology.boards.size()) + " board(s)");
                    if (eventKind.has_value()) {
                        m_events.append(*eventKind, target, std::move(eventText));
                    }
                    m_events.append(ServiceEventKind::CommandFinished, target, completedMessage);
                    result = withOverrideMetadata(
                        {ServiceCommandStatus::Completed, true, true, completedMessage},
                        result);
                }
            }
        }
    }

    for (auto& board : boardsToStop) {
        board->stop();
    }
    if (result.completed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        pruneUnusedBusesLocked();
    }
    for (const auto& board : boardsToConnect) {
        if (connectBoardForOrchestration(*board)) {
            board->startPolling(m_config.pollIntervalMs);
        }
    }

    return m_auditor.record(std::move(command), target, result, request, m_events);
}

TopologyConfig ServiceRuntime::topologyConfig() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_topologyConfig;
}

std::vector<SerialPortEntry> ServiceRuntime::listSerialPorts() const {
    const auto osPorts = psb::PsbSerialBus::scanPorts();

    std::vector<BusConfig> configuredBuses;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        configuredBuses = m_topologyConfig.buses;
    }

    std::vector<SerialPortEntry> out;
    std::set<std::string> seen;

    for (const auto& port : osPorts) {
        SerialPortEntry entry;
        entry.port = port;
        for (const auto& bus : configuredBuses) {
            if (bus.port == port) {
                entry.inUse = true;
                entry.busName = bus.name;
                entry.baudRate = bus.baudRate;
                break;
            }
        }
        seen.insert(port);
        out.push_back(std::move(entry));
    }

    for (const auto& bus : configuredBuses) {
        if (bus.port.empty() || seen.find(bus.port) != seen.end()) {
            continue;
        }
        SerialPortEntry entry;
        entry.port = bus.port;
        entry.inUse = true;
        entry.busName = bus.name;
        entry.baudRate = bus.baudRate;
        seen.insert(bus.port);
        out.push_back(std::move(entry));
    }

    return out;
}

std::vector<int> ServiceRuntime::availableBaudRates() {
    return psb::PsbSerialBus::availableBaudRates();
}

SerialScanResult ServiceRuntime::scanSerialPort(const ServiceAccessPolicy& policy,
                                                ServiceRequestContext request,
                                                const std::string& port,
                                                int baudRate,
                                                int startSlaveId,
                                                int endSlaveId) {
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = m_writeGate.authorizeMutatingCommand(policy, request);
    }
    if (!auth.accepted) {
        (void)m_auditor.record("scan-serial-port", port, auth, request, m_events);
        return {false, auth.message, {}};
    }

    if (port.empty()) {
        (void)m_auditor.record("scan-serial-port",
                               port,
                               {ServiceCommandStatus::Failed, false, false, "port required"},
                               request,
                               m_events);
        return {false, "port required", {}};
    }
    if (baudRate <= 0) {
        baudRate = 115200;
    }
    if (startSlaveId > endSlaveId) {
        (void)m_auditor.record("scan-serial-port",
                               port,
                               {ServiceCommandStatus::Failed,
                                false,
                                false,
                                "startSlaveId must be <= endSlaveId"},
                               request,
                               m_events);
        return {false, "startSlaveId must be <= endSlaveId", {}};
    }
    startSlaveId = std::clamp(startSlaveId, 1, 247);
    endSlaveId = std::clamp(endSlaveId, 1, 247);
    if (startSlaveId > endSlaveId) {
        return {false, "startSlaveId must be <= endSlaveId", {}};
    }
    if (endSlaveId - startSlaveId + 1 > 64) {
        endSlaveId = startSlaveId + 63;
    }

    std::shared_ptr<SharedSerialBus> matchingSharedBus;
    bool conflictingActiveBaud = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& [key, shared] : m_buses) {
            (void)key;
            if (!shared || shared->port != port) {
                continue;
            }
            if (shared->baudRate == baudRate) {
                matchingSharedBus = shared;
            } else {
                std::lock_guard<std::mutex> busLock(shared->mutex);
                if (shared->activeSessions > 0) {
                    conflictingActiveBaud = true;
                    break;
                }
            }
        }
    }

    if (conflictingActiveBaud) {
        const std::string msg = "port is active at a different baud rate";
        (void)m_auditor.record("scan-serial-port",
                               port,
                               withOverrideMetadata({ServiceCommandStatus::Failed, true, false, msg}, auth),
                               request,
                               m_events);
        return {false, msg, {}};
    }

    std::vector<psb::DiscoveredBoard> discovered;
    if (matchingSharedBus) {
        {
            std::lock_guard<std::mutex> busLock(matchingSharedBus->mutex);
            if (!matchingSharedBus->bus->isConnected() &&
                !matchingSharedBus->bus->connect(port, baudRate, 500)) {
                const auto err = matchingSharedBus->bus->lastError().empty()
                                     ? "connect failed"
                                     : matchingSharedBus->bus->lastError();
                (void)m_auditor.record(
                    "scan-serial-port",
                    port,
                    withOverrideMetadata({ServiceCommandStatus::Failed, true, false, err}, auth),
                    request,
                    m_events);
                return {false, err, {}};
            }
            ++matchingSharedBus->activeSessions;
        }

        struct ActiveScanGuard {
            std::shared_ptr<SharedSerialBus> shared;
            ~ActiveScanGuard() {
                if (!shared) {
                    return;
                }
                std::lock_guard<std::mutex> busLock(shared->mutex);
                if (shared->activeSessions > 0) {
                    --shared->activeSessions;
                }
                if (shared->activeSessions == 0 && shared->bus) {
                    shared->bus->disconnect();
                }
            }
        } guard{matchingSharedBus};

        discovered = psb::scanBus(matchingSharedBus->bus,
                                  startSlaveId,
                                  endSlaveId,
                                  {},
                                  &matchingSharedBus->mutex);
    } else {
        auto tempBus = std::make_shared<psb::PsbSerialBus>();
        if (!tempBus->connect(port, baudRate, 500)) {
            const auto err =
                tempBus->lastError().empty() ? "connect failed" : tempBus->lastError();
            (void)m_auditor.record(
                "scan-serial-port",
                port,
                withOverrideMetadata({ServiceCommandStatus::Failed, true, false, err}, auth),
                request,
                m_events);
            return {false, err, {}};
        }
        discovered = psb::scanBus(tempBus, startSlaveId, endSlaveId);
        tempBus->disconnect();
    }

    (void)m_auditor.record(
        "scan-serial-port",
        port,
        withOverrideMetadata(
            {ServiceCommandStatus::Completed,
             true,
             true,
             std::to_string(discovered.size()) + " board(s) discovered"},
            auth),
        request,
        m_events);
    return {true, "", std::move(discovered)};
}

std::shared_ptr<SharedSerialBus> ServiceRuntime::sharedBusForEndpoint(const std::string& port,
                                                                      int baudRate) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_buses.find(makeSerialBusKey(port, baudRate));
    if (it == m_buses.end()) {
        return nullptr;
    }
    return it->second;
}

ServiceSnapshot ServiceRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);

    ServiceSnapshot out;
    out.startedAt = m_startedAt;
    out.serviceInstanceId = m_config.instanceId;
    out.configPath = m_config.configPath;
    out.topologyPath = m_config.topologyPath;
    out.topologyRevision = m_topologyRevision;
    out.eventSequence = m_events.latestSequence();
    out.oldestEventSequence = m_events.oldestSequence();
    out.eventRingCapacity = m_events.capacity();
    out.topology = m_topology;
    for (const auto& board : m_boards) {
        out.boards.push_back(board->snapshot());
    }
    return out;
}

EventRing& ServiceRuntime::events() {
    return m_events;
}

const EventRing& ServiceRuntime::events() const {
    return m_events;
}

} // namespace psb::svc
