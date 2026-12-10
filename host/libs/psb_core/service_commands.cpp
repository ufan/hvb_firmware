#include "service_commands.h"

#include "bus_scheduler.h"
#include "service_audit.h"
#include "service_topology.h"

#include <functional>
#include <utility>

namespace psb::svc {

namespace {

ServiceCommandResult connectBoardChecked(BoardRuntime& board,
                                         const std::string& boardId,
                                         std::string completedMessage,
                                         bool serviceStarted,
                                         int connectTimeoutMs,
                                         int pollIntervalMs,
                                         EventRing& events) {
    const auto sched = board.scheduler();
    const bool hasActiveScheduler = sched && sched->isRunning();
    events.append(ServiceEventKind::BoardConnecting, boardId, "connecting");
    if (board.connect(connectTimeoutMs)) {
        events.append(ServiceEventKind::BoardOnline, boardId, "online");
        if (serviceStarted && !hasActiveScheduler) {
            board.startPolling(pollIntervalMs);
        }
        events.append(ServiceEventKind::CommandFinished, boardId, completedMessage);
        return {ServiceCommandStatus::Completed, true, true, std::move(completedMessage)};
    }

    const auto snap = board.snapshot();
    const auto message = snap.lastError.empty() ? "connect failed" : snap.lastError;
    events.append(ServiceEventKind::BoardOffline, boardId, message);
    events.append(ServiceEventKind::CommandFinished, boardId, message);
    return {ServiceCommandStatus::Failed, true, false, message};
}

ServiceCommandResult executeBoardAction(const std::string& boardId,
                                        const ServiceCommandResult& acceptedAuth,
                                        const char* defaultErrorMessage,
                                        std::string completedMessage,
                                        EventRing& events,
                                        const std::function<bool(std::string&)>& action) {
    std::string error;
    if (!action(error)) {
        const auto message = error.empty() ? std::string(defaultErrorMessage) : error;
        events.append(ServiceEventKind::CommandFinished, boardId, message);
        return withOverrideMetadata({ServiceCommandStatus::Failed, true, false, message},
                                    acceptedAuth);
    }

    events.append(ServiceEventKind::CommandFinished, boardId, completedMessage);
    return withOverrideMetadata({ServiceCommandStatus::Completed, true, true, std::move(completedMessage)},
                                acceptedAuth);
}

} // namespace

ServiceCommandResult executeBoardConnect(BoardRuntime& board,
                                         const std::string& boardId,
                                         const ServiceCommandResult& acceptedAuth,
                                         bool serviceStarted,
                                         int connectTimeoutMs,
                                         int pollIntervalMs,
                                         EventRing& events) {
    return withOverrideMetadata(connectBoardChecked(board,
                                                    boardId,
                                                    "board connected",
                                                    serviceStarted,
                                                    connectTimeoutMs,
                                                    pollIntervalMs,
                                                    events),
                                acceptedAuth);
}

ServiceCommandResult executeBoardReconnect(BoardRuntime& board,
                                           const std::string& boardId,
                                           const ServiceCommandResult& acceptedAuth,
                                           bool serviceStarted,
                                           int connectTimeoutMs,
                                           int pollIntervalMs,
                                           EventRing& events) {
    if (const auto sched = board.scheduler(); sched && sched->isRunning()) {
        sched->unregisterBoard(&board);
    }
    board.stop();
    return withOverrideMetadata(connectBoardChecked(board,
                                                    boardId,
                                                    "board reconnected",
                                                    serviceStarted,
                                                    connectTimeoutMs,
                                                    pollIntervalMs,
                                                    events),
                                acceptedAuth);
}

ServiceCommandResult executeBoardDisconnect(BoardRuntime& board,
                                            const std::string& boardId,
                                            const ServiceCommandResult& acceptedAuth,
                                            EventRing& events) {
    if (const auto sched = board.scheduler(); sched && sched->isRunning()) {
        sched->unregisterBoard(&board);
    }
    board.stop();
    events.append(ServiceEventKind::CommandFinished, boardId, "board disconnected");
    return withOverrideMetadata({ServiceCommandStatus::Completed, true, true, "board disconnected"},
                                acceptedAuth);
}

ServiceCommandResult executeSetOperatingMode(BoardRuntime& board,
                                             const std::string& boardId,
                                             psb::OpMode mode,
                                             const ServiceCommandResult& acceptedAuth,
                                             EventRing& events) {
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "set operating mode failed",
                              std::string("operating mode set to ") + psb::opModeName(mode),
                              events,
                              [&](std::string& error) { return board.setOperatingMode(mode, error); });
}

ServiceCommandResult executeSetExtEnvPollInterval(BoardRuntime& board,
                                                  const std::string& boardId,
                                                  uint16_t seconds,
                                                  const ServiceCommandResult& acceptedAuth,
                                                  EventRing& events) {
    const std::string completedMsg = seconds == 0
        ? "ext env polling paused (0 s)"
        : "ext env poll interval set to " + std::to_string(seconds) + " s";
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "set ext env poll interval failed",
                              completedMsg,
                              events,
                              [&](std::string& error) {
                                  return board.setExtEnvPollInterval(seconds, error);
                              });
}

ServiceCommandResult executeSetConfiguredTargetVoltage(BoardRuntime& board,
                                                       const std::string& boardId,
                                                       int channelIndex,
                                                       int16_t raw,
                                                       const ServiceCommandResult& acceptedAuth,
                                                       EventRing& events) {
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "set channel target failed",
                              "channel target set",
                              events,
                              [&](std::string& error) {
                                  return board.setConfiguredTargetVoltage(channelIndex, raw, error);
                              });
}

ServiceCommandResult executeSendOutputAction(BoardRuntime& board,
                                             const std::string& boardId,
                                             int channelIndex,
                                             psb::OutputAction action,
                                             const ServiceCommandResult& acceptedAuth,
                                             EventRing& events) {
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "send output action failed",
                              std::string("output action sent: ") + psb::outputActionName(action),
                              events,
                              [&](std::string& error) {
                                  return board.sendOutputAction(channelIndex, action, error);
                              });
}

ServiceCommandResult executeSendChannelFaultCommand(BoardRuntime& board,
                                                    const std::string& boardId,
                                                    int channelIndex,
                                                    psb::ChannelFaultCommand command,
                                                    const ServiceCommandResult& acceptedAuth,
                                                    EventRing& events) {
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "send fault command failed",
                              std::string("channel fault command sent: ") + psb::faultCommandName(command),
                              events,
                              [&](std::string& error) {
                                  return board.sendChannelFaultCommand(channelIndex, command, error);
                              });
}

ServiceCommandResult executeSendParamAction(BoardRuntime& board,
                                            const std::string& boardId,
                                            std::optional<int> channelIndex,
                                            psb::ParamAction action,
                                            const ServiceCommandResult& acceptedAuth,
                                            EventRing& events) {
    return executeBoardAction(boardId,
                              acceptedAuth,
                              "send param action failed",
                              std::string("param action sent: ") + psb::paramActionName(action),
                              events,
                              [&](std::string& error) {
                                  return board.sendParamAction(channelIndex, action, error);
                              });
}

ServiceCommandResult executeSaveTopology(const TopologyConfig& topology,
                                         const std::string& topologyPath,
                                         const std::string& target,
                                         const ServiceCommandResult& acceptedAuth,
                                         EventRing& events) {
    if (!saveServiceTopology(topology, topologyPath)) {
        const auto result = withOverrideMetadata({ServiceCommandStatus::Failed,
                                                  true,
                                                  false,
                                                  "topology save failed"},
                                                 acceptedAuth);
        events.append(ServiceEventKind::CommandFinished, target, result.message);
        return result;
    }

    const auto result = withOverrideMetadata({ServiceCommandStatus::Completed,
                                              true,
                                              true,
                                              "topology saved"},
                                             acceptedAuth);
    events.append(ServiceEventKind::CommandFinished, target, result.message);
    return result;
}

} // namespace psb::svc
