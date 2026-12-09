// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "monitor_backend.h"
#include "monitor_config.h"
#include "monitor_http_server.h"
#include "telemetry_store.h"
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
    CLI::App app{"psb-monitor — standalone web monitoring & burn-in recorder for Jianwei PSB"};

    std::string configPath;
    std::string port;
    int slaveId = 1;
    int baudRate = 115200;
    std::string boardName = "jw_hvb";
    std::string topologyPath;
    std::string listenSpec = "0.0.0.0:8080";
    std::string dbPath = "./psb_monitor.sqlite";
    int rawRetentionDays = 7;
    int rollupRetentionDays = 90;
    int pollMs = 1000;
    std::string staticDir;
    std::string influxUrl;
    std::string influxOrg = "jianwei";
    std::string influxBucket = "psb_test";
    std::string influxToken;
    int influxBatch = 500;
    int influxIntervalMs = 2000;

    auto* optConfig = app.add_option("--config", configPath, "Optional TOML configuration file");
    auto* optPort = app.add_option("--port", port, "Serial port for quick single-board mode (e.g. /dev/ttyUSB2)");
    auto* optSlave = app.add_option("--slave", slaveId, "Modbus slave ID in single-board mode")->default_val(1);
    auto* optBaud = app.add_option("--baud", baudRate, "Serial baud rate in single-board mode")->default_val(115200);
    auto* optBoard = app.add_option("--board", boardName, "Board nickname in single-board mode")->default_val("jw_hvb");
    auto* optTopology = app.add_option("--topology", topologyPath, "Multi-board topology TOML path");
    auto* optListen = app.add_option("--listen", listenSpec, "HTTP listen address host:port")->default_val("0.0.0.0:8080");
    auto* optDb = app.add_option("--db", dbPath, "SQLite WAL database file path")->default_val("./psb_monitor.sqlite");
    auto* optRawRetention = app.add_option("--raw-retention-days", rawRetentionDays, "Raw 1 Hz sample retention in days (0 = unlimited)")->default_val(7);
    auto* optRollupRetention = app.add_option("--rollup-retention-days", rollupRetentionDays, "1-minute rollup & event retention in days (0 = unlimited)")->default_val(90);
    auto* optPoll = app.add_option("--poll-ms", pollMs, "Polling interval in ms")->default_val(1000);
    auto* optStatic = app.add_option("--static-dir", staticDir, "Override embedded web UI with files from directory");
    auto* optInfluxUrl = app.add_option("--influx-url", influxUrl, "InfluxDB v2 base URL (e.g. http://192.168.101.200:8086)");
    auto* optInfluxOrg = app.add_option("--influx-org", influxOrg, "InfluxDB v2 organization")->default_val("jianwei");
    auto* optInfluxBucket = app.add_option("--influx-bucket", influxBucket, "InfluxDB v2 bucket")->default_val("psb_test");
    auto* optInfluxToken = app.add_option("--influx-token", influxToken, "InfluxDB v2 API token");
    auto* optInfluxBatch = app.add_option("--influx-batch", influxBatch, "InfluxDB batch row limit")->default_val(500);
    auto* optInfluxInterval = app.add_option("--influx-interval-ms", influxIntervalMs, "InfluxDB push interval in ms")->default_val(2000);

    app.set_version_flag("--version", std::string("psb-monitor ") + TOOL_VERSION_STRING);
    CLI11_PARSE(app, argc, argv);

    psb::monitor::MonitorConfig cfg = psb::monitor::MonitorConfig::defaults();
    if (optConfig->count() > 0 && !configPath.empty()) {
        auto loaded = psb::monitor::MonitorConfig::loadToml(configPath);
        if (!loaded.has_value()) {
            std::cerr << "Error: failed to load config file: " << configPath << "\n";
            return 1;
        }
        cfg = *loaded;
    }

    if (optPort->count() > 0) cfg.port = port;
    if (optSlave->count() > 0) cfg.slaveId = slaveId;
    if (optBaud->count() > 0) cfg.baudRate = baudRate;
    if (optBoard->count() > 0) cfg.boardName = boardName;
    if (optTopology->count() > 0) cfg.topologyPath = topologyPath;
    if (optDb->count() > 0) cfg.dbPath = dbPath;
    if (optRawRetention->count() > 0) cfg.rawRetentionDays = rawRetentionDays;
    if (optRollupRetention->count() > 0) cfg.rollupRetentionDays = rollupRetentionDays;
    if (optPoll->count() > 0) cfg.pollIntervalMs = pollMs;
    if (optStatic->count() > 0) cfg.staticDir = staticDir;
    if (optInfluxUrl->count() > 0) cfg.influxUrl = influxUrl;
    if (optInfluxOrg->count() > 0) cfg.influxOrg = influxOrg;
    if (optInfluxBucket->count() > 0) cfg.influxBucket = influxBucket;
    if (optInfluxToken->count() > 0) cfg.influxToken = influxToken;
    if (optInfluxBatch->count() > 0) cfg.influxBatchSize = influxBatch;
    if (optInfluxInterval->count() > 0) cfg.influxIntervalMs = influxIntervalMs;

    if (optListen->count() > 0) {
        if (!psb::monitor::MonitorConfig::parseListenAddress(listenSpec, cfg.listenHost, cfg.listenPort)) {
            std::cerr << "Error: invalid --listen address '" << listenSpec << "' (expected host:port)\n";
            return 1;
        }
    }

    std::string err;
    psb::monitor::TelemetryStore store;
    if (!store.open(cfg.dbPath, err)) {
        std::cerr << "Error: failed to open SQLite store '" << cfg.dbPath << "': " << err << "\n";
        return 1;
    }
    store.initRetentionDefaults({cfg.rawRetentionDays, cfg.rollupRetentionDays});

    psb::monitor::InProcessServiceBackend backend(cfg);
    if (!backend.init(err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    psb::monitor::InfluxSinkConfig influxCfg;
    influxCfg.url = cfg.influxUrl;
    influxCfg.org = cfg.influxOrg;
    influxCfg.bucket = cfg.influxBucket;
    influxCfg.token = cfg.influxToken;
    influxCfg.batchSize = cfg.influxBatchSize;
    influxCfg.intervalMs = cfg.influxIntervalMs;
    psb::monitor::InfluxPushSink influxSink(store, influxCfg);

    psb::monitor::MonitorHttpServer server(cfg, backend, store, &influxSink);

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    backend.start();
    if (!cfg.influxUrl.empty()) {
        influxSink.start();
    }
    if (!server.start()) {
        std::cerr << "Error: failed to start HTTP server on " << cfg.listenHost << ":" << cfg.listenPort << "\n";
        influxSink.stop();
        backend.stop();
        return 1;
    }

    std::cout << "psb-monitor " << TOOL_VERSION_STRING
              << " listening on http://" << cfg.listenHost << ":" << cfg.listenPort
              << " (db=" << cfg.dbPath << ")\n";

    auto runPeriodicPrune = [&]() {
        const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        std::optional<int64_t> maxChId;
        std::optional<int64_t> maxBdId;
        if (!cfg.influxUrl.empty()) {
            const auto cur = store.getSinkCursor(influxCfg.sinkName);
            maxChId = cur.lastSampleId;
            maxBdId = cur.lastBoardSampleId;
        }
        store.pruneOldData(nowMs, maxChId, maxBdId, true);
    };

    auto nextPruneAt = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!g_stopRequested) {
        if (std::chrono::steady_clock::now() >= nextPruneAt) {
            runPeriodicPrune();
            nextPruneAt = std::chrono::steady_clock::now() + std::chrono::seconds(3600);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "\nShutting down psb-monitor...\n";
    server.stop();
    influxSink.stop();
    backend.stop();
    store.close();
    return 0;
}
