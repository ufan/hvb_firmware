// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_server.h"
#include "influx_push_sink.h"
#include "service_config.h"
#include "service_runtime.h"
#include "store_runtime_attachment.h"
#include "telemetry_store.h"
#include "tool_version.h"
#include "topology_config.h"

#include <CLI/CLI.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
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
        } else if (ch == '\n') {
            out << "\\n";
            continue;
        } else if (ch == '\r') {
            out << "\\r";
            continue;
        }
        out << ch;
    }
    out << '"';
    return out.str();
}

std::string jsonEscape(const std::string& s) {
    std::ostringstream out;
    for (const unsigned char ch : s) {
        switch (ch) {
        case '\\':
            out << "\\\\";
            break;
        case '"':
            out << "\\\"";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            out << static_cast<char>(ch);
            break;
        }
    }
    return out.str();
}

class JsonlAuditLogger {
public:
    explicit JsonlAuditLogger(std::string path) : m_path(std::move(path)) {
        if (!m_path.empty()) {
            const std::filesystem::path p(m_path);
            if (p.has_parent_path() && !p.parent_path().empty()) {
                std::error_code ec;
                std::filesystem::create_directories(p.parent_path(), ec);
            }
            m_file.open(m_path, std::ios::app);
        }
    }

    void log(const psb::svc::ServiceCommandAuditRecord& record) {
        const int64_t tsMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
        std::lock_guard<std::mutex> lock(m_mutex);
        std::cout << "psb-svc-audit kind=command"
                  << " command=" << auditValue(record.command)
                  << " board=" << auditValue(record.boardId)
                  << " client=" << auditValue(record.clientIdentity)
                  << " status=" << commandStatusName(record.status)
                  << " accepted=" << (record.accepted ? 1 : 0)
                  << " completed=" << (record.completed ? 1 : 0)
                  << " message=" << auditValue(record.message)
                  << "\n";

        if (m_file.is_open()) {
            m_file << "{\"ts_ms\":" << tsMs
                   << ",\"kind\":\"command\""
                   << ",\"command\":\"" << jsonEscape(record.command) << "\""
                   << ",\"board\":\"" << jsonEscape(record.boardId) << "\""
                   << ",\"client\":\"" << jsonEscape(record.clientIdentity) << "\""
                   << ",\"lease\":\"" << jsonEscape(record.leaseId) << "\""
                   << ",\"status\":\"" << commandStatusName(record.status) << "\""
                   << ",\"accepted\":" << (record.accepted ? "true" : "false")
                   << ",\"completed\":" << (record.completed ? "true" : "false")
                   << ",\"message\":\"" << jsonEscape(record.message) << "\"}\n"
                   << std::flush;
        }
    }

private:
    std::string m_path;
    std::ofstream m_file;
    std::mutex m_mutex;
};

} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-svc headless board service"};
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyOverride;
    std::string socketOverride;
    std::string tcpListenOverride;
    bool allowInsecureTcpFlag = false;
    std::string dbOverride;
    std::string auditLogPath;
    std::string quickPort;
    int quickBaud = 115200;
    int quickSlaveId = 1;
    std::string quickBoardName = "board1";

    app.add_option("--config", configPath, "Service config TOML path");
    app.add_option("--topology", topologyOverride, "Override topology TOML path");
    app.add_option("--socket", socketOverride, "Override Unix socket path");
    app.add_option("--tcp-listen", tcpListenOverride, "Override TCP gRPC listen address (host:port)");
    app.add_flag("--allow-insecure-tcp",
                 allowInsecureTcpFlag,
                 "Allow unencrypted TCP gRPC listener when TLS certs are not configured");
    app.add_option("--db", dbOverride, "Override SQLite telemetry database path");
    app.add_option("--audit-log", auditLogPath, "Optional JSONL audit log file path");
    app.add_option("--port", quickPort, "Quickstart serial port (writes/uses temp single-board topology)");
    app.add_option("--baud", quickBaud, "Quickstart baud rate (default 115200)");
    app.add_option("--slave-id", quickSlaveId, "Quickstart Modbus slave ID (default 1)");
    app.add_option("--board", quickBoardName, "Quickstart board nickname (default board1)");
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
        cfg->listen.unixSocket = socketOverride;
    }
    if (!tcpListenOverride.empty()) {
        cfg->listen.tcpListen = tcpListenOverride;
    }
    if (allowInsecureTcpFlag) {
        cfg->listen.allowInsecureTcp = true;
    }
    if (!dbOverride.empty()) {
        cfg->storage.sqlitePath = dbOverride;
    }

    if (!quickPort.empty()) {
        if (topologyOverride.empty()) {
            const std::filesystem::path quickTopo =
                std::filesystem::temp_directory_path() /
                ("psb_svc_quick_" + cfg->instanceId + ".toml");
            cfg->topologyPath = quickTopo.string();
        }
        auto topo = psb::TopologyConfig::singleBoard(quickPort, quickBaud, quickSlaveId, quickBoardName);
        if (!topo.save(cfg->topologyPath)) {
            std::cerr << "Error: failed to save quickstart topology to " << cfg->topologyPath << "\n";
            return 2;
        }
    }

    auto runtime = psb::svc::ServiceRuntime::create(*cfg);
    if (!runtime.has_value()) {
        std::cerr << "Error: failed to load topology: " << cfg->topologyPath << "\n";
        return 2;
    }

    if (!cfg->listen.unixSocket.empty()) {
        const auto socketParent = std::filesystem::path(cfg->listen.unixSocket).parent_path();
        if (!socketParent.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(socketParent, ec);
            if (ec) {
                std::cerr << "Error: failed to create socket directory: " << socketParent << ": "
                          << ec.message() << "\n";
                return 1;
            }
        }
    }

    psb::store::TelemetryStore store;
    psb::store::TelemetryStore* storePtr = nullptr;
    std::unique_ptr<psb::store::InfluxPushSink> influxSink;
    std::shared_ptr<psb::store::StoreRuntimeAttachment> storeAttachment;

    if (!cfg->storage.sqlitePath.empty()) {
        const auto dbParent = std::filesystem::path(cfg->storage.sqlitePath).parent_path();
        if (!dbParent.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(dbParent, ec);
            if (ec) {
                std::cerr << "Error: failed to create database directory: " << dbParent << ": "
                          << ec.message() << "\n";
                return 1;
            }
        }
        std::string storeErr;
        if (!store.open(cfg->storage.sqlitePath, storeErr)) {
            std::cerr << "Error: failed to open SQLite store '" << cfg->storage.sqlitePath
                      << "': " << storeErr << "\n";
                return 1;
        }
        store.initRetentionDefaults(
            {cfg->storage.rawRetentionDays, cfg->storage.rollupRetentionDays});
        storePtr = &store;

        if (cfg->influx.enabled && !cfg->influx.url.empty()) {
            psb::store::InfluxSinkConfig influxCfg;
            influxCfg.url = cfg->influx.url;
            influxCfg.org = cfg->influx.org;
            influxCfg.bucket = cfg->influx.bucket;
            influxCfg.token = cfg->influx.token;
            influxCfg.batchSize = cfg->influx.batchSize;
            influxCfg.intervalMs = cfg->influx.intervalMs;
            influxCfg.requestTimeoutSec = static_cast<double>(cfg->influx.requestTimeoutSec);
            influxSink = std::make_unique<psb::store::InfluxPushSink>(store, std::move(influxCfg));
            influxSink->start();
        }

        storeAttachment =
            std::make_shared<psb::store::StoreRuntimeAttachment>(store, influxSink.get());
        (**runtime).addObserver(storeAttachment);
        if (cfg->storage.pruneIntervalSec > 0) {
            storeAttachment->startPruneTimer(
                std::chrono::seconds(cfg->storage.pruneIntervalSec));
        }
    }

    JsonlAuditLogger auditLogger(auditLogPath);
    (**runtime).setCommandAuditSink([&auditLogger](const psb::svc::ServiceCommandAuditRecord& record) {
        auditLogger.log(record);
    });

    psb::svc::GrpcServerConfig serverCfg;
    serverCfg.unixSocketPath = cfg->listen.unixSocket;
    serverCfg.socketPermissions = cfg->listen.socketPermissions;
    serverCfg.tcpListenAddress = cfg->listen.tcpListen;
    serverCfg.allowInsecureTcp = cfg->listen.allowInsecureTcp;
    serverCfg.tlsCertPemPath = cfg->listen.tlsCert;
    serverCfg.tlsKeyPemPath = cfg->listen.tlsKey;
    serverCfg.tlsRootCertsPemPath = cfg->listen.tlsRootCerts;
    serverCfg.authPolicy = cfg->authPolicy;
    serverCfg.requireLocalAuth = cfg->listen.requireLocalAuth;
    serverCfg.accessPolicy.allowLocalMutatingOperations = cfg->allowLocalMutatingOperations;
    serverCfg.accessPolicy.allowRemoteMutatingOperations = cfg->allowRemoteMutatingOperations;
    serverCfg.daemonVersion = TOOL_VERSION_STRING;
    serverCfg.store = storePtr;
    serverCfg.influxSink = influxSink.get();

    psb::svc::GrpcServer server(**runtime, std::move(serverCfg));
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    if (!server.start()) {
        std::cerr << "Error: failed to start gRPC listener (unix='" << cfg->listen.unixSocket
                  << "', tcp='" << cfg->listen.tcpListen << "')\n";
        if (storeAttachment) {
            (**runtime).removeObserver(storeAttachment);
            storeAttachment->stopPruneTimer();
        }
        if (influxSink) {
            influxSink->stop();
        }
        if (store.isOpen()) {
            store.close();
        }
        return 1;
    }

    std::cout << "psb-svc " << TOOL_VERSION_STRING << " listening on";
    if (!cfg->listen.unixSocket.empty()) {
        std::cout << " unix:" << cfg->listen.unixSocket;
    }
    if (!cfg->listen.tcpListen.empty()) {
        std::cout << " tcp:" << cfg->listen.tcpListen;
    }
    if (storePtr != nullptr) {
        std::cout << " sqlite:" << cfg->storage.sqlitePath;
    }
    std::cout << "\n";

    (**runtime).start();
    while (!g_stopRequested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    (**runtime).stop();
    if (storeAttachment) {
        (**runtime).removeObserver(storeAttachment);
        storeAttachment->stopPruneTimer();
    }
    if (influxSink) {
        influxSink->stop();
    }
    if (store.isOpen()) {
        store.close();
    }
    std::cout << "psb-svc stopping\n";
    return 0;
}
