#include "service_config.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <toml++/toml.hpp>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace psb::svc {

namespace {

std::optional<std::vector<std::string>> parseOperatorRoles(toml::node_view<const toml::node> node) {
    const auto* rolesArr = node.as_array();
    if (rolesArr == nullptr || rolesArr->empty()) {
        return std::nullopt;
    }
    std::vector<std::string> roles;
    roles.reserve(rolesArr->size());
    for (const auto& roleNode : *rolesArr) {
        const auto role = roleNode.value<std::string>();
        if (!role.has_value() || role->empty() || !parseOperatorRole(*role).has_value()) {
            return std::nullopt;
        }
        roles.push_back(*role);
    }
    return roles;
}

std::optional<OperatorConfig> parseOperatorEntry(const toml::table& tbl) {
    OperatorConfig op;
    const auto id = tbl["id"].value<std::string>();
    if (!id.has_value() || id->empty()) {
        return std::nullopt;
    }
    op.id = *id;

    if (tbl.contains("display_name")) {
        const auto displayName = tbl["display_name"].value<std::string>();
        if (!displayName.has_value() || displayName->empty()) {
            return std::nullopt;
        }
        op.displayName = *displayName;
    } else {
        op.displayName = op.id;
    }

    if (tbl.contains("api_key")) {
        const auto key = tbl["api_key"].value<std::string>();
        if (!key.has_value() || key->empty()) {
            return std::nullopt;
        }
        op.apiKey = *key;
    }
    if (tbl.contains("api_key_hash")) {
        const auto hash = tbl["api_key_hash"].value<std::string>();
        if (!hash.has_value() || hash->empty()) {
            return std::nullopt;
        }
        op.apiKeyHash = *hash;
    }
    if (op.apiKey.empty() && op.apiKeyHash.empty()) {
        return std::nullopt;
    }
    if (!op.apiKey.empty() && !op.apiKeyHash.empty()) {
        return std::nullopt;
    }
    if (!op.apiKeyHash.empty() &&
        (op.apiKeyHash.rfind("sha256:", 0) != 0 || op.apiKeyHash.size() <= 7)) {
        return std::nullopt;
    }

    if (tbl.contains("credential_type")) {
        const auto ct = tbl["credential_type"].value<std::string>();
        if (!ct.has_value() || !isValidCredentialType(*ct)) {
            return std::nullopt;
        }
        op.credentialType = *ct;
    }

    const auto roles = parseOperatorRoles(tbl["roles"]);
    if (!roles.has_value()) {
        return std::nullopt;
    }
    op.roles = *roles;
    return op;
}

bool parseOperatorsArray(const toml::node* operatorsNode, OperatorAuthPolicy& authPolicy) {
    if (operatorsNode == nullptr) {
        return true;
    }
    const auto* arr = operatorsNode->as_array();
    if (arr == nullptr) {
        return false;
    }
    std::set<std::string> seenIds;
    for (const auto& op : authPolicy.operators) {
        seenIds.insert(op.id);
    }
    for (const auto& item : *arr) {
        const auto* opTbl = item.as_table();
        if (opTbl == nullptr) {
            return false;
        }
        auto op = parseOperatorEntry(*opTbl);
        if (!op.has_value()) {
            return false;
        }
        if (!seenIds.insert(op->id).second) {
            return false;
        }
        authPolicy.operators.push_back(std::move(*op));
    }
    return true;
}

bool parseAuthConfig(const toml::table& root, OperatorAuthPolicy& authPolicy) {
    if (root.contains("auth")) {
        const auto* authTbl = root["auth"].as_table();
        if (authTbl == nullptr) {
            return false;
        }
        if (authTbl->contains("require_api_key")) {
            const auto req = (*authTbl)["require_api_key"].value<bool>();
            if (!req.has_value()) {
                return false;
            }
            authPolicy.requireApiKey = *req;
        } else if (authTbl->contains("require_auth")) {
            const auto req = (*authTbl)["require_auth"].value<bool>();
            if (!req.has_value()) {
                return false;
            }
            authPolicy.requireApiKey = *req;
        }
        if (authTbl->contains("api_key")) {
            const auto key = (*authTbl)["api_key"].value<std::string>();
            if (!key.has_value()) {
                return false;
            }
            authPolicy.legacyApiKey = *key;
        }
        if (authTbl->contains("legacy_allow_writes")) {
            const auto allow = (*authTbl)["legacy_allow_writes"].value<bool>();
            if (!allow.has_value()) {
                return false;
            }
            authPolicy.legacyAllowWrites = *allow;
        }
        if (!parseOperatorsArray(authTbl->get("operators"), authPolicy)) {
            return false;
        }
    }

    if (!parseOperatorsArray(root.get("operators"), authPolicy)) {
        return false;
    }

    return true;
}

bool parseListenConfig(const toml::table& root,
                       const std::optional<std::string>& flatSocketPath,
                       ServiceConfig& cfg) {
    if (flatSocketPath.has_value()) {
        cfg.socketPath = *flatSocketPath;
        cfg.listen.unixSocket = *flatSocketPath;
    }

    if (!root.contains("listen")) {
        return true;
    }
    const auto* listenTbl = root["listen"].as_table();
    if (listenTbl == nullptr) {
        return false;
    }

    if (listenTbl->contains("unix_socket")) {
        const auto s = (*listenTbl)["unix_socket"].value<std::string>();
        if (!s.has_value()) {
            return false;
        }
        cfg.listen.unixSocket = *s;
        if (!s->empty()) {
            cfg.socketPath = *s;
        }
    }

    if (listenTbl->contains("socket_permissions")) {
        const toml::node* permNode = listenTbl->get("socket_permissions");
        if (const auto permInt = permNode->value<int64_t>(); permInt.has_value()) {
            if (*permInt < 0 || *permInt > 0777) {
                return false;
            }
            cfg.listen.socketPermissions = static_cast<uint32_t>(*permInt);
        } else if (const auto permStr = permNode->value<std::string>(); permStr.has_value()) {
            if (permStr->empty()) {
                return false;
            }
            char* end = nullptr;
            errno = 0;
            const unsigned long parsed = std::strtoul(permStr->c_str(), &end, 8);
            if (errno != 0 || end == permStr->c_str() || *end != '\0' || parsed > 0777UL) {
                return false;
            }
            cfg.listen.socketPermissions = static_cast<uint32_t>(parsed);
        } else {
            return false;
        }
    }

    if (listenTbl->contains("tcp_listen")) {
        const auto tcp = (*listenTbl)["tcp_listen"].value<std::string>();
        if (!tcp.has_value()) {
            return false;
        }
        cfg.listen.tcpListen = *tcp;
    }
    if (listenTbl->contains("allow_insecure_tcp")) {
        const auto v = (*listenTbl)["allow_insecure_tcp"].value<bool>();
        if (!v.has_value()) {
            return false;
        }
        cfg.listen.allowInsecureTcp = *v;
    }
    if (listenTbl->contains("tls_cert")) {
        const auto v = (*listenTbl)["tls_cert"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        cfg.listen.tlsCert = *v;
    }
    if (listenTbl->contains("tls_key")) {
        const auto v = (*listenTbl)["tls_key"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        cfg.listen.tlsKey = *v;
    }
    if (listenTbl->contains("tls_root_certs")) {
        const auto v = (*listenTbl)["tls_root_certs"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        cfg.listen.tlsRootCerts = *v;
    }
    if (listenTbl->contains("require_local_auth")) {
        const auto v = (*listenTbl)["require_local_auth"].value<bool>();
        if (!v.has_value()) {
            return false;
        }
        cfg.listen.requireLocalAuth = *v;
    }

    return true;
}

bool parseStorageConfig(const toml::table& root, ServiceStorageConfig& storage) {
    if (!root.contains("storage")) {
        return true;
    }
    const auto* tbl = root["storage"].as_table();
    if (tbl == nullptr) {
        return false;
    }
    if (tbl->contains("sqlite_path")) {
        const auto p = (*tbl)["sqlite_path"].value<std::string>();
        if (!p.has_value()) {
            return false;
        }
        storage.sqlitePath = *p;
    }
    if (tbl->contains("raw_retention_days")) {
        const auto v = (*tbl)["raw_retention_days"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        storage.rawRetentionDays = std::max(1, static_cast<int>(*v));
    }
    if (tbl->contains("rollup_retention_days")) {
        const auto v = (*tbl)["rollup_retention_days"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        storage.rollupRetentionDays = std::max(1, static_cast<int>(*v));
    }
    if (tbl->contains("prune_interval_sec")) {
        const auto v = (*tbl)["prune_interval_sec"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        storage.pruneIntervalSec = std::max(0, static_cast<int>(*v));
    }
    return true;
}

bool parseInfluxTable(const toml::table& tbl, ServiceInfluxConfig& influx) {
    if (tbl.contains("enabled")) {
        const auto v = tbl["enabled"].value<bool>();
        if (!v.has_value()) {
            return false;
        }
        influx.enabled = *v;
    }
    if (tbl.contains("url")) {
        const auto v = tbl["url"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        influx.url = *v;
    }
    if (tbl.contains("org")) {
        const auto v = tbl["org"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        influx.org = *v;
    }
    if (tbl.contains("bucket")) {
        const auto v = tbl["bucket"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        influx.bucket = *v;
    }
    if (tbl.contains("token")) {
        const auto v = tbl["token"].value<std::string>();
        if (!v.has_value()) {
            return false;
        }
        influx.token = *v;
    }
    if (tbl.contains("batch_size")) {
        const auto v = tbl["batch_size"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        influx.batchSize = std::max(1, static_cast<int>(*v));
    }
    if (tbl.contains("interval_ms")) {
        const auto v = tbl["interval_ms"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        influx.intervalMs = std::max(50, static_cast<int>(*v));
    }
    if (tbl.contains("request_timeout_sec")) {
        const auto v = tbl["request_timeout_sec"].value<int64_t>();
        if (!v.has_value()) {
            return false;
        }
        influx.requestTimeoutSec = std::max(1, static_cast<int>(*v));
    }
    return true;
}

bool parseInfluxConfig(const toml::table& root, ServiceInfluxConfig& influx) {
    if (!root.contains("influx")) {
        return true;
    }
    const auto* tbl = root["influx"].as_table();
    if (tbl == nullptr) {
        return false;
    }
    return parseInfluxTable(*tbl, influx);
}

} // namespace

std::optional<ServiceInfluxConfig> ServiceInfluxConfig::load(const std::string& path,
                                                             std::string* errorOut) {
    if (path.empty() || !std::filesystem::exists(path)) {
        return std::nullopt;
    }
    try {
        const toml::table root = toml::parse_file(path);
        ServiceInfluxConfig cfg;
        if (root.contains("influx")) {
            const auto* tbl = root["influx"].as_table();
            if (tbl == nullptr || !parseInfluxTable(*tbl, cfg)) {
                if (errorOut) {
                    *errorOut = "Invalid [influx] table in " + path;
                }
                return std::nullopt;
            }
        } else {
            if (!parseInfluxTable(root, cfg)) {
                if (errorOut) {
                    *errorOut = "Invalid influx fields in " + path;
                }
                return std::nullopt;
            }
        }
        return cfg;
    } catch (const std::exception& ex) {
        if (errorOut) {
            *errorOut = ex.what();
        }
        return std::nullopt;
    }
}

bool ServiceInfluxConfig::save(const std::string& path, std::string* errorOut) const {
    if (path.empty()) {
        if (errorOut) {
            *errorOut = "Influx config path is empty";
        }
        return false;
    }
    try {
        toml::table influxTbl;
        influxTbl.insert_or_assign("enabled", enabled);
        influxTbl.insert_or_assign("url", url);
        influxTbl.insert_or_assign("org", org);
        influxTbl.insert_or_assign("bucket", bucket);
        influxTbl.insert_or_assign("token", token);
        influxTbl.insert_or_assign("batch_size", std::max(1, batchSize));
        influxTbl.insert_or_assign("interval_ms", std::max(50, intervalMs));
        influxTbl.insert_or_assign("request_timeout_sec", std::max(1, requestTimeoutSec));

        toml::table root;
        root.insert_or_assign("influx", std::move(influxTbl));

        std::filesystem::path fsPath(path);
        if (fsPath.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(fsPath.parent_path(), ec);
        }

        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (errorOut) {
                *errorOut = "Failed to open " + path + " for writing";
            }
            return false;
        }
        ofs << "# PSB telemetry push configuration (InfluxDB v2)\n";
        ofs << root << "\n";
        ofs.flush();
        if (!ofs.good()) {
            if (errorOut) {
                *errorOut = "Failed to write " + path;
            }
            return false;
        }
        ofs.close();

#if !defined(_WIN32)
        // Protect stored API token with owner-only read/write permissions.
        (void)::chmod(path.c_str(), 0600);
#endif
        return true;
    } catch (const std::exception& ex) {
        if (errorOut) {
            *errorOut = ex.what();
        }
        return false;
    }
}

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
        std::optional<std::string> flatSocketPath;
        if (tbl.contains("socket_path")) {
            const auto sp = tbl["socket_path"].value<std::string>();
            if (!sp.has_value()) {
                return std::nullopt;
            }
            flatSocketPath = *sp;
        }
        cfg.pollIntervalMs = tbl["poll_interval_ms"].value_or(cfg.pollIntervalMs);
        cfg.pollFailureOfflineThreshold =
            tbl["poll_failure_offline_threshold"].value_or(cfg.pollFailureOfflineThreshold);
        cfg.connectTimeoutMs = tbl["connect_timeout_ms"].value_or(cfg.connectTimeoutMs);
        cfg.reconnectInitialBackoffMs =
            tbl["reconnect_initial_backoff_ms"].value_or(cfg.reconnectInitialBackoffMs);
        cfg.reconnectMaxBackoffMs =
            tbl["reconnect_max_backoff_ms"].value_or(cfg.reconnectMaxBackoffMs);
        cfg.eventRingCapacity = static_cast<size_t>(
            tbl["event_ring_capacity"].value_or(static_cast<int64_t>(cfg.eventRingCapacity)));
        cfg.allowLocalMutatingOperations =
            tbl["allow_local_mutating_operations"].value_or(cfg.allowLocalMutatingOperations);
        cfg.allowRemoteMutatingOperations =
            tbl["allow_remote_mutating_operations"].value_or(cfg.allowRemoteMutatingOperations);

        if (cfg.pollIntervalMs < 100) {
            cfg.pollIntervalMs = 100;
        }
        if (cfg.pollFailureOfflineThreshold < 1) {
            cfg.pollFailureOfflineThreshold = 1;
        }
        if (cfg.connectTimeoutMs < 100) {
            cfg.connectTimeoutMs = 100;
        }
        if (cfg.reconnectInitialBackoffMs < 50) {
            cfg.reconnectInitialBackoffMs = 50;
        }
        if (cfg.reconnectMaxBackoffMs < cfg.reconnectInitialBackoffMs) {
            cfg.reconnectMaxBackoffMs = cfg.reconnectInitialBackoffMs;
        }
        if (cfg.eventRingCapacity < 1) {
            cfg.eventRingCapacity = 1;
        }
        if (!parseListenConfig(tbl, flatSocketPath, cfg)) {
            return std::nullopt;
        }
        if (cfg.instanceId.empty() || cfg.topologyPath.empty() ||
            (cfg.listen.unixSocket.empty() && cfg.listen.tcpListen.empty()) ||
            (flatSocketPath.has_value() && flatSocketPath->empty() && cfg.listen.tcpListen.empty())) {
            return std::nullopt;
        }
        if (!parseAuthConfig(tbl, cfg.authPolicy) ||
            !parseStorageConfig(tbl, cfg.storage) ||
            !parseInfluxConfig(tbl, cfg.influx)) {
            return std::nullopt;
        }

        return cfg;
    } catch (const toml::parse_error&) {
        return std::nullopt;
    }
}

} // namespace psb::svc
