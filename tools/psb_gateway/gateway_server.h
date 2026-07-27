#pragma once

#include "gateway_config.h"
#include "types.h"

#include <grpcpp/support/status_code_enum.h>

#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace httplib {
class Server;
}

namespace psb::gateway {

struct StaticResponse {
    int status = 404;
    std::string body;
};

enum class GatewayWriteKind {
    ConnectBoard,
    ReconnectBoard,
    DisconnectBoard,
    OutputAction,
};

struct GatewayWriteRoute {
    GatewayWriteKind kind = GatewayWriteKind::ConnectBoard;
    std::string boardId;
    int channelIndex = 0;
    psb::OutputAction outputAction = psb::OutputAction::Enable;
};

StaticResponse classifyUnsupportedPath(const std::string& method, const std::string& path);
StaticResponse classifyWriteGate(bool allowWrites);
StaticResponse commandRpcErrorToResponse(grpc::StatusCode code, const std::string& message);
std::optional<GatewayWriteRoute> parseWriteRoute(const std::string& method, const std::string& path);

class GatewayServer {
public:
    explicit GatewayServer(GatewayConfig config);
    ~GatewayServer();

    bool start();
    void stop();

private:
    GatewayConfig m_config;
    std::unique_ptr<httplib::Server> m_server;
    std::thread m_thread;

    void installRoutes();
};

} // namespace psb::gateway
