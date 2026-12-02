#include "gateway_config.h"

#include <filesystem>
#include <set>
#include <toml++/toml.hpp>

namespace psb::gateway {

namespace {

bool validCredentialType(const std::string& value) {
    return value == "individual" || value == "shared";
}

bool validRole(const std::string& value) {
    return value == "viewer" || value == "operator" || value == "maintainer" || value == "admin";
}

std::optional<std::vector<std::string>> parseRoles(toml::node_view<const toml::node> node) {
    const auto* rolesArray = node.as_array();
    if (rolesArray == nullptr || rolesArray->empty()) {
        return std::nullopt;
    }

    std::vector<std::string> roles;
    roles.reserve(rolesArray->size());
    for (const auto& roleNode : *rolesArray) {
        const auto role = roleNode.value<std::string>();
        if (!role.has_value() || role->empty() || !validRole(*role)) {
            return std::nullopt;
        }
        roles.push_back(*role);
    }
    return roles;
}

std::optional<OperatorConfig> parseOperator(const toml::table& tbl) {
    OperatorConfig op;
    op.id = tbl["id"].value_or("");
    op.displayName = tbl["display_name"].value_or("");
    op.apiKey = tbl["api_key"].value_or("");
    op.apiKeyHash = tbl["api_key_hash"].value_or("");
    const auto credentialType = tbl["credential_type"].value<std::string>();
    if (!credentialType.has_value()) {
        return std::nullopt;
    }
    op.credentialType = *credentialType;

    const auto roles = parseRoles(tbl["roles"]);
    if (!roles.has_value()) {
        return std::nullopt;
    }
    op.roles = *roles;

    if (op.id.empty() || op.displayName.empty() || op.credentialType.empty()) {
        return std::nullopt;
    }
    if (!validCredentialType(op.credentialType)) {
        return std::nullopt;
    }
    if (!op.apiKey.empty() && !op.apiKeyHash.empty()) {
        return std::nullopt;
    }
    if (op.apiKey.empty() && op.apiKeyHash.empty()) {
        return std::nullopt;
    }
    return op;
}

bool parseOperators(const toml::table& tbl, GatewayConfig& cfg) {
    const auto& operatorNode = tbl["operator"];
    if (!operatorNode) {
        return true;
    }

    const auto* operatorArray = operatorNode.as_array();
    if (operatorArray == nullptr) {
        return false;
    }

    std::set<std::string> ids;
    for (const auto& item : *operatorArray) {
        const auto* operatorTable = item.as_table();
        if (operatorTable == nullptr) {
            return false;
        }

        auto op = parseOperator(*operatorTable);
        if (!op.has_value()) {
            return false;
        }
        if (!ids.insert(op->id).second) {
            return false;
        }
        cfg.operators.push_back(std::move(*op));
    }
    return true;
}

} // namespace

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
        cfg.allowSharedWriteLease = tbl["allow_shared_write_lease"].value_or(cfg.allowSharedWriteLease);

        if (cfg.listenHost.empty() || cfg.serviceSocketPath.empty()) {
            return std::nullopt;
        }
        if (cfg.listenPort < 1 || cfg.listenPort > 65535) {
            return std::nullopt;
        }
        if (!parseOperators(tbl, cfg)) {
            return std::nullopt;
        }
        return cfg;
    } catch (const toml::parse_error&) {
        return std::nullopt;
    }
}

} // namespace psb::gateway
