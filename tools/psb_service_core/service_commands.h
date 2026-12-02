#pragma once

#include "board_runtime.h"
#include "service_command.h"
#include "service_event.h"
#include "topology_config.h"
#include "types.h"

#include <cstdint>
#include <optional>
#include <string>

namespace psb::svc {

ServiceCommandResult executeBoardConnect(BoardRuntime& board,
                                         const std::string& boardId,
                                         const ServiceCommandResult& acceptedAuth,
                                         bool serviceStarted,
                                         int connectTimeoutMs,
                                         int pollIntervalMs,
                                         EventRing& events);

ServiceCommandResult executeBoardReconnect(BoardRuntime& board,
                                           const std::string& boardId,
                                           const ServiceCommandResult& acceptedAuth,
                                           bool serviceStarted,
                                           int connectTimeoutMs,
                                           int pollIntervalMs,
                                           EventRing& events);

ServiceCommandResult executeBoardDisconnect(BoardRuntime& board,
                                            const std::string& boardId,
                                            const ServiceCommandResult& acceptedAuth,
                                            EventRing& events);

ServiceCommandResult executeSetOperatingMode(BoardRuntime& board,
                                             const std::string& boardId,
                                             psb::OpMode mode,
                                             const ServiceCommandResult& acceptedAuth,
                                             EventRing& events);

ServiceCommandResult executeSetExtEnvPollInterval(BoardRuntime& board,
                                                  const std::string& boardId,
                                                  uint16_t seconds,
                                                  const ServiceCommandResult& acceptedAuth,
                                                  EventRing& events);

ServiceCommandResult executeSetConfiguredTargetVoltage(BoardRuntime& board,
                                                       const std::string& boardId,
                                                       int channelIndex,
                                                       int16_t raw,
                                                       const ServiceCommandResult& acceptedAuth,
                                                       EventRing& events);

ServiceCommandResult executeSendOutputAction(BoardRuntime& board,
                                             const std::string& boardId,
                                             int channelIndex,
                                             psb::OutputAction action,
                                             const ServiceCommandResult& acceptedAuth,
                                             EventRing& events);

ServiceCommandResult executeSendChannelFaultCommand(BoardRuntime& board,
                                                    const std::string& boardId,
                                                    int channelIndex,
                                                    psb::ChannelFaultCommand command,
                                                    const ServiceCommandResult& acceptedAuth,
                                                    EventRing& events);

ServiceCommandResult executeSendParamAction(BoardRuntime& board,
                                            const std::string& boardId,
                                            std::optional<int> channelIndex,
                                            psb::ParamAction action,
                                            const ServiceCommandResult& acceptedAuth,
                                            EventRing& events);

ServiceCommandResult executeSaveTopology(const TopologyConfig& topology,
                                         const std::string& topologyPath,
                                         const std::string& target,
                                         const ServiceCommandResult& acceptedAuth,
                                         EventRing& events);

} // namespace psb::svc
