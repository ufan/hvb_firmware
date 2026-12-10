#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <optional>
#include <string>
#include <vector>

namespace psb::svc {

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

struct OperatorConfig {
    std::string id;
    std::string displayName;
    std::string apiKey;
    std::string apiKeyHash;
    std::string credentialType = "individual";
    std::vector<std::string> roles;
};

struct OperatorIdentity {
    std::string id;
    std::string displayName;
    CredentialType credentialType = CredentialType::Shared;
    std::vector<OperatorRole> roles;
};

struct OperatorAuthPolicy {
    bool requireApiKey = true;
    std::string legacyApiKey;
    bool legacyAllowWrites = false;
    std::vector<OperatorConfig> operators;
};

struct OperatorAuthResult {
    bool authenticated = false;
    std::string reason;
    OperatorIdentity identity;
};

OperatorAuthResult authenticateApiKey(const OperatorAuthPolicy& policy, const std::string& apiKey);

bool hasRole(const OperatorIdentity& identity, OperatorRole role);
bool canRead(const OperatorIdentity& identity);
bool canWrite(const OperatorIdentity& identity);
bool canForceLease(const OperatorIdentity& identity);

std::optional<OperatorRole> parseOperatorRole(const std::string& value);
bool isValidCredentialType(const std::string& value);
const char* toString(CredentialType credentialType);
const char* toString(OperatorRole role);

} // namespace psb::svc
