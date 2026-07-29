#include "service_runtime.h"

#include "psb_serial_bus.h"
#include "topology_config.h"
#include "topology_rules.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>

namespace psb::svc {

namespace {

using namespace std::chrono_literals;

constexpr auto kDefaultWriteLeaseTtl = 30s;

struct SharedBus {
    std::shared_ptr<psb::PsbSerialBus> bus;
    std::shared_ptr<std::mutex> mutex;
};

std::vector<std::shared_ptr<BoardRuntime>> makeBoardRuntimes(const TopologySnapshot& topology,
                                                             int pollTimeoutMs,
                                                             int pollFailureOfflineThreshold) {
    std::map<std::string, SharedBus> buses;
    std::vector<std::shared_ptr<BoardRuntime>> boards;

    for (const auto& board : topology.boards) {
        const auto key = board.port + "@" + std::to_string(board.baudRate);
        auto& shared = buses[key];
        if (!shared.bus) {
            shared.bus = std::make_shared<psb::PsbSerialBus>();
            shared.mutex = std::make_shared<std::mutex>();
        }
        boards.push_back(std::make_shared<BoardRuntime>(board,
                                                        shared.bus,
                                                        shared.mutex,
                                                        pollTimeoutMs,
                                                        pollFailureOfflineThreshold));
    }

    return boards;
}

std::string validateTopologyForService(TopologyConfig& topology) {
    std::set<std::string> busPorts;
    std::set<std::string> boardNicknames;
    std::set<std::string> boardChannels;

    for (auto& bus : topology.buses) {
        if (bus.port.empty()) {
            return "port required";
        }
        if (!busPorts.insert(bus.port).second) {
            return "port already in use by bus";
        }

        std::set<int> slaveIds;
        for (const auto& board : bus.boards) {
            if (board.nickname.empty()) {
                return "nickname required";
            }
            if (!boardNicknames.insert(board.nickname).second) {
                return "nickname \"" + board.nickname + "\" already in use";
            }
            if (board.slaveId < 0 || board.slaveId > 247) {
                return "slave ID must be 0-247";
            }
            if (!slaveIds.insert(board.slaveId).second) {
                return "slave ID " + std::to_string(board.slaveId) + " already used on this bus";
            }
        }
    }

    std::set<std::string> groupNames;
    for (auto& group : topology.groups) {
        if (group.name.empty()) {
            return "group name required";
        }
        if (!groupNames.insert(group.name).second) {
            return "group name \"" + group.name + "\" already in use";
        }

        std::set<std::string> groupAliases;
        for (auto& channel : group.channels) {
            if (channel.boardNickname.empty()) {
                return "board required";
            }
            if (boardNicknames.find(channel.boardNickname) == boardNicknames.end()) {
                return "board \"" + channel.boardNickname + "\" not found";
            }
            if (channel.channelIndex < 0) {
                return "invalid channel index";
            }
            if (channel.alias.empty()) {
                channel.alias = psb::defaultChannelAlias(channel.channelIndex);
            }
            if (!groupAliases.insert(channel.alias).second) {
                return "alias \"" + channel.alias + "\" already in use in group " + group.name;
            }
            const auto boardChannel = channel.boardNickname + "/" + std::to_string(channel.channelIndex);
            if (!boardChannels.insert(boardChannel).second) {
                return psb::boardChannelId(channel.boardNickname, channel.channelIndex) +
                       " already assigned to another group";
            }
        }
    }

    return "";
}

bool isGatewayWrite(const ServiceRequestContext& request) {
    return request.location == ServiceClientLocation::Remote &&
           request.operation == ServiceOperationKind::MutatingCommand &&
           request.clientKind == "gateway";
}

OperatorLeaseIdentity leaseIdentityFrom(const ServiceRequestContext& request) {
    OperatorLeaseIdentity identity;
    identity.operatorId = request.operatorId;
    identity.displayName = request.operatorDisplayName;
    identity.credentialType = request.credentialType;
    return identity;
}

bool hasRole(const ServiceRequestContext& request, const std::string& role) {
    return std::find(request.roles.begin(), request.roles.end(), role) != request.roles.end();
}

bool shouldCaptureLocalOverride(const ServiceRequestContext& request, const WriteLeaseState& lease) {
    return request.location == ServiceClientLocation::Local &&
           request.operation == ServiceOperationKind::MutatingCommand &&
           lease.held;
}

std::string adminOverrideText(const WriteLeaseState& previousLease,
                              const ServiceRequestContext& request,
                              const std::string& action) {
    return "admin_lease_override lease=" + previousLease.leaseId +
           " previous_owner=" + previousLease.ownerId +
           " admin=" + request.operatorId +
           " action=" + action;
}

ServiceCommandResult withOverrideMetadata(ServiceCommandResult result,
                                          const ServiceCommandResult& acceptedResult) {
    result.overrideMetadata = acceptedResult.overrideMetadata;
    return result;
}

} // namespace

ServiceRuntime::ServiceRuntime(ServiceConfig config)
    : m_config(std::move(config)),
      m_startedAt(std::chrono::system_clock::now()),
      m_events(m_config.eventRingCapacity) {}

ServiceRuntime::~ServiceRuntime() {
    stop();
}

void ServiceRuntime::setCommandAuditSink(ServiceCommandAuditSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_commandAuditSink = std::move(sink);
}

std::optional<std::unique_ptr<ServiceRuntime>> ServiceRuntime::create(const ServiceConfig& config) {
    auto runtime = std::unique_ptr<ServiceRuntime>(new ServiceRuntime(config));
    TopologyConfig topology;

    if (std::filesystem::exists(config.topologyPath)) {
        auto loaded = TopologyConfig::load(config.topologyPath);
        if (!loaded.has_value()) {
            return std::nullopt;
        }
        topology = *loaded;
    }

    runtime->m_topologyConfig = topology;
    runtime->m_topology = makeTopologySnapshot(topology, runtime->m_topologyRevision);
    runtime->m_boards = makeBoardRuntimes(runtime->m_topology,
                                          runtime->m_config.pollTimeoutMs,
                                          runtime->m_config.pollFailureOfflineThreshold);

    runtime->m_events.append(ServiceEventKind::ServiceStarted, "psb-svc", "service started");
    runtime->m_events.append(ServiceEventKind::TopologyLoaded,
                             config.topologyPath,
                             std::to_string(runtime->m_topology.boards.size()) + " board(s)");
    return runtime;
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
        board->setEventSink([this](ServiceEventKind kind, const std::string& source, const std::string& text) {
            m_events.append(kind, source, text);
        });

        const auto id = board->boardId();
        m_events.append(ServiceEventKind::BoardConnecting, id, "connecting");
        if (board->connect(m_config.connectTimeoutMs)) {
            m_events.append(ServiceEventKind::BoardOnline, id, "online");
            onlineBoards.push_back(board);
        } else {
            auto snap = board->snapshot();
            m_events.append(ServiceEventKind::BoardOffline, id, snap.lastError);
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
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.acquire(leaseIdentityFrom(request),
                                participantId,
                                std::chrono::system_clock::now(),
                                kDefaultWriteLeaseTtl);
}

WriteLeaseDecision ServiceRuntime::renewWriteLease(const ServiceRequestContext& request,
                                                   const std::string& participantId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.renew(leaseIdentityFrom(request),
                              participantId,
                              request.expectedLeaseId,
                              std::chrono::system_clock::now(),
                              kDefaultWriteLeaseTtl);
}

WriteLeaseDecision ServiceRuntime::releaseWriteLease(const ServiceRequestContext& request) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.release(leaseIdentityFrom(request), std::chrono::system_clock::now());
}

WriteLeaseDecision ServiceRuntime::closeWriteLeaseParticipant(const ServiceRequestContext& request,
                                                              const std::string& participantId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.closeParticipant(leaseIdentityFrom(request),
                                         participantId,
                                         std::chrono::system_clock::now());
}

WriteLeaseDecision ServiceRuntime::forceReleaseWriteLease(const ServiceRequestContext& request,
                                                          const std::string& reason) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::system_clock::now();
    if (!hasRole(request, "admin")) {
        return {false, "admin role required", m_writeLease.status(now)};
    }
    const auto previousLease = m_writeLease.status(now);
    auto decision = m_writeLease.forceRelease(leaseIdentityFrom(request), now, reason);
    if (decision.allowed && previousLease.held) {
        m_events.append(ServiceEventKind::MessageRecord,
                        "write-lease",
                        adminOverrideText(previousLease, request, "force-release"));
    }
    return decision;
}

WriteLeaseDecision ServiceRuntime::forceAcquireWriteLease(const ServiceRequestContext& request,
                                                          const std::string& reason) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::system_clock::now();
    if (!hasRole(request, "admin")) {
        return {false, "admin role required", m_writeLease.status(now)};
    }
    const auto previousLease = m_writeLease.status(now);
    auto decision = m_writeLease.forceAcquire(leaseIdentityFrom(request),
                                              now,
                                              kDefaultWriteLeaseTtl,
                                              reason);
    if (decision.allowed && previousLease.held) {
        m_events.append(ServiceEventKind::MessageRecord,
                        "write-lease",
                        adminOverrideText(previousLease, request, "force-acquire"));
    }
    return decision;
}

WriteLeaseState ServiceRuntime::writeLeaseStatus() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.status(std::chrono::system_clock::now());
}

std::shared_ptr<BoardRuntime> ServiceRuntime::findBoardLocked(const std::string& boardId) const {
    for (const auto& board : m_boards) {
        if (board->boardId() == boardId) {
            return board;
        }
    }
    return nullptr;
}

ServiceCommandResult ServiceRuntime::authorizeCommand(const ServiceAccessPolicy& policy,
                                                      ServiceRequestContext request) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return authorizeCommandLocked(policy, std::move(request));
}

ServiceCommandResult ServiceRuntime::authorizeCommandLocked(const ServiceAccessPolicy& policy,
                                                            ServiceRequestContext request) {
    request.operation = ServiceOperationKind::MutatingCommand;
    const auto decision = authorizeServiceOperation(policy, request);
    if (!decision.allowed) {
        return {ServiceCommandStatus::Rejected, false, false, decision.reason};
    }
    if (isGatewayWrite(request)) {
        const auto leaseDecision = m_writeLease.checkGatewayWrite(leaseIdentityFrom(request),
                                                                  request.expectedLeaseId,
                                                                  std::chrono::system_clock::now());
        if (!leaseDecision.allowed) {
            return {ServiceCommandStatus::Rejected, false, false, leaseDecision.reason};
        }
    }
    ServiceCommandResult result{ServiceCommandStatus::Completed, true, false, ""};
    const auto lease = m_writeLease.status(std::chrono::system_clock::now());
    if (shouldCaptureLocalOverride(request, lease)) {
        result.overrideMetadata.leaseId = lease.leaseId;
        result.overrideMetadata.previousLeaseOwnerId = lease.ownerId;
        result.overrideMetadata.overrideKind = "local_override";
    }
    return result;
}

ServiceCommandResult ServiceRuntime::acceptCommandLocked(const ServiceAccessPolicy& policy,
                                                         ServiceRequestContext request,
                                                         const std::string& target,
                                                         std::string acceptedMessage) {
    auto auth = authorizeCommandLocked(policy, std::move(request));
    if (!auth.accepted) {
        return auth;
    }
    m_events.append(ServiceEventKind::CommandAccepted, target, std::move(acceptedMessage));
    return auth;
}

ServiceCommandResult ServiceRuntime::connectBoardChecked(BoardRuntime& board,
                                                         const std::string& boardId,
                                                         std::string completedMessage,
                                                         bool serviceStarted) {
    m_events.append(ServiceEventKind::BoardConnecting, boardId, "connecting");
    if (board.connect(m_config.connectTimeoutMs)) {
        m_events.append(ServiceEventKind::BoardOnline, boardId, "online");
        if (serviceStarted) {
            board.startPolling(m_config.pollIntervalMs);
        }
        m_events.append(ServiceEventKind::CommandFinished, boardId, completedMessage);
        return {ServiceCommandStatus::Completed, true, true, completedMessage};
    }

    const auto snap = board.snapshot();
    const auto message = snap.lastError.empty() ? "connect failed" : snap.lastError;
    m_events.append(ServiceEventKind::BoardOffline, boardId, message);
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return {ServiceCommandStatus::Failed, true, false, message};
}

ServiceCommandResult ServiceRuntime::findAuthorizedBoard(const ServiceAccessPolicy& policy,
                                                         ServiceRequestContext request,
                                                         const std::string& boardId,
                                                         std::string acceptedMessage,
                                                         std::shared_ptr<BoardRuntime>& target) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return acceptBoardCommandLocked(policy, std::move(request), boardId, std::move(acceptedMessage), target);
}

ServiceCommandResult ServiceRuntime::acceptBoardCommandLocked(const ServiceAccessPolicy& policy,
                                                              ServiceRequestContext request,
                                                              const std::string& boardId,
                                                              std::string acceptedMessage,
                                                              std::shared_ptr<BoardRuntime>& target) {
    const auto auth = authorizeCommandLocked(policy, request);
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

ServiceCommandResult ServiceRuntime::recordCommandAudit(std::string command,
                                                        const std::string& boardId,
                                                        ServiceCommandResult result) {
    ServiceRequestContext request;
    return recordCommandAudit(std::move(command), boardId, std::move(result), request);
}

ServiceCommandResult ServiceRuntime::recordCommandAudit(std::string command,
                                                        const std::string& boardId,
                                                        ServiceCommandResult result,
                                                        const ServiceRequestContext& request) {
    ServiceCommandAuditSink sink;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        sink = m_commandAuditSink;
    }

    const bool isLocalOverride = result.accepted && !result.overrideMetadata.overrideKind.empty();
    const auto auditCommand = command;
    if (isLocalOverride) {
        m_events.append(ServiceEventKind::MessageRecord,
                        boardId,
                        result.overrideMetadata.overrideKind + " lease=" +
                            result.overrideMetadata.leaseId + " owner=" +
                            result.overrideMetadata.previousLeaseOwnerId + " command=" +
                            auditCommand);
    }

    if (sink) {
        ServiceCommandAuditRecord record;
        record.timestamp = std::chrono::system_clock::now();
        record.command = std::move(command);
        record.boardId = boardId;
        record.clientIdentity = request.clientIdentity;
        record.status = result.status;
        record.accepted = result.accepted;
        record.completed = result.completed;
        record.message = result.message;
        record.leaseId = request.expectedLeaseId;
        if (isLocalOverride) {
            record.leaseId = result.overrideMetadata.leaseId;
            record.overrideKind = result.overrideMetadata.overrideKind;
            record.previousLeaseOwnerId = result.overrideMetadata.previousLeaseOwnerId;
        }
        sink(record);
    }
    return result;
}

ServiceCommandResult ServiceRuntime::connectBoard(const ServiceAccessPolicy& policy,
                                                  ServiceRequestContext request,
                                                  const std::string& boardId) {
    std::shared_ptr<BoardRuntime> target;
    bool serviceStarted = false;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = acceptBoardCommandLocked(policy, request, boardId, "connect accepted", target);
        if (auth.accepted && target) {
            serviceStarted = m_started;
        }
    }

    if (!auth.accepted) {
        return recordCommandAudit("connect", boardId, auth, request);
    }

    if (!target) {
        return recordCommandAudit("connect", boardId,
                                  {ServiceCommandStatus::NotFound, false, false, "board not found"},
                                  request);
    }

    return recordCommandAudit("connect",
                              boardId,
                              withOverrideMetadata(connectBoardChecked(*target,
                                                                       boardId,
                                                                       "board connected",
                                                                       serviceStarted),
                                                   auth),
                              request);
}

ServiceCommandResult ServiceRuntime::reconnectBoard(const ServiceAccessPolicy& policy,
                                                    ServiceRequestContext request,
                                                    const std::string& boardId) {
    std::shared_ptr<BoardRuntime> target;
    bool serviceStarted = false;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = acceptBoardCommandLocked(policy, request, boardId, "reconnect accepted", target);
        if (auth.accepted && target) {
            serviceStarted = m_started;
        }
    }

    if (!auth.accepted) {
        return recordCommandAudit("reconnect", boardId, auth, request);
    }

    if (!target) {
        return recordCommandAudit("reconnect", boardId,
                                  {ServiceCommandStatus::NotFound, false, false, "board not found"},
                                  request);
    }

    target->stop();
    return recordCommandAudit("reconnect",
                              boardId,
                              withOverrideMetadata(connectBoardChecked(*target,
                                                                       boardId,
                                                                       "board reconnected",
                                                                       serviceStarted),
                                                   auth),
                              request);
}

ServiceCommandResult ServiceRuntime::disconnectBoard(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId) {
    std::shared_ptr<BoardRuntime> target;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = acceptBoardCommandLocked(policy, request, boardId, "disconnect accepted", target);
    }

    if (!auth.accepted) {
        return recordCommandAudit("disconnect", boardId, auth, request);
    }

    if (!target) {
        return recordCommandAudit("disconnect",
                                  boardId,
                                  {ServiceCommandStatus::NotFound, false, false, "board not found"},
                                  request);
    }

    target->stop();
    m_events.append(ServiceEventKind::CommandFinished, boardId, "board disconnected");
    return recordCommandAudit("disconnect",
                              boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    "board disconnected"},
                                                   auth),
                              request);
}

ServiceCommandResult ServiceRuntime::setOperatingMode(const ServiceAccessPolicy& policy,
                                                      ServiceRequestContext request,
                                                      const std::string& boardId,
                                                      psb::OpMode mode) {
    std::shared_ptr<BoardRuntime> target;
    ServiceCommandResult found;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        found = authorizeCommandLocked(policy, request);
        if (found.accepted) {
            target = findBoardLocked(boardId);
            if (target && mode != psb::OpMode::Calibration) {
                m_events.append(ServiceEventKind::CommandAccepted, boardId, "set operating mode accepted");
            }
        }
    }

    if (!found.accepted || !target) {
        if (!found.accepted) {
            return recordCommandAudit("set-operating-mode", boardId, found, request);
        }
        return recordCommandAudit("set-operating-mode",
                                  boardId,
                                  {ServiceCommandStatus::NotFound, false, false, "board not found"},
                                  request);
    }

    if (mode == psb::OpMode::Calibration) {
        return recordCommandAudit("set-operating-mode",
                                  boardId,
                                  {ServiceCommandStatus::Rejected,
                                   false,
                                   false,
                                   "calibration is outside psb-svc"},
                                  request);
    }

    std::string error;
    if (!target->setOperatingMode(mode, error)) {
        const auto message = error.empty() ? "set operating mode failed" : error;
        m_events.append(ServiceEventKind::CommandFinished, boardId, message);
        return recordCommandAudit("set-operating-mode", boardId,
                                  withOverrideMetadata({ServiceCommandStatus::Failed,
                                                        true,
                                                        false,
                                                        message},
                                                       found),
                                  request);
    }

    const std::string message = std::string("operating mode set to ") + psb::opModeName(mode);
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return recordCommandAudit("set-operating-mode", boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    message},
                                                   found),
                              request);
}

ServiceCommandResult ServiceRuntime::setConfiguredTargetVoltage(const ServiceAccessPolicy& policy,
                                                                ServiceRequestContext request,
                                                                const std::string& boardId,
                                                                int channelIndex,
                                                                int16_t raw) {
    std::shared_ptr<BoardRuntime> target;
    const auto found = findAuthorizedBoard(policy, request, boardId, "set channel target accepted", target);
    if (!found.accepted || !target) {
        return recordCommandAudit("set-channel-target", boardId, found, request);
    }

    std::string error;
    if (!target->setConfiguredTargetVoltage(channelIndex, raw, error)) {
        const auto message = error.empty() ? "set channel target failed" : error;
        m_events.append(ServiceEventKind::CommandFinished, boardId, message);
        return recordCommandAudit("set-channel-target", boardId,
                                  withOverrideMetadata({ServiceCommandStatus::Failed,
                                                        true,
                                                        false,
                                                        message},
                                                       found),
                                  request);
    }

    const std::string message = "channel target set";
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return recordCommandAudit("set-channel-target", boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    message},
                                                   found),
                              request);
}

ServiceCommandResult ServiceRuntime::sendOutputAction(const ServiceAccessPolicy& policy,
                                                      ServiceRequestContext request,
                                                      const std::string& boardId,
                                                      int channelIndex,
                                                      psb::OutputAction action) {
    std::shared_ptr<BoardRuntime> target;
    const auto found = findAuthorizedBoard(policy, request, boardId, "send output action accepted", target);
    if (!found.accepted || !target) {
        return recordCommandAudit("send-output-action", boardId, found, request);
    }

    std::string error;
    if (!target->sendOutputAction(channelIndex, action, error)) {
        const auto message = error.empty() ? "send output action failed" : error;
        m_events.append(ServiceEventKind::CommandFinished, boardId, message);
        return recordCommandAudit("send-output-action", boardId,
                                  withOverrideMetadata({ServiceCommandStatus::Failed,
                                                        true,
                                                        false,
                                                        message},
                                                       found),
                                  request);
    }

    const std::string message = std::string("output action sent: ") + psb::outputActionName(action);
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return recordCommandAudit("send-output-action", boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    message},
                                                   found),
                              request);
}

ServiceCommandResult ServiceRuntime::sendChannelFaultCommand(const ServiceAccessPolicy& policy,
                                                             ServiceRequestContext request,
                                                             const std::string& boardId,
                                                             int channelIndex,
                                                             psb::ChannelFaultCommand command) {
    std::shared_ptr<BoardRuntime> target;
    const auto found = findAuthorizedBoard(policy,
                                           request,
                                           boardId,
                                           "send channel fault command accepted",
                                           target);
    if (!found.accepted || !target) {
        return recordCommandAudit("send-channel-fault-command", boardId, found, request);
    }

    std::string error;
    if (!target->sendChannelFaultCommand(channelIndex, command, error)) {
        const auto message = error.empty() ? "send fault command failed" : error;
        m_events.append(ServiceEventKind::CommandFinished, boardId, message);
        return recordCommandAudit("send-channel-fault-command", boardId,
                                  withOverrideMetadata({ServiceCommandStatus::Failed,
                                                        true,
                                                        false,
                                                        message},
                                                       found),
                                  request);
    }

    const std::string message = std::string("channel fault command sent: ") + psb::faultCommandName(command);
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return recordCommandAudit("send-channel-fault-command", boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    message},
                                                   found),
                              request);
}

ServiceCommandResult ServiceRuntime::sendParamAction(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId,
                                                     std::optional<int> channelIndex,
                                                     psb::ParamAction action) {
    std::shared_ptr<BoardRuntime> target;
    const auto found = findAuthorizedBoard(policy, request, boardId, "send param action accepted", target);
    if (!found.accepted || !target) {
        return recordCommandAudit("send-param-action", boardId, found, request);
    }

    std::string error;
    if (!target->sendParamAction(channelIndex, action, error)) {
        const auto message = error.empty() ? "send param action failed" : error;
        m_events.append(ServiceEventKind::CommandFinished, boardId, message);
        return recordCommandAudit("send-param-action", boardId,
                                  withOverrideMetadata({ServiceCommandStatus::Failed,
                                                        true,
                                                        false,
                                                        message},
                                                       found),
                                  request);
    }

    const std::string message = std::string("param action sent: ") + psb::paramActionName(action);
    m_events.append(ServiceEventKind::CommandFinished, boardId, message);
    return recordCommandAudit("send-param-action", boardId,
                              withOverrideMetadata({ServiceCommandStatus::Completed,
                                                    true,
                                                    true,
                                                    message},
                                                   found),
                              request);
}

ServiceCommandResult ServiceRuntime::replaceTopology(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     TopologyConfig topology,
                                                     bool persist) {
    const std::string commandTarget = "topology";
    return applyTopologyChange("replace-topology",
                               commandTarget,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               std::nullopt,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::renameBoard(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& previousBoardId,
                                                 const std::string& nextBoardId,
                                                 bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("rename-board", previousBoardId, auth, request);
    }

    const auto error = psb::renameBoard(topology, previousBoardId, nextBoardId);
    if (!error.empty()) {
        return recordCommandAudit("rename-board",
                                  previousBoardId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("rename-board",
                               nextBoardId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               ServiceEventKind::BoardRenamed,
                               previousBoardId + " -> " + nextBoardId);
}

ServiceCommandResult ServiceRuntime::renameGroup(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& previousGroupId,
                                                 const std::string& nextGroupId,
                                                 bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int groupIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("rename-group", previousGroupId, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name == previousGroupId) {
            groupIdx = i;
            break;
        }
    }

    const auto error = psb::renameGroup(topology, groupIdx, nextGroupId);
    if (!error.empty()) {
        return recordCommandAudit("rename-group",
                                  previousGroupId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("rename-group",
                               nextGroupId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               ServiceEventKind::GroupRenamed,
                               previousGroupId + " -> " + nextGroupId);
}

ServiceCommandResult ServiceRuntime::renameGroupChannel(const ServiceAccessPolicy& policy,
                                                        ServiceRequestContext request,
                                                        const std::string& groupId,
                                                        const std::string& previousAlias,
                                                        const std::string& nextAlias,
                                                        bool persist) {
    const auto commandTarget = groupId + "/" + previousAlias;
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int groupIdx = -1;
    int channelIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("rename-group-channel", commandTarget, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name != groupId) {
            continue;
        }
        groupIdx = i;
        for (int j = 0; j < static_cast<int>(topology.groups[i].channels.size()); ++j) {
            const auto& channel = topology.groups[i].channels[j];
            const auto alias = channel.alias.empty() ? psb::defaultChannelAlias(channel.channelIndex) : channel.alias;
            if (alias == previousAlias) {
                channelIdx = j;
                break;
            }
        }
        break;
    }

    const auto error = psb::renameGroupChannelAlias(topology, groupIdx, channelIdx, nextAlias);
    if (!error.empty()) {
        return recordCommandAudit("rename-group-channel",
                                  commandTarget,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("rename-group-channel",
                               groupId + "/" + nextAlias,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               ServiceEventKind::GroupChannelRenamed,
                               groupId + "/" + previousAlias + " -> " + groupId + "/" + nextAlias);
}

ServiceCommandResult ServiceRuntime::addGroup(const ServiceAccessPolicy& policy,
                                              ServiceRequestContext request,
                                              const std::string& groupId,
                                              bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("add-group", groupId, auth, request);
    }

    const auto error = psb::addGroup(topology, groupId);
    if (!error.empty()) {
        return recordCommandAudit("add-group",
                                  groupId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("add-group",
                               groupId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::addGroupChannel(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& groupId,
                                                     const std::string& boardId,
                                                     int channelIndex,
                                                     const std::string& alias,
                                                     bool persist) {
    const auto commandTarget = groupId + "/" + (alias.empty() ? psb::defaultChannelAlias(channelIndex) : alias);
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int groupIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("add-group-channel", commandTarget, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name == groupId) {
            groupIdx = i;
            break;
        }
    }

    const auto error = psb::addChannelToGroup(topology, groupIdx, boardId, channelIndex, alias);
    if (!error.empty()) {
        return recordCommandAudit("add-group-channel",
                                  commandTarget,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("add-group-channel",
                               commandTarget,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::removeBoard(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& boardId,
                                                 bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int busIdx = -1;
    int boardIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("remove-board", boardId, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.buses.size()); ++i) {
        for (int j = 0; j < static_cast<int>(topology.buses[i].boards.size()); ++j) {
            if (topology.buses[i].boards[j].nickname == boardId) {
                busIdx = i;
                boardIdx = j;
                break;
            }
        }
        if (boardIdx >= 0) {
            break;
        }
    }

    const auto error = psb::removeBoard(topology, busIdx, boardIdx);
    if (!error.empty()) {
        return recordCommandAudit("remove-board",
                                  boardId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    for (auto& group : topology.groups) {
        group.channels.erase(std::remove_if(group.channels.begin(),
                                            group.channels.end(),
                                            [&](const GroupChannelRef& ref) {
                                                return ref.boardNickname == boardId;
                                            }),
                             group.channels.end());
    }

    return applyTopologyChange("remove-board",
                               boardId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::addBoard(const ServiceAccessPolicy& policy,
                                              ServiceRequestContext request,
                                              const std::string& busName,
                                              const std::string& port,
                                              int baudRate,
                                              int slaveId,
                                              const std::string& boardId,
                                              bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int busIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("add-board", boardId, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.buses.size()); ++i) {
        if (topology.buses[i].port == port) {
            busIdx = i;
            break;
        }
    }

    if (busIdx < 0) {
        const auto error = psb::addBus(topology, busName, port, baudRate);
        if (!error.empty()) {
            return recordCommandAudit("add-board",
                                      boardId,
                                      {ServiceCommandStatus::Failed, false, false, error},
                                      request);
        }
        busIdx = static_cast<int>(topology.buses.size()) - 1;
    } else if (topology.buses[busIdx].baudRate != baudRate) {
        return recordCommandAudit("add-board",
                                  boardId,
                                  {ServiceCommandStatus::Failed,
                                   false,
                                   false,
                                   "port already exists with a different baud rate"},
                                  request);
    }

    const auto error = psb::addBoard(topology, busIdx, boardId, slaveId);
    if (!error.empty()) {
        return recordCommandAudit("add-board",
                                  boardId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("add-board",
                               boardId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::removeGroup(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& groupId,
                                                 bool persist) {
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int groupIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("remove-group", groupId, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name == groupId) {
            groupIdx = i;
            break;
        }
    }

    const auto error = psb::removeGroup(topology, groupIdx);
    if (!error.empty()) {
        return recordCommandAudit("remove-group",
                                  groupId,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("remove-group",
                               groupId,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
}

ServiceCommandResult ServiceRuntime::removeGroupChannel(const ServiceAccessPolicy& policy,
                                                        ServiceRequestContext request,
                                                        const std::string& groupId,
                                                        const std::string& alias,
                                                        bool persist) {
    const auto commandTarget = groupId + "/" + alias;
    TopologyConfig topology;
    uint64_t baseRevision = 0;
    ServiceCommandResult auth;
    int groupIdx = -1;
    int channelIdx = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auth = authorizeCommandLocked(policy, request);
        if (auth.accepted) {
            topology = m_topologyConfig;
            baseRevision = m_topologyRevision;
        }
    }
    if (!auth.accepted) {
        return recordCommandAudit("remove-group-channel", commandTarget, auth, request);
    }
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name != groupId) {
            continue;
        }
        groupIdx = i;
        for (int j = 0; j < static_cast<int>(topology.groups[i].channels.size()); ++j) {
            const auto& channel = topology.groups[i].channels[j];
            const auto currentAlias =
                channel.alias.empty() ? psb::defaultChannelAlias(channel.channelIndex) : channel.alias;
            if (currentAlias == alias) {
                channelIdx = j;
                break;
            }
        }
        break;
    }

    const auto error = psb::removeChannelFromGroup(topology, groupIdx, channelIdx);
    if (!error.empty()) {
        return recordCommandAudit("remove-group-channel",
                                  commandTarget,
                                  {ServiceCommandStatus::Failed, false, false, error},
                                  request);
    }

    return applyTopologyChange("remove-group-channel",
                               commandTarget,
                               policy,
                               std::move(topology),
                               persist,
                               request,
                               baseRevision,
                               std::nullopt,
                               "");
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
        return recordCommandAudit("save-topology", commandTarget, auth, request);
    }

    if (!topology.save(m_config.topologyPath)) {
        const auto result = withOverrideMetadata({ServiceCommandStatus::Failed,
                                                  true,
                                                  false,
                                                  "topology save failed"},
                                                 auth);
        m_events.append(ServiceEventKind::CommandFinished, commandTarget, result.message);
        return recordCommandAudit("save-topology", commandTarget, result, request);
    }

    const auto result = withOverrideMetadata({ServiceCommandStatus::Completed,
                                              true,
                                              true,
                                              "topology saved"},
                                             auth);
    m_events.append(ServiceEventKind::CommandFinished, commandTarget, result.message);
    return recordCommandAudit("save-topology", commandTarget, result, request);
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
    const std::string completedMessage = command == "replace-topology" ? "topology replaced" : "topology updated";
    std::vector<std::shared_ptr<BoardRuntime>> previousBoards;
    std::vector<std::shared_ptr<BoardRuntime>> replacementBoards;
    bool serviceStarted = false;
    ServiceCommandResult result;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        result = authorizeCommandLocked(policy, request);
        if (result.accepted) {
            const auto validationError = validateTopologyForService(topology);
            if (baseRevision.has_value() && *baseRevision != m_topologyRevision) {
                result = {ServiceCommandStatus::Failed, false, false, "topology changed; retry command"};
            } else if (!validationError.empty()) {
                result = {ServiceCommandStatus::Failed, false, false, validationError};
            } else {
                m_events.append(ServiceEventKind::CommandAccepted, target, command + " accepted");
                // Keep persist+publish atomic for this slice; move file I/O out only with a durable commit model.
                if (persist && !topology.save(m_config.topologyPath)) {
                    result = withOverrideMetadata({ServiceCommandStatus::Failed,
                                                   true,
                                                   false,
                                                   "topology save failed"},
                                                  result);
                    m_events.append(ServiceEventKind::CommandFinished, target, result.message);
                } else {
                    const auto nextRevision = m_topologyRevision + 1;
                    auto nextSnapshot = makeTopologySnapshot(topology, nextRevision);
                    auto nextBoards = makeBoardRuntimes(nextSnapshot,
                                                        m_config.pollTimeoutMs,
                                                        m_config.pollFailureOfflineThreshold);

                    serviceStarted = m_started;
                    previousBoards = std::move(m_boards);
                    m_topologyConfig = std::move(topology);
                    m_topologyRevision = nextRevision;
                    m_topology = std::move(nextSnapshot);
                    m_boards = std::move(nextBoards);
                    if (serviceStarted) {
                        for (auto& board : m_boards) {
                            board->setEventSink([this](ServiceEventKind kind,
                                                       const std::string& source,
                                                       const std::string& text) {
                                m_events.append(kind, source, text);
                            });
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
                    result = withOverrideMetadata({ServiceCommandStatus::Completed,
                                                   true,
                                                   true,
                                                   completedMessage},
                                                  result);
                }
            }
        }
    }

    for (auto& board : previousBoards) {
        board->stop();
    }
    for (const auto& board : replacementBoards) {
        const auto id = board->boardId();
        m_events.append(ServiceEventKind::BoardConnecting, id, "connecting");
        if (board->connect(m_config.connectTimeoutMs)) {
            m_events.append(ServiceEventKind::BoardOnline, id, "online");
            board->startPolling(m_config.pollIntervalMs);
        } else {
            const auto snap = board->snapshot();
            m_events.append(ServiceEventKind::BoardOffline, id, snap.lastError);
        }
    }

    return recordCommandAudit(std::move(command), target, result, request);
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
