// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_config.h"

#include <filesystem>
#include <set>
#include <toml++/toml.hpp>

namespace psb::gateway {

namespace {

std::optional<std::vector<std::string>> parseStringArray(toml::node_view<const toml::node> node) {
    const auto* arr = node.as_array();
    if (arr == nullptr) {
        return std::nullopt;
    }
    std::vector<std::string> out;
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        const auto s = item.value<std::string>();
        if (!s.has_value()) {
            return std::nullopt;
        }
        out.push_back(*s);
    }
    return out;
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
        if (!role.has_value() || role->empty() || !psb::svc::parseOperatorRole(*role).has_value()) {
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
    if (!psb::svc::isValidCredentialType(op.credentialType)) {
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

bool parseOperatorsArray(const toml::node* operatorNode,
                         GatewayConfig& cfg,
                         std::set<std::string>& seenIds) {
    if (operatorNode == nullptr) {
        return true;
    }
    const auto* operatorArray = operatorNode->as_array();
    if (operatorArray == nullptr) {
        return false;
    }
    for (const auto& item : *operatorArray) {
        const auto* operatorTable = item.as_table();
        if (operatorTable == nullptr) {
            return false;
        }
        auto op = parseOperator(*operatorTable);
        if (!op.has_value()) {
            return false;
        }
        if (!seenIds.insert(op->id).second) {
            return false;
        }
        cfg.operators.push_back(std::move(*op));
    }
    return true;
}

} // namespace

GatewayConfig GatewayConfig::defaults() { return {}; }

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
        cfg.staticRoot = tbl["static_dir"].value_or(cfg.staticRoot);
        cfg.requireApiKey = tbl["require_api_key"].value_or(cfg.requireApiKey);
        cfg.apiKey = tbl["api_key"].value_or(cfg.apiKey);
        cfg.allowWrites = tbl["allow_writes"].value_or(cfg.allowWrites);
        cfg.allowSharedWriteLease =
            tbl["allow_shared_write_lease"].value_or(cfg.allowSharedWriteLease);

        if (tbl.contains("cors_allow_origins")) {
            const auto origins = parseStringArray(tbl["cors_allow_origins"]);
            if (!origins.has_value()) {
                return std::nullopt;
            }
            cfg.corsAllowOrigins = *origins;
        }

        if (tbl.contains("listen")) {
            const auto* listenTbl = tbl["listen"].as_table();
            if (listenTbl == nullptr) {
                return std::nullopt;
            }
            cfg.listenHost = (*listenTbl)["host"].value_or(cfg.listenHost);
            cfg.listenPort = (*listenTbl)["port"].value_or(cfg.listenPort);
            cfg.staticRoot = (*listenTbl)["static_dir"].value_or(cfg.staticRoot);
            if (listenTbl->contains("cors_allow_origins")) {
                const auto origins = parseStringArray((*listenTbl)["cors_allow_origins"]);
                if (!origins.has_value()) {
                    return std::nullopt;
                }
                cfg.corsAllowOrigins = *origins;
            }
        }

        if (tbl.contains("upstream")) {
            const auto* upTbl = tbl["upstream"].as_table();
            if (upTbl == nullptr) {
                return std::nullopt;
            }
            cfg.upstreamTarget = (*upTbl)["target"].value_or(cfg.upstreamTarget);
            cfg.upstreamApiKey = (*upTbl)["api_key"].value_or(cfg.upstreamApiKey);
            cfg.upstreamUseTls = (*upTbl)["use_tls"].value_or(cfg.upstreamUseTls);
            cfg.upstreamTlsRootCerts =
                (*upTbl)["tls_root_certs"].value_or(cfg.upstreamTlsRootCerts);
            cfg.upstreamTlsCert = (*upTbl)["tls_cert"].value_or(cfg.upstreamTlsCert);
            cfg.upstreamTlsKey = (*upTbl)["tls_key"].value_or(cfg.upstreamTlsKey);
        }

        std::set<std::string> seenIds;
        if (tbl.contains("auth")) {
            const auto* authTbl = tbl["auth"].as_table();
            if (authTbl == nullptr) {
                return std::nullopt;
            }
            cfg.requireApiKey = (*authTbl)["require_api_key"].value_or(cfg.requireApiKey);
            cfg.apiKey = (*authTbl)["api_key"].value_or(cfg.apiKey);
            cfg.allowWrites = (*authTbl)["allow_writes"].value_or(cfg.allowWrites);
            cfg.allowSharedWriteLease =
                (*authTbl)["allow_shared_write_lease"].value_or(cfg.allowSharedWriteLease);
            if (!parseOperatorsArray(authTbl->get("operators"), cfg, seenIds)) {
                return std::nullopt;
            }
        }

        if (!parseOperatorsArray(tbl.get("operator"), cfg, seenIds) ||
            !parseOperatorsArray(tbl.get("operators"), cfg, seenIds)) {
            return std::nullopt;
        }

        if (cfg.listenHost.empty() || cfg.effectiveUpstreamTarget().empty()) {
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
