#pragma once

#include "gateway_config.h"

#include <memory>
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

StaticResponse classifyUnsupportedPath(const std::string& method, const std::string& path);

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
