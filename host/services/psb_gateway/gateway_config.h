#pragma once

#include <optional>
#include <string>
#include <vector>

namespace psb::gateway {

struct OperatorConfig {
    std::string id;
    std::string displayName;
    std::string apiKey;
    std::string apiKeyHash;
    std::string credentialType = "individual";
    std::vector<std::string> roles;
};

struct GatewayConfig {
    std::string listenHost = "127.0.0.1";
    int listenPort = 8080;
    std::string serviceSocketPath = "/run/psb/psb-svc.sock";
    std::string staticRoot;
    bool requireApiKey = true;
    std::string apiKey;
    bool allowWrites = false;
    bool allowSharedWriteLease = false;
    std::vector<OperatorConfig> operators;

    static GatewayConfig defaults();
    static std::optional<GatewayConfig> load(const std::string& path);
};

} // namespace psb::gateway
