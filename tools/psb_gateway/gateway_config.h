#pragma once

#include <optional>
#include <string>

namespace psb::gateway {

struct GatewayConfig {
    std::string listenHost = "127.0.0.1";
    int listenPort = 8080;
    std::string serviceSocketPath = "/run/psb/psb-svc.sock";
    std::string staticRoot;
    bool requireApiKey = true;
    std::string apiKey;
    bool allowWrites = false;

    static GatewayConfig defaults();
    static std::optional<GatewayConfig> load(const std::string& path);
};

} // namespace psb::gateway
