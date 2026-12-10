#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_config.h"
#include "ui_dispatcher.h"

#include <memory>
#include <thread>

namespace psb::svc {
class GrpcClient;
} // namespace psb::svc

namespace psb::gateway {

class GatewayEventRelay;
class GrpcUiBackend;

class GatewayServer {
public:
    explicit GatewayServer(GatewayConfig config);
    ~GatewayServer();

    GatewayServer(const GatewayServer&) = delete;
    GatewayServer& operator=(const GatewayServer&) = delete;

    bool start();
    void stop();

    GrpcUiBackend& backend();
    psb::ui::PsbUiDispatcher& dispatcher();

private:
    void installRoutes();

    GatewayConfig m_config;
    std::shared_ptr<psb::svc::GrpcClient> m_grpcClient;
    std::unique_ptr<GrpcUiBackend> m_backend;
    std::unique_ptr<psb::ui::PsbUiDispatcher> m_dispatcher;
    std::unique_ptr<GatewayEventRelay> m_eventRelay;
    bool m_running = false;
    std::thread m_thread;
};

} // namespace psb::gateway
