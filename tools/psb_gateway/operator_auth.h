#pragma once

#include "gateway_config.h"

#include <string>
#include <vector>

namespace psb::gateway {

enum class CredentialType {
    Individual,
    Shared,
};

enum class OperatorRole {
    Viewer,
    Operator,
    Maintainer,
    Admin,
};

struct OperatorIdentity {
    std::string id;
    std::string displayName;
    CredentialType credentialType = CredentialType::Shared;
    std::vector<OperatorRole> roles;
};

struct OperatorAuthResult {
    bool authenticated = false;
    std::string reason;
    OperatorIdentity identity;
};

OperatorAuthResult authenticateOperator(const GatewayConfig& cfg, const std::string& apiKey);

bool hasRole(const OperatorIdentity& identity, OperatorRole role);
bool canRead(const OperatorIdentity& identity);
bool canWrite(const OperatorIdentity& identity);
bool canForceLease(const OperatorIdentity& identity);

const char* toString(CredentialType credentialType);
const char* toString(OperatorRole role);

} // namespace psb::gateway
