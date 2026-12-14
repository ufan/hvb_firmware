// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_config.h"
#include "gateway_server.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>

namespace {
volatile std::sig_atomic_t g_stopRequested = 0;

void handleSignal(int) { g_stopRequested = 1; }
} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-gateway HTTP gateway for psb-svc"};
    std::string configPath = "/etc/psb/psb-gateway.toml";
    std::string socketOverride;
    std::string targetOverride;
    std::string apiKeyOverride;
    std::string listenOverride;
    std::string staticDirOverride;
    int portOverride = 0;

    app.add_option("--config", configPath, "Gateway config TOML path");
    app.add_option("--socket", socketOverride, "Override psb-svc Unix socket path");
    app.add_option("--target", targetOverride, "Override upstream gRPC target (unix:///... or host:port)");
    app.add_option("--api-key", apiKeyOverride, "Override upstream psb-svc gRPC API key");
    app.add_option("--listen", listenOverride, "Override HTTP listen host");
    app.add_option("--port", portOverride, "Override HTTP listen port");
    app.add_option("--static-dir", staticDirOverride, "Override static UI bundle directory (default: embedded)");
    app.set_version_flag("--version", std::string("psb-gateway ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    auto cfg = psb::gateway::GatewayConfig::load(configPath);
    if (!cfg.has_value()) {
        std::cerr << "Error: failed to parse gateway config: " << configPath << "\n";
        return 2;
    }
    if (!socketOverride.empty()) {
        cfg->serviceSocketPath = socketOverride;
        cfg->upstreamTarget = socketOverride;
    }
    if (!targetOverride.empty()) {
        cfg->upstreamTarget = targetOverride;
    }
    if (!apiKeyOverride.empty()) {
        cfg->upstreamApiKey = apiKeyOverride;
    }
    if (!listenOverride.empty()) {
        cfg->listenHost = listenOverride;
    }
    if (portOverride > 0) {
        cfg->listenPort = portOverride;
    }
    if (!staticDirOverride.empty()) {
        cfg->staticRoot = staticDirOverride;
    }

    psb::gateway::GatewayServer server(*cfg);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to listen on " << cfg->listenHost << ":" << cfg->listenPort << "\n";
        return 1;
    }
    if (!cfg->requireApiKey && cfg->allowWrites) {
        std::cerr << "Warning: psb-gateway running with require_api_key=false and allow_writes=true "
                     "(unauthenticated bench write mode)\n";
    }
    std::cout << "psb-gateway " << TOOL_VERSION_STRING << " listening on " << cfg->listenHost << ":"
              << cfg->listenPort << " (upstream=" << cfg->effectiveUpstreamTarget() << ")\n";
    while (!g_stopRequested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    return 0;
}
