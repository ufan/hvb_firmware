#pragma once

#include "gateway_config.h"
#include "gateway_request_json.h"
#include "operator_auth.h"
#include "psb_service.pb.h"
#include "types.h"

#include <grpcpp/support/status_code_enum.h>

#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace psb::svc {
class GrpcClient;
}

namespace psb::gateway {

class GatewayEventRelay;

struct StaticResponse {
    int status = 404;
    std::string body;
};

enum class GatewayWriteKind {
    ConnectBoard,
    ReconnectBoard,
    DisconnectBoard,
    SetOperatingMode,
    SetExtEnvPollInterval,
    SetConfiguredTargetVoltage,
    OutputAction,
    ChannelFaultCommand,
    ParamAction,
};

struct GatewayWriteRoute {
    GatewayWriteKind kind = GatewayWriteKind::ConnectBoard;
    std::string boardId;
    int channelIndex = 0;
    psb::OpMode operatingMode = psb::OpMode::Normal;
    psb::OutputAction outputAction = psb::OutputAction::Enable;
    psb::ChannelFaultCommand faultCommand = psb::ChannelFaultCommand::ClearActiveFaultBlock;
    psb::ParamAction paramAction = psb::ParamAction::Save;
    std::optional<int> paramChannelIndex;
};

enum class GatewayWriteLeasePlanKind {
    UseExpectedLease,
    AutoAcquire,
    Reject,
};

struct GatewayWriteLeasePlan {
    GatewayWriteLeasePlanKind kind = GatewayWriteLeasePlanKind::Reject;
    std::string expectedLeaseId;
    StaticResponse response;
};

StaticResponse classifyUnsupportedPath(const std::string& method, const std::string& path);
StaticResponse classifyWriteGate(bool allowWrites);
StaticResponse classifyLeaseAcquireOrRenewAccess(const OperatorIdentity& identity, bool allowSharedWriteLease);
StaticResponse commandRpcErrorToResponse(grpc::StatusCode code, const std::string& message);
int leaseResponseStatus(const psb::service::v1::WriteLeaseResponse& lease);
OperatorAuthResult authenticateApiKey(const std::string& apiKey, const GatewayConfig& cfg);
GatewayWriteLeasePlan planWriteLeasePrecondition(const RequestJsonStringParse& expectedLeaseId,
                                                 const psb::service::v1::WriteLeaseResponse& currentLease);
std::optional<GatewayWriteRoute> parseWriteRoute(const std::string& method, const std::string& path);

class GatewayServer {
public:
    explicit GatewayServer(GatewayConfig config);
    ~GatewayServer();

    bool start();
    void stop();

private:
    GatewayConfig m_config;
    std::shared_ptr<psb::svc::GrpcClient> m_grpcClient;
    std::unique_ptr<GatewayEventRelay> m_eventRelay;
    std::thread m_thread;
    bool m_running = false;

    void installRoutes();
};

} // namespace psb::gateway
