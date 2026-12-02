#include "service_runtime.h"

#include "service_commands.h"
#include "service_topology.h"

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
    runtime->m_topology = makeTopologySnapshot(runtime->m_topologyConfig, runtime->m_topologyRevision);
    runtime->m_boards = createBoardRuntimes(runtime->m_topology,
                                            runtime->m_config.pollFailureOfflineThreshold);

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
    std::vector<std::shared_ptr<BoardRuntime>> previousBoards;
    std::vector<std::shared_ptr<BoardRuntime>> replacementBoards;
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
                    auto nextBoards = createBoardRuntimes(nextSnapshot,
                                                          m_config.pollFailureOfflineThreshold);

                    previousBoards = std::move(m_boards);
                    m_topologyConfig = std::move(topology);
                    m_topologyRevision = nextRevision;
                    m_topology = std::move(nextSnapshot);
                    m_boards = std::move(nextBoards);
                    if (m_started) {
                        for (auto& board : m_boards) {
                            attachBoardEventSink(*board);
                            replacementBoards.push_back(board);
                        }
                    }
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

    for (auto& board : previousBoards) {
        board->stop();
    }
    for (const auto& board : replacementBoards) {
        if (connectBoardForOrchestration(*board)) {
            board->startPolling(m_config.pollIntervalMs);
        }
    }

    return m_auditor.record(std::move(command), target, result, request, m_events);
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
