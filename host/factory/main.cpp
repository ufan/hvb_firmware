// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "FactoryCommands.h"
#include "FactorySession.h"
#include "cli_verbs.h"
#include "factory_dispatch.h"
#include "tool_version.h"
#include "topology_config.h"
#include "topology_rules.h"

#include <cli/cli.h>
#include <cli/clilocalsession.h>
#include <cli/loopscheduler.h>

#include <atomic>
#include <csignal>
#include <iostream>
#include <string>
#include <vector>

namespace {

static_assert(std::atomic<bool>::is_always_lock_free, "atomic<bool> must be lock-free for signals");
std::atomic<bool>* g_replSweepAbort = nullptr;

void replSignalHandler(int /*sig*/) {
    if (g_replSweepAbort != nullptr) {
        g_replSweepAbort->store(true);
    }
}

struct ReplSignalGuard {
    using Handler = void (*)(int);
    Handler prevInt = SIG_DFL;
    Handler prevTerm = SIG_DFL;

    explicit ReplSignalGuard(std::atomic<bool>* abortFlag) {
        g_replSweepAbort = abortFlag;
        prevInt = std::signal(SIGINT, replSignalHandler);
        prevTerm = std::signal(SIGTERM, replSignalHandler);
    }

    ~ReplSignalGuard() {
        std::signal(SIGINT, prevInt);
        std::signal(SIGTERM, prevTerm);
        g_replSweepAbort = nullptr;
    }
};

void printReplUsage(const char* prog) {
    std::cerr << "Usage: " << prog << " -p <port> [-b <baud>] [-i <slaveId>] [-t <timeoutMs>]\n"
              << "  -p, --port      Serial port to connect to (required, e.g. /dev/ttyUSB0)\n"
              << "  -b, --baud      Baud rate (default 115200)\n"
              << "  -i, --id        Modbus slave id (default 1)\n"
              << "      --slave     Alias for --id\n"
              << "  -t, --timeout   Response timeout in ms (default 500)\n"
              << "  -T, --topology  Topology config file (optional alternative to -p)\n"
              << "      --board     Board nickname to use from --topology\n"
              << "      --version   Show version\n"
              << "  -h, --help      Show help\n"
              << "\n"
              << "The connection is established once at startup; there is no\n"
              << "'connect' command inside the REPL.\n";
}

void printUnifiedUsage(const char* prog) {
    std::cout << "Usage:\n"
              << "  " << prog << " [repl] -p <port> [-b <baud>] [-i <slaveId>] [-t <timeoutMs>]\n"
              << "      Start the interactive factory calibration REPL (default when no verb is given)\n\n"
              << "  " << prog << " [cli] [-p <port> | -T <topology>] [-b <baud>] [-i <slaveId>] <verb> ...\n"
              << "      Run one-shot CLI verbs (ports, info, status, monitor, system, channel, cal, raw, reset,\n"
              << "      on, off, set-voltage)\n\n"
              << "Options:\n"
              << "  -p, --port       Serial port\n"
              << "  -b, --baud       Baud rate (9600, 19200, 38400, 115200; default 115200)\n"
              << "  -i, --id,--slave Modbus slave ID (0-247; default 1)\n"
              << "  -t, --timeout    Timeout ms (default 500)\n"
              << "  -T, --topology   Topology TOML file\n"
              << "      --board      Board nickname from --topology\n"
              << "      --save       Save connection to --topology (CLI mode)\n"
              << "      --version    Show version and exit\n"
              << "  -h, --help       Show this help and exit\n";
}

int runFactoryRepl(int argc, char** argv, const std::string& toolLabel) {
    std::string port;
    int baud = 115200;
    int slaveId = 1;
    int timeoutMs = 500;
    std::string topologyPath;
    bool topologyExplicit = false;
    std::string boardNickname;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        try {
            if ((a == "-p" || a == "--port") && i + 1 < argc) port = argv[++i];
            else if ((a == "-b" || a == "--baud") && i + 1 < argc) baud = std::stoi(argv[++i]);
            else if ((a == "-i" || a == "--id" || a == "--slave") && i + 1 < argc) slaveId = std::stoi(argv[++i]);
            else if ((a == "-t" || a == "--timeout") && i + 1 < argc) timeoutMs = std::stoi(argv[++i]);
            else if ((a == "-T" || a == "--topology") && i + 1 < argc) {
                topologyPath = argv[++i];
                topologyExplicit = true;
            }
            else if (a == "--board" && i + 1 < argc) boardNickname = argv[++i];
            else if (a == "--version") {
                std::cout << toolLabel << " " << TOOL_VERSION_STRING << "\n";
                return 0;
            }
            else if (a == "-h" || a == "--help") {
                printReplUsage(argv[0]);
                return 0;
            }
            else {
                std::cerr << "Unknown or incomplete argument: " << a << "\n";
                printReplUsage(argv[0]);
                return 1;
            }
        } catch (const std::exception&) {
            std::cerr << "Error: invalid value for " << a << "\n";
            printReplUsage(argv[0]);
            return 1;
        }
    }

    if (baud != 9600 && baud != 19200 && baud != 38400 && baud != 115200) {
        std::cerr << "Error: invalid baud rate " << baud << " (expected 9600, 19200, 38400, or 115200)\n";
        return 1;
    }
    if (slaveId < 0 || slaveId > 247) {
        std::cerr << "Error: slave id must be 0..247\n";
        return 1;
    }
    if (timeoutMs <= 0) {
        std::cerr << "Error: timeout must be > 0 ms\n";
        return 1;
    }

    if (port.empty() && topologyExplicit) {
        if (!psb::TopologyConfig::exists(topologyPath)) {
            std::cerr << "Topology config error: " << topologyPath << " not found\n";
            return 1;
        }
        auto topo = psb::TopologyConfig::load(topologyPath);
        if (!topo.has_value()) {
            std::cerr << "Topology config error: could not parse " << topologyPath << "\n";
            return 1;
        }
        psb::BoardEndpoint endpoint;
        const std::string endpointErr = psb::resolveBoardEndpoint(*topo, boardNickname, endpoint);
        if (!endpointErr.empty()) {
            std::cerr << "Topology config error: " << endpointErr << " in " << topologyPath << "\n";
            return 1;
        }
        port = endpoint.port;
        baud = endpoint.baudRate;
        slaveId = endpoint.slaveId;
    }

    if (port.empty()) {
        std::cerr << "Error: -p/--port is required\n";
        printReplUsage(argv[0]);
        return 1;
    }

    psb::factory::FactorySession session;
    if (!session.connect(port, baud, slaveId, timeoutMs)) {
        std::cerr << "Error: failed to connect to " << port << ": " << session.lastError() << "\n";
        return 1;
    }
    ReplSignalGuard sigGuard(&session.sweepAbortFlag());
    std::cout << "Connected to " << port << " @ " << baud << " id=" << slaveId << "\n";

    auto rootMenu = psb::factory::buildRootMenu(session, toolLabel);

    cli::Cli app(std::move(rootMenu));
    cli::LoopScheduler sched;
    cli::CliLocalTerminalSession localSession(app, sched, std::cout);
    localSession.ExitAction([&sched, &session](auto& out) {
        session.disconnect();
        out << "Goodbye.\n";
        sched.Stop();
    });
    sched.Run();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    auto decision = psb::factory::decideFactoryDispatch(argc, argv);

    if (decision.mode == psb::factory::FactoryEntryMode::TopLevelVersion) {
        std::cout << decision.toolLabel << " " << TOOL_VERSION_STRING << "\n";
        return 0;
    }
    if (decision.mode == psb::factory::FactoryEntryMode::TopLevelHelp) {
        printUnifiedUsage(argc > 0 && argv[0] ? argv[0] : "psb-factory");
        return 0;
    }

    std::vector<char*> forwardedPtrs;
    forwardedPtrs.reserve(decision.forwardedArgs.size());
    for (auto& s : decision.forwardedArgs) {
        forwardedPtrs.push_back(s.data());
    }
    const int forwardedArgc = static_cast<int>(forwardedPtrs.size());
    char** forwardedArgv = forwardedPtrs.data();

    if (decision.mode == psb::factory::FactoryEntryMode::Cli) {
        return psb::factory::runCliVerbs(forwardedArgc, forwardedArgv, decision.toolLabel);
    }
    return runFactoryRepl(forwardedArgc, forwardedArgv, decision.toolLabel);
}
