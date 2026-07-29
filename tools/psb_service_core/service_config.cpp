#include "service_config.h"

#include <filesystem>
#include <toml++/toml.hpp>

namespace psb::svc {

ServiceConfig ServiceConfig::defaults() {
    return {};
}

std::optional<ServiceConfig> ServiceConfig::load(const std::string& path) {
    ServiceConfig cfg = ServiceConfig::defaults();
    cfg.configPath = path;

    if (!std::filesystem::exists(path)) {
        return cfg;
    }

    try {
        auto tbl = toml::parse_file(path);
        cfg.instanceId = tbl["instance_id"].value_or(cfg.instanceId);
        cfg.topologyPath = tbl["topology_path"].value_or(cfg.topologyPath);
        cfg.socketPath = tbl["socket_path"].value_or(cfg.socketPath);
        cfg.pollIntervalMs = tbl["poll_interval_ms"].value_or(cfg.pollIntervalMs);
        cfg.pollTimeoutMs = tbl["poll_timeout_ms"].value_or(cfg.pollTimeoutMs);
        cfg.pollFailureOfflineThreshold =
            tbl["poll_failure_offline_threshold"].value_or(cfg.pollFailureOfflineThreshold);
        cfg.connectTimeoutMs = tbl["connect_timeout_ms"].value_or(cfg.connectTimeoutMs);
        cfg.eventRingCapacity = static_cast<size_t>(
            tbl["event_ring_capacity"].value_or(static_cast<int64_t>(cfg.eventRingCapacity)));
        cfg.allowLocalMutatingOperations =
            tbl["allow_local_mutating_operations"].value_or(cfg.allowLocalMutatingOperations);
        cfg.allowRemoteMutatingOperations =
            tbl["allow_remote_mutating_operations"].value_or(cfg.allowRemoteMutatingOperations);

        if (cfg.pollIntervalMs < 100) {
            cfg.pollIntervalMs = 100;
        }
        if (cfg.pollTimeoutMs < 100) {
            cfg.pollTimeoutMs = 100;
        }
        if (cfg.pollFailureOfflineThreshold < 1) {
            cfg.pollFailureOfflineThreshold = 1;
        }
        if (cfg.connectTimeoutMs < 100) {
            cfg.connectTimeoutMs = 100;
        }
        if (cfg.eventRingCapacity < 1) {
            cfg.eventRingCapacity = 1;
        }
        if (cfg.instanceId.empty()) {
            return std::nullopt;
        }

        return cfg;
    } catch (const toml::parse_error&) {
        return std::nullopt;
    }
}

} // namespace psb::svc
