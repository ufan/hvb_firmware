#include "operator_auth.h"

#include <openssl/sha.h>

#include <array>
#include <iomanip>
#include <optional>
#include <sstream>

namespace psb::gateway {

namespace {

constexpr const char* kSha256Prefix = "sha256:";

bool constantTimeEquals(const std::string& lhs, const std::string& rhs) {
    const auto maxSize = lhs.size() > rhs.size() ? lhs.size() : rhs.size();
    size_t diff = lhs.size() ^ rhs.size();
    for (size_t i = 0; i < maxSize; ++i) {
        const auto lhsChar = i < lhs.size() ? static_cast<unsigned char>(lhs[i]) : 0;
        const auto rhsChar = i < rhs.size() ? static_cast<unsigned char>(rhs[i]) : 0;
        diff |= lhsChar ^ rhsChar;
    }
    return diff == 0;
}

std::string sha256Hash(const std::string& value) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data());

    std::ostringstream out;
    out << kSha256Prefix << std::hex << std::setfill('0');
    for (const auto byte : digest) {
        out << std::setw(2) << static_cast<int>(byte);
    }
    return out.str();
}

bool matchesOperatorKey(const OperatorConfig& op, const std::string& apiKey) {
    if (!op.apiKey.empty()) {
        return constantTimeEquals(op.apiKey, apiKey);
    }
    if (op.apiKeyHash.rfind(kSha256Prefix, 0) == 0) {
        return constantTimeEquals(op.apiKeyHash, sha256Hash(apiKey));
    }
    return false;
}

CredentialType parseCredentialType(const std::string& value) {
    if (value == "individual") {
        return CredentialType::Individual;
    }
    return CredentialType::Shared;
}

std::optional<OperatorRole> parseRole(const std::string& value) {
    if (value == "viewer") {
        return OperatorRole::Viewer;
    }
    if (value == "operator") {
        return OperatorRole::Operator;
    }
    if (value == "maintainer") {
        return OperatorRole::Maintainer;
    }
    if (value == "admin") {
        return OperatorRole::Admin;
    }
    return std::nullopt;
}

std::vector<OperatorRole> parseRoles(const std::vector<std::string>& values) {
    std::vector<OperatorRole> roles;
    roles.reserve(values.size());
    for (const auto& value : values) {
        const auto role = parseRole(value);
        if (role.has_value()) {
            roles.push_back(*role);
        }
    }
    return roles;
}

OperatorIdentity identityFromOperator(const OperatorConfig& op) {
    OperatorIdentity identity;
    identity.id = op.id;
    identity.displayName = op.displayName;
    identity.credentialType = parseCredentialType(op.credentialType);
    identity.roles = parseRoles(op.roles);
    return identity;
}

OperatorAuthResult unauthorized() {
    OperatorAuthResult result;
    result.reason = "unauthorized";
    return result;
}

} // namespace

OperatorAuthResult authenticateOperator(const GatewayConfig& cfg, const std::string& apiKey) {
    if (!cfg.requireApiKey) {
        OperatorAuthResult result;
        result.authenticated = true;
        result.identity.id = "anonymous";
        result.identity.displayName = "Anonymous";
        result.identity.credentialType = CredentialType::Shared;
        result.identity.roles = {OperatorRole::Viewer};
        return result;
    }

    if (!cfg.operators.empty()) {
        for (const auto& op : cfg.operators) {
            if (matchesOperatorKey(op, apiKey)) {
                OperatorAuthResult result;
                result.authenticated = true;
                result.identity = identityFromOperator(op);
                return result;
            }
        }
        return unauthorized();
    }

    if (!cfg.apiKey.empty() && constantTimeEquals(cfg.apiKey, apiKey)) {
        OperatorAuthResult result;
        result.authenticated = true;
        result.identity.id = "legacy-api-key";
        result.identity.displayName = "Legacy API Key";
        result.identity.credentialType = CredentialType::Shared;
        result.identity.roles = {cfg.allowWrites ? OperatorRole::Operator : OperatorRole::Viewer};
        return result;
    }

    return unauthorized();
}

bool hasRole(const OperatorIdentity& identity, OperatorRole role) {
    for (const auto candidate : identity.roles) {
        if (candidate == role) {
            return true;
        }
    }
    return false;
}

bool canRead(const OperatorIdentity& identity) {
    return hasRole(identity, OperatorRole::Viewer) ||
           hasRole(identity, OperatorRole::Operator) ||
           hasRole(identity, OperatorRole::Maintainer) ||
           hasRole(identity, OperatorRole::Admin);
}

bool canWrite(const OperatorIdentity& identity) {
    return hasRole(identity, OperatorRole::Operator) ||
           hasRole(identity, OperatorRole::Maintainer) ||
           hasRole(identity, OperatorRole::Admin);
}

bool canForceLease(const OperatorIdentity& identity) {
    return hasRole(identity, OperatorRole::Admin);
}

const char* toString(CredentialType credentialType) {
    switch (credentialType) {
    case CredentialType::Individual:
        return "individual";
    case CredentialType::Shared:
        return "shared";
    }
    return "shared";
}

const char* toString(OperatorRole role) {
    switch (role) {
    case OperatorRole::Viewer:
        return "viewer";
    case OperatorRole::Operator:
        return "operator";
    case OperatorRole::Maintainer:
        return "maintainer";
    case OperatorRole::Admin:
        return "admin";
    }
    return "viewer";
}

} // namespace psb::gateway
