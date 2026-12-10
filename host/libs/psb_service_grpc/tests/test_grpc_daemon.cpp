// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_server.h"
#include "service_core.h"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        return 2;
    }
    const std::string topoPath = argv[1];
    const std::string socketPath = argv[2];
    const std::string instanceId = argc >= 4 ? argv[3] : "sigkill-daemon";

    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.instanceId = instanceId;
    cfg.topologyPath = topoPath;
    cfg.socketPath = socketPath;
    cfg.listen.unixSocket = socketPath;

    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    if (!runtime.has_value()) {
        return 3;
    }

    psb::svc::GrpcServerConfig serverCfg;
    serverCfg.unixSocketPath = socketPath;
    serverCfg.daemonVersion = instanceId;
    psb::svc::GrpcServer server(**runtime, serverCfg);
    if (!server.start()) {
        return 4;
    }

    std::cout << "READY\n" << std::flush;
    server.wait();
    return 0;
}
