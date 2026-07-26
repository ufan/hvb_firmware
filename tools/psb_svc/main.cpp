#include "grpc_server.h"
#include "service_config.h"
#include "service_runtime.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <csignal>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {
volatile std::sig_atomic_t g_stopRequested = 0;

void handleSignal(int) {
    g_stopRequested = 1;
}

const char* commandStatusName(psb::svc::ServiceCommandStatus status) {
    switch (status) {
    case psb::svc::ServiceCommandStatus::Completed:
        return "completed";
    case psb::svc::ServiceCommandStatus::Rejected:
        return "rejected";
    case psb::svc::ServiceCommandStatus::NotFound:
        return "not_found";
    case psb::svc::ServiceCommandStatus::Failed:
        return "failed";
    }
    return "unknown";
}

std::string auditValue(const std::string& text) {
    std::ostringstream out;
    out << '"';
    for (const char ch : text) {
        if (ch == '\\' || ch == '"') {
            out << '\\';
        }
        out << ch;
    }
    out << '"';
    return out.str();
}
} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-svc headless board service"};
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyOverride;
    std::string socketOverride;

    app.add_option("--config", configPath, "Service config TOML path");
    app.add_option("--topology", topologyOverride, "Override topology TOML path");
    app.add_option("--socket", socketOverride, "Override Unix socket path");
    app.set_version_flag("--version", std::string("psb-svc ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    auto cfg = psb::svc::ServiceConfig::load(configPath);
    if (!cfg.has_value()) {
        std::cerr << "Error: failed to parse service config: " << configPath << "\n";
        return 2;
    }
    if (!topologyOverride.empty()) {
        cfg->topologyPath = topologyOverride;
    }
    if (!socketOverride.empty()) {
        cfg->socketPath = socketOverride;
    }

    auto runtime = psb::svc::ServiceRuntime::create(*cfg);
    if (!runtime.has_value()) {
        std::cerr << "Error: failed to load topology: " << cfg->topologyPath << "\n";
        return 2;
    }

    const auto socketParent = std::filesystem::path(cfg->socketPath).parent_path();
    if (!socketParent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(socketParent, ec);
        if (ec) {
            std::cerr << "Error: failed to create socket directory: " << socketParent << ": "
                      << ec.message() << "\n";
            return 1;
        }
    }

    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = cfg->allowLocalMutatingOperations;
    policy.allowRemoteMutatingOperations = cfg->allowRemoteMutatingOperations;

    (**runtime).setCommandAuditSink([](const psb::svc::ServiceCommandAuditRecord& record) {
        std::cout << "psb-svc-audit kind=command"
                  << " command=" << auditValue(record.command)
                  << " board=" << auditValue(record.boardId)
                  << " client=" << auditValue(record.clientIdentity)
                  << " status=" << commandStatusName(record.status)
                  << " accepted=" << (record.accepted ? 1 : 0)
                  << " completed=" << (record.completed ? 1 : 0)
                  << " message=" << auditValue(record.message)
                  << "\n";
    });

    psb::svc::GrpcServer server(**runtime, cfg->socketPath, policy, TOOL_VERSION_STRING);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to listen on " << cfg->socketPath << "\n";
        return 1;
    }

    std::cout << "psb-svc " << TOOL_VERSION_STRING << " listening on " << cfg->socketPath << "\n";
    (**runtime).start();
    while (!g_stopRequested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    (**runtime).stop();
    std::cout << "psb-svc stopping\n";
    return 0;
}
