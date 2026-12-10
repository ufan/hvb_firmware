#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "operator_auth.h"
#include "service_policy.h"
#include "service_runtime.h"

#include <cstdint>
#include <memory>
#include <string>

namespace psb::store {
class InfluxPushSink;
class TelemetryStore;
} // namespace psb::store

namespace psb::svc {

struct GrpcServerConfig {
    std::string unixSocketPath = "/run/psb/psb-svc.sock";
    uint32_t socketPermissions = 0660;
    std::string tcpListenAddress;
    bool allowInsecureTcp = false;
    std::string tlsCertPemPath;
    std::string tlsKeyPemPath;
    std::string tlsRootCertsPemPath;
    OperatorAuthPolicy authPolicy;
    bool requireLocalAuth = false;
    ServiceAccessPolicy accessPolicy;
    std::string daemonVersion = "unknown";
    psb::store::TelemetryStore* store = nullptr;
    psb::store::InfluxPushSink* influxSink = nullptr;
};

using GrpcServiceConfig = GrpcServerConfig;

class GrpcServer {
public:
    GrpcServer(ServiceRuntime& runtime, GrpcServerConfig config);

    GrpcServer(ServiceRuntime& runtime,
               std::string socketPath,
               ServiceAccessPolicy policy = {},
               std::string daemonVersion = "unknown");

    ~GrpcServer();

    void setStore(psb::store::TelemetryStore* store);
    void setInfluxSink(psb::store::InfluxPushSink* influxSink);

    bool start();
    void wait();
    void stop();

    int boundTcpPort() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

using GrpcServiceServer = GrpcServer;

} // namespace psb::svc
