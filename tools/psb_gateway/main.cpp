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

void handleSignal(int) {
    g_stopRequested = 1;
}
} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-gateway HTTP gateway for psb-svc"};
    std::string configPath = "/etc/psb/psb-gateway.toml";
    std::string socketOverride;
    std::string listenOverride;
    int portOverride = 0;

    app.add_option("--config", configPath, "Gateway config TOML path");
    app.add_option("--socket", socketOverride, "Override psb-svc Unix socket path");
    app.add_option("--listen", listenOverride, "Override listen host");
    app.add_option("--port", portOverride, "Override listen port");
    app.set_version_flag("--version", std::string("psb-gateway ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    auto cfg = psb::gateway::GatewayConfig::load(configPath).value_or(psb::gateway::GatewayConfig::defaults());
    if (!socketOverride.empty()) {
        cfg.serviceSocketPath = socketOverride;
    }
    if (!listenOverride.empty()) {
        cfg.listenHost = listenOverride;
    }
    if (portOverride > 0) {
        cfg.listenPort = portOverride;
    }

    psb::gateway::GatewayServer server(cfg);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to listen on " << cfg.listenHost << ":" << cfg.listenPort << "\n";
        return 1;
    }
    std::cout << "psb-gateway " << TOOL_VERSION_STRING << " listening on "
              << cfg.listenHost << ":" << cfg.listenPort << "\n";
    while (!g_stopRequested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    return 0;
}
