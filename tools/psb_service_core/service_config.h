#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace psb::svc {

struct ServiceConfig {
    std::string instanceId = "default";
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyPath = "/etc/psb/topology.toml";
    std::string socketPath = "/run/psb/psb-svc.sock";
    int pollIntervalMs = 1000;
    int pollTimeoutMs = 300;
    int pollFailureOfflineThreshold = 1;
    int connectTimeoutMs = 3000;
    size_t eventRingCapacity = 500;
    bool allowLocalMutatingOperations = false;
    bool allowRemoteMutatingOperations = false;

    static ServiceConfig defaults();
    static std::optional<ServiceConfig> load(const std::string& path);
};

} // namespace psb::svc
