#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "topology_config.h"

#include <optional>
#include <string>

namespace psb::monitor {

struct MonitorConfig {
    std::string configPath;

    // Single-board quick-start options (used when topologyPath is empty)
    std::string port;
    int slaveId = 1;
    int baudRate = 115200;
    std::string boardName = "jw_hvb";

    // Multi-board topology file (takes precedence over --port when set)
    std::string topologyPath;

    // HTTP listener
    std::string listenHost = "0.0.0.0";
    int listenPort = 8080;

    // Local SQLite WAL telemetry database
    std::string dbPath = "./psb_monitor.sqlite";
    int rawRetentionDays = 7;     // 0 = unlimited (1 Hz channel_samples & board_samples)
    int rollupRetentionDays = 90; // 0 = unlimited (channel_rollup_1m & service_events)

    // Polling & static override
    int pollIntervalMs = 1000;
    std::string staticDir;

    // Optional InfluxDB v2 remote push sink
    std::string influxUrl;
    std::string influxOrg = "jianwei";
    std::string influxBucket = "psb_test";
    std::string influxToken;
    int influxBatchSize = 500;
    int influxIntervalMs = 2000;

    static MonitorConfig defaults();
    static std::optional<MonitorConfig> loadToml(const std::string& path);
    static bool parseListenAddress(const std::string& spec, std::string& host, int& port);
    static psb::TopologyConfig synthesizeSingleBoardTopology(const MonitorConfig& cfg);
    static std::string resolveTopologyPath(const MonitorConfig& cfg);
};

} // namespace psb::monitor
