#pragma once

#include "operator_auth.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace psb::svc {

struct ServiceListenConfig {
    std::string unixSocket = "/run/psb/psb-svc.sock";
    uint32_t socketPermissions = 0660;
    std::string tcpListen;
    bool allowInsecureTcp = false;
    std::string tlsCert;
    std::string tlsKey;
    std::string tlsRootCerts;
    bool requireLocalAuth = false;
};

struct ServiceStorageConfig {
    std::string sqlitePath;
    int rawRetentionDays = 7;
    int rollupRetentionDays = 90;
    int pruneIntervalSec = 3600;
};

struct ServiceInfluxConfig {
    bool enabled = false;
    std::string url;
    std::string org = "jianwei";
    std::string bucket = "psb_test";
    std::string token;
    int batchSize = 500;
    int intervalMs = 2000;
    int requestTimeoutSec = 5;

    static std::optional<ServiceInfluxConfig> load(const std::string& path,
                                                   std::string* errorOut = nullptr);
    bool save(const std::string& path, std::string* errorOut = nullptr) const;
};

struct ServiceConfig {
    std::string instanceId = "default";
    std::string configPath = "/etc/psb/psb-svc.toml";
    std::string topologyPath = "/etc/psb/topology.toml";
    std::string socketPath = "/run/psb/psb-svc.sock";
    int pollIntervalMs = 1000;
    int pollFailureOfflineThreshold = 3;
    int connectTimeoutMs = 3000;
    int reconnectInitialBackoffMs = 1000;
    int reconnectMaxBackoffMs = 5000;
    size_t eventRingCapacity = 500;
    bool allowLocalMutatingOperations = false;
    bool allowRemoteMutatingOperations = false;
    OperatorAuthPolicy authPolicy;
    ServiceListenConfig listen;
    ServiceStorageConfig storage;
    ServiceInfluxConfig influx;

    static ServiceConfig defaults();
    static std::optional<ServiceConfig> load(const std::string& path);
};

} // namespace psb::svc
