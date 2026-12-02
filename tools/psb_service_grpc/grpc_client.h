#pragma once

#include "psb_service.grpc.pb.h"
#include "topology_config.h"
#include "types.h"

#include <grpcpp/support/status_code_enum.h>

#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace grpc {
class ClientContext;
}

namespace psb::svc {

struct GatewayCommandContext {
    std::string operatorId;
    std::string displayName;
    std::string credentialType;
    std::vector<std::string> roles;
    std::string expectedLeaseId;
};

class GrpcCommandError : public std::runtime_error {
public:
    GrpcCommandError(grpc::StatusCode code, const std::string& message);

    grpc::StatusCode code() const;

private:
    grpc::StatusCode m_code;
};

class GrpcClient {
public:
    explicit GrpcClient(const std::string& socketPath);

    psb::service::v1::HealthResponse health();
    psb::service::v1::TopologySnapshot topology();
    psb::service::v1::ServiceSnapshot snapshot();
    psb::service::v1::ServiceCommandResponse connectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse connectBoard(const std::string& boardId,
                                                          const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse reconnectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse reconnectBoard(const std::string& boardId,
                                                            const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse disconnectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse disconnectBoard(const std::string& boardId,
                                                             const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setOperatingMode(const std::string& boardId,
                                                              psb::OpMode mode);
    psb::service::v1::ServiceCommandResponse setOperatingMode(const std::string& boardId,
                                                              psb::OpMode mode,
                                                              const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setExtEnvPollInterval(const std::string& boardId,
                                                                   uint16_t intervalSec);
    psb::service::v1::ServiceCommandResponse setExtEnvPollInterval(const std::string& boardId,
                                                                   uint16_t intervalSec,
                                                                   const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse setConfiguredTargetVoltage(const std::string& boardId,
                                                                         int channelIndex,
                                                                         int16_t raw);
    psb::service::v1::ServiceCommandResponse setConfiguredTargetVoltage(const std::string& boardId,
                                                                         int channelIndex,
                                                                         int16_t raw,
                                                                         const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendOutputAction(const std::string& boardId,
                                                              int channelIndex,
                                                              psb::OutputAction action);
    psb::service::v1::ServiceCommandResponse sendOutputAction(const std::string& boardId,
                                                              int channelIndex,
                                                              psb::OutputAction action,
                                                              const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command);
    psb::service::v1::ServiceCommandResponse sendChannelFaultCommand(
        const std::string& boardId,
        int channelIndex,
        psb::ChannelFaultCommand command,
        const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse sendParamAction(const std::string& boardId,
                                                             std::optional<int> channelIndex,
                                                             psb::ParamAction action);
    psb::service::v1::ServiceCommandResponse sendParamAction(const std::string& boardId,
                                                             std::optional<int> channelIndex,
                                                             psb::ParamAction action,
                                                             const GatewayCommandContext& ctx);
    psb::service::v1::ServiceCommandResponse replaceTopology(const TopologyConfig& topology,
                                                             bool persist);
    psb::service::v1::ServiceCommandResponse renameBoard(const std::string& previousBoardId,
                                                         const std::string& nextBoardId,
                                                         bool persist);
    psb::service::v1::ServiceCommandResponse renameGroup(const std::string& previousGroupId,
                                                         const std::string& nextGroupId,
                                                         bool persist);
    psb::service::v1::ServiceCommandResponse renameGroupChannel(const std::string& groupId,
                                                                const std::string& previousAlias,
                                                                const std::string& nextAlias,
                                                                bool persist);
    psb::service::v1::ServiceCommandResponse addGroup(const std::string& groupId,
                                                      bool persist);
    psb::service::v1::ServiceCommandResponse addGroupChannel(const std::string& groupId,
                                                             const std::string& boardId,
                                                             int channelIndex,
                                                             const std::string& alias,
                                                             bool persist);
    psb::service::v1::ServiceCommandResponse removeBoard(const std::string& boardId,
                                                         bool persist);
    psb::service::v1::ServiceCommandResponse addBoard(const std::string& busName,
                                                      const std::string& port,
                                                      int baudRate,
                                                      int slaveId,
                                                      const std::string& boardId,
                                                      bool persist);
    psb::service::v1::ServiceCommandResponse removeGroup(const std::string& groupId,
                                                         bool persist);
    psb::service::v1::ServiceCommandResponse removeGroupChannel(const std::string& groupId,
                                                                const std::string& alias,
                                                                bool persist);
    psb::service::v1::ServiceCommandResponse saveTopology();
    psb::service::v1::WriteLeaseResponse getWriteLease();
    psb::service::v1::WriteLeaseResponse acquireWriteLease(const GatewayCommandContext& op,
                                                           const std::string& participantId);
    psb::service::v1::WriteLeaseResponse renewWriteLease(const GatewayCommandContext& op,
                                                         const std::string& participantId);
    psb::service::v1::WriteLeaseResponse releaseWriteLease(const GatewayCommandContext& op);
    psb::service::v1::WriteLeaseResponse closeWriteLeaseParticipant(
        const GatewayCommandContext& op,
        const std::string& participantId);
    psb::service::v1::WriteLeaseResponse forceReleaseWriteLease(const GatewayCommandContext& op,
                                                                const std::string& reason);
    psb::service::v1::WriteLeaseResponse forceAcquireWriteLease(const GatewayCommandContext& op,
                                                                const std::string& reason);
    std::vector<psb::service::v1::ServiceEvent> getEvents(uint64_t afterSequence, size_t limit);
    std::vector<psb::service::v1::ServiceEvent> events(uint64_t afterSequence,
                                                       size_t limit,
                                                       std::chrono::milliseconds timeout);
    void subscribeEvents(grpc::ClientContext& ctx,
                         uint64_t afterSequence,
                         const std::function<bool(const psb::service::v1::ServiceEvent&)>& onEvent);
    int watch(uint64_t afterSequence);

private:
    std::unique_ptr<psb::service::v1::PsbService::Stub> m_stub;
};

} // namespace psb::svc
