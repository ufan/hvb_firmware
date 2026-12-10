// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "operator_auth.h"
#include "sha256.h"

namespace psb::svc {
namespace {

constexpr const char* kSha256Prefix = "sha256:";

bool matchesOperatorKey(const OperatorConfig& op, const std::string& apiKey) {
    if (!op.apiKey.empty()) {
        return constantTimeEquals(op.apiKey, apiKey);
    }
    if (op.apiKeyHash.rfind(kSha256Prefix, 0) == 0) {
        return constantTimeEquals(op.apiKeyHash, formatSha256Prefixed(apiKey));
    }
    return false;
}

CredentialType parseCredentialType(const std::string& value) {
    if (value == "individual") {
        return CredentialType::Individual;
    }
    return CredentialType::Shared;
}

std::vector<OperatorRole> parseRoles(const std::vector<std::string>& values) {
    std::vector<OperatorRole> roles;
    roles.reserve(values.size());
    for (const auto& value : values) {
        if (const auto role = parseOperatorRole(value)) {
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

bool isValidCredentialType(const std::string& value) {
    return value == "individual" || value == "shared";
}

std::optional<OperatorRole> parseOperatorRole(const std::string& value) {
    if (value == "viewer") return OperatorRole::Viewer;
    if (value == "operator") return OperatorRole::Operator;
    if (value == "maintainer") return OperatorRole::Maintainer;
    if (value == "admin") return OperatorRole::Admin;
    return std::nullopt;
}

OperatorAuthResult authenticateApiKey(const OperatorAuthPolicy& policy, const std::string& apiKey) {
    if (!policy.requireApiKey) {
        OperatorAuthResult result;
        result.authenticated = true;
        result.identity.id = "anonymous";
        result.identity.displayName = "Anonymous";
        result.identity.credentialType = CredentialType::Shared;
        result.identity.roles = {OperatorRole::Viewer};
        return result;
    }

    if (!policy.operators.empty()) {
        for (const auto& op : policy.operators) {
            if (matchesOperatorKey(op, apiKey)) {
                OperatorAuthResult result;
                result.authenticated = true;
                result.identity = identityFromOperator(op);
                return result;
            }
        }
        return unauthorized();
    }

    if (!policy.legacyApiKey.empty() && constantTimeEquals(policy.legacyApiKey, apiKey)) {
        OperatorAuthResult result;
        result.authenticated = true;
        result.identity.id = "legacy-api-key";
        result.identity.displayName = "Legacy API Key";
        result.identity.credentialType = CredentialType::Shared;
        result.identity.roles = {policy.legacyAllowWrites ? OperatorRole::Operator : OperatorRole::Viewer};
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
    case CredentialType::Individual: return "individual";
    case CredentialType::Shared:     return "shared";
    }
    return "shared";
}

const char* toString(OperatorRole role) {
    switch (role) {
    case OperatorRole::Viewer:     return "viewer";
    case OperatorRole::Operator:   return "operator";
    case OperatorRole::Maintainer: return "maintainer";
    case OperatorRole::Admin:      return "admin";
    }
    return "viewer";
}

} // namespace psb::svc
