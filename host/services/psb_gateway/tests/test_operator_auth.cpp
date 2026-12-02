#include "operator_auth.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("OperatorAuth - authenticates sha256 hashed operator api key", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    psb::gateway::OperatorConfig op;
    op.id = "bench";
    op.displayName = "Bench Operator";
    op.apiKeyHash = "sha256:2bb80d537b1da3e38bd30361aa855686bde0eacd7162fef6a25fe97bf527a25b";
    op.credentialType = "individual";
    op.roles = {"operator"};
    cfg.operators.push_back(op);

    const auto result = psb::gateway::authenticateOperator(cfg, "secret");

    REQUIRE(result.authenticated);
    CHECK(result.identity.id == "bench");
    CHECK(result.identity.credentialType == psb::gateway::CredentialType::Individual);
    CHECK(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Operator));
    CHECK(psb::gateway::canWrite(result.identity));

    const auto wrong = psb::gateway::authenticateOperator(cfg, "wrong");
    CHECK_FALSE(wrong.authenticated);
}

TEST_CASE("OperatorAuth - authenticates legacy api key as shared operator when writes allowed", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.apiKey = "legacy";
    cfg.allowWrites = true;

    const auto result = psb::gateway::authenticateOperator(cfg, "legacy");

    REQUIRE(result.authenticated);
    CHECK(result.identity.id == "legacy-api-key");
    CHECK(result.identity.displayName == "Legacy API Key");
    CHECK(result.identity.credentialType == psb::gateway::CredentialType::Shared);
    CHECK(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Operator));
    CHECK(psb::gateway::canWrite(result.identity));
}

TEST_CASE("OperatorAuth - disabled api key requirement returns anonymous shared viewer", "[operator_auth]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.requireApiKey = false;

    const auto result = psb::gateway::authenticateOperator(cfg, "");

    REQUIRE(result.authenticated);
    CHECK(result.identity.id == "anonymous");
    CHECK(result.identity.displayName == "Anonymous");
    CHECK(result.identity.credentialType == psb::gateway::CredentialType::Shared);
    CHECK(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Viewer));
    CHECK_FALSE(psb::gateway::hasRole(result.identity, psb::gateway::OperatorRole::Operator));
    CHECK(psb::gateway::canRead(result.identity));
    CHECK_FALSE(psb::gateway::canWrite(result.identity));
}
