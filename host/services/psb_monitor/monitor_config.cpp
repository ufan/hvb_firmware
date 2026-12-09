// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "monitor_config.h"

#include <toml++/toml.hpp>

#include <filesystem>
#include <stdexcept>

namespace psb::monitor {

MonitorConfig MonitorConfig::defaults() {
    return MonitorConfig{};
}

bool MonitorConfig::parseListenAddress(const std::string& spec, std::string& host, int& port) {
    if (spec.empty()) {
        return false;
    }
    const auto colon = spec.rfind(':');
    if (colon == std::string::npos) {
        return false;
    }
    const std::string hostPart = spec.substr(0, colon);
    const std::string portPart = spec.substr(colon + 1);
    if (portPart.empty()) {
        return false;
    }
    try {
        int parsedPort = std::stoi(portPart);
        if (parsedPort < 1 || parsedPort > 65535) {
            return false;
        }
        host = hostPart.empty() ? "0.0.0.0" : hostPart;
        port = parsedPort;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::optional<MonitorConfig> MonitorConfig::loadToml(const std::string& path) {
    if (path.empty() || !std::filesystem::exists(path)) {
        return std::nullopt;
    }
    try {
        auto tbl = toml::parse_file(path);
        MonitorConfig cfg = defaults();
        cfg.configPath = path;

        if (auto v = tbl["port"].value<std::string>()) cfg.port = *v;
        if (auto v = tbl["slave"].value<int64_t>()) cfg.slaveId = static_cast<int>(*v);
        if (auto v = tbl["slave_id"].value<int64_t>()) cfg.slaveId = static_cast<int>(*v);
        if (auto v = tbl["baud"].value<int64_t>()) cfg.baudRate = static_cast<int>(*v);
        if (auto v = tbl["baud_rate"].value<int64_t>()) cfg.baudRate = static_cast<int>(*v);
        if (auto v = tbl["board"].value<std::string>()) cfg.boardName = *v;
        if (auto v = tbl["board_id"].value<std::string>()) cfg.boardName = *v;
        if (auto v = tbl["topology"].value<std::string>()) cfg.topologyPath = *v;
        if (auto v = tbl["topology_path"].value<std::string>()) cfg.topologyPath = *v;
        if (auto v = tbl["db"].value<std::string>()) cfg.dbPath = *v;
        if (auto v = tbl["db_path"].value<std::string>()) cfg.dbPath = *v;
        if (auto v = tbl["poll_ms"].value<int64_t>()) cfg.pollIntervalMs = static_cast<int>(*v);
        if (auto v = tbl["poll_interval_ms"].value<int64_t>()) cfg.pollIntervalMs = static_cast<int>(*v);
        if (auto v = tbl["static_dir"].value<std::string>()) cfg.staticDir = *v;

        if (auto listen = tbl["listen"].value<std::string>()) {
            std::string h;
            int p = 0;
            if (parseListenAddress(*listen, h, p)) {
                cfg.listenHost = h;
                cfg.listenPort = p;
            }
        }
        if (auto v = tbl["listen_host"].value<std::string>()) cfg.listenHost = *v;
        if (auto v = tbl["listen_port"].value<int64_t>()) cfg.listenPort = static_cast<int>(*v);

        if (auto storage = tbl["storage"].as_table()) {
            if (auto v = (*storage)["raw_retention_days"].value<int64_t>()) {
                cfg.rawRetentionDays = static_cast<int>(*v);
            }
            if (auto v = (*storage)["rollup_retention_days"].value<int64_t>()) {
                cfg.rollupRetentionDays = static_cast<int>(*v);
            }
        }
        if (auto v = tbl["raw_retention_days"].value<int64_t>()) cfg.rawRetentionDays = static_cast<int>(*v);
        if (auto v = tbl["rollup_retention_days"].value<int64_t>()) cfg.rollupRetentionDays = static_cast<int>(*v);

        if (auto influx = tbl["influx"].as_table()) {
            if (auto v = (*influx)["url"].value<std::string>()) cfg.influxUrl = *v;
            if (auto v = (*influx)["org"].value<std::string>()) cfg.influxOrg = *v;
            if (auto v = (*influx)["bucket"].value<std::string>()) cfg.influxBucket = *v;
            if (auto v = (*influx)["token"].value<std::string>()) cfg.influxToken = *v;
            if (auto v = (*influx)["batch_size"].value<int64_t>()) cfg.influxBatchSize = static_cast<int>(*v);
            if (auto v = (*influx)["interval_ms"].value<int64_t>()) cfg.influxIntervalMs = static_cast<int>(*v);
        }
        if (auto v = tbl["influx_url"].value<std::string>()) cfg.influxUrl = *v;
        if (auto v = tbl["influx_org"].value<std::string>()) cfg.influxOrg = *v;
        if (auto v = tbl["influx_bucket"].value<std::string>()) cfg.influxBucket = *v;
        if (auto v = tbl["influx_token"].value<std::string>()) cfg.influxToken = *v;
        if (auto v = tbl["influx_batch"].value<int64_t>()) cfg.influxBatchSize = static_cast<int>(*v);
        if (auto v = tbl["influx_batch_size"].value<int64_t>()) cfg.influxBatchSize = static_cast<int>(*v);
        if (auto v = tbl["influx_interval_ms"].value<int64_t>()) cfg.influxIntervalMs = static_cast<int>(*v);

        return cfg;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

psb::TopologyConfig MonitorConfig::synthesizeSingleBoardTopology(const MonitorConfig& cfg) {
    const std::string name = cfg.boardName.empty() ? "jw_hvb" : cfg.boardName;
    return psb::TopologyConfig::singleBoard(cfg.port, cfg.baudRate, cfg.slaveId, name);
}

std::string MonitorConfig::resolveTopologyPath(const MonitorConfig& cfg) {
    if (!cfg.topologyPath.empty()) {
        return cfg.topologyPath;
    }
    const std::filesystem::path dbFs(cfg.dbPath.empty() ? "./psb_monitor.sqlite" : cfg.dbPath);
    std::filesystem::path dir = dbFs.parent_path();
    if (dir.empty()) {
        dir = ".";
    }
    const std::string stem = dbFs.stem().string();
    if (stem.empty() || stem == "psb_monitor") {
        return (dir / "topology.toml").string();
    }
    return (dir / (stem + ".topology.toml")).string();
}

} // namespace psb::monitor
