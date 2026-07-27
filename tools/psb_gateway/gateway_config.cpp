#include "gateway_config.h"

#include <filesystem>
#include <toml++/toml.hpp>

namespace psb::gateway {

GatewayConfig GatewayConfig::defaults() {
    return {};
}

std::optional<GatewayConfig> GatewayConfig::load(const std::string& path) {
    GatewayConfig cfg = GatewayConfig::defaults();

    if (!std::filesystem::exists(path)) {
        return cfg;
    }

    try {
        const auto tbl = toml::parse_file(path);
        cfg.listenHost = tbl["listen_host"].value_or(cfg.listenHost);
        cfg.listenPort = tbl["listen_port"].value_or(cfg.listenPort);
        cfg.serviceSocketPath = tbl["service_socket_path"].value_or(cfg.serviceSocketPath);
        cfg.staticRoot = tbl["static_root"].value_or(cfg.staticRoot);
        cfg.requireApiKey = tbl["require_api_key"].value_or(cfg.requireApiKey);
        cfg.apiKey = tbl["api_key"].value_or(cfg.apiKey);
        cfg.allowWrites = tbl["allow_writes"].value_or(cfg.allowWrites);

        if (cfg.listenHost.empty() || cfg.serviceSocketPath.empty()) {
            return std::nullopt;
        }
        if (cfg.listenPort < 1 || cfg.listenPort > 65535) {
            return std::nullopt;
        }
        return cfg;
    } catch (const toml::parse_error&) {
        return std::nullopt;
    }
}

} // namespace psb::gateway
