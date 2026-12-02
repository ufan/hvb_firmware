#include "gateway_server.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("GatewayServer - topology writes are deferred and calibration is permanently rejected", "[gateway_server]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.requireApiKey = false;
    cfg.allowWrites = false;

    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock")
              .body.find("permanently unsupported") != std::string::npos);
    CHECK(psb::gateway::classifyUnsupportedPath("PUT", "/api/topology").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("PUT", "/api/topology").body.find("deferred") !=
          std::string::npos);
}

TEST_CASE("GatewayServer - parses allowed board and output write routes", "[gateway_server]") {
    const auto connect = psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/connect");
    REQUIRE(connect.has_value());
    CHECK(connect->kind == psb::gateway::GatewayWriteKind::ConnectBoard);
    CHECK(connect->boardId == "hv1");

    const auto output =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/channels/2/output/kill");
    REQUIRE(output.has_value());
    CHECK(output->kind == psb::gateway::GatewayWriteKind::OutputAction);
    CHECK(output->boardId == "hv1");
    CHECK(output->channelIndex == 2);
    CHECK(output->outputAction == psb::OutputAction::DisableImmediate);

    const auto mode = psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/mode/automatic");
    REQUIRE(mode.has_value());
    CHECK(mode->kind == psb::gateway::GatewayWriteKind::SetOperatingMode);
    CHECK(mode->boardId == "hv1");
    CHECK(mode->operatingMode == psb::OpMode::Automatic);

    const auto extEnvInterval =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/ext-env/poll-interval");
    REQUIRE(extEnvInterval.has_value());
    CHECK(extEnvInterval->kind == psb::gateway::GatewayWriteKind::SetExtEnvPollInterval);
    CHECK(extEnvInterval->boardId == "hv1");

    const auto target =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/channels/2/target-voltage");
    REQUIRE(target.has_value());
    CHECK(target->kind == psb::gateway::GatewayWriteKind::SetConfiguredTargetVoltage);
    CHECK(target->boardId == "hv1");
    CHECK(target->channelIndex == 2);

    const auto fault =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/channels/2/fault/clear-history");
    REQUIRE(fault.has_value());
    CHECK(fault->kind == psb::gateway::GatewayWriteKind::ChannelFaultCommand);
    CHECK(fault->faultCommand == psb::ChannelFaultCommand::ClearFaultHistory);

    const auto channelParam =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/channels/2/params/save");
    REQUIRE(channelParam.has_value());
    CHECK(channelParam->kind == psb::gateway::GatewayWriteKind::ParamAction);
    CHECK(channelParam->paramAction == psb::ParamAction::Save);
    CHECK(channelParam->paramChannelIndex.has_value());
    CHECK(*channelParam->paramChannelIndex == 2);

    const auto systemParam =
        psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/params/load");
    REQUIRE(systemParam.has_value());
    CHECK(systemParam->kind == psb::gateway::GatewayWriteKind::ParamAction);
    CHECK(systemParam->paramAction == psb::ParamAction::Load);
    CHECK_FALSE(systemParam->paramChannelIndex.has_value());
}

TEST_CASE("GatewayServer - rejects unsupported write routes before service call", "[gateway_server]") {
    CHECK_FALSE(psb::gateway::parseWriteRoute("GET", "/api/boards/hv1/connect").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/mode").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/mode/calibration").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/params/software-reset").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/calibration/unlock").has_value());

    CHECK(psb::gateway::classifyWriteGate(false).status == 403);
    CHECK(psb::gateway::classifyWriteGate(false).body.find("disabled") != std::string::npos);
    CHECK(psb::gateway::classifyWriteGate(true).status == 0);
}

TEST_CASE("GatewayServer - maps command RPC failures separately from transport unavailability", "[gateway_server]") {
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::INVALID_ARGUMENT, "bad arg").status == 400);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::PERMISSION_DENIED, "denied").status == 403);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::NOT_FOUND, "missing").status == 404);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::FAILED_PRECONDITION, "offline").status == 409);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::UNAVAILABLE, "down").status == 503);
}

TEST_CASE("GatewayServer - plans write preconditions from parsed request bodies",
          "[gateway_server]") {
    psb::service::v1::WriteLeaseResponse freeLease;
    freeLease.set_ok(true);
    freeLease.set_held(false);

    psb::service::v1::WriteLeaseResponse heldBySameOperator;
    heldBySameOperator.set_ok(true);
    heldBySameOperator.set_held(true);
    heldBySameOperator.set_lease_id("lease-current");
    heldBySameOperator.set_owner_id("alice");

    const auto malformed = psb::gateway::planWriteLeasePrecondition(
        psb::gateway::expectedLeaseIdParseFromBody("not-json"),
        freeLease);
    CHECK(malformed.kind == psb::gateway::GatewayWriteLeasePlanKind::Reject);
    CHECK(malformed.response.status == 409);

    const auto wrongType = psb::gateway::planWriteLeasePrecondition(
        psb::gateway::expectedLeaseIdParseFromBody(R"({"expectedLeaseId":42})"),
        freeLease);
    CHECK(wrongType.kind == psb::gateway::GatewayWriteLeasePlanKind::Reject);
    CHECK(wrongType.response.status == 409);

    const auto held = psb::gateway::planWriteLeasePrecondition(
        psb::gateway::expectedLeaseIdParseFromBody(""),
        heldBySameOperator);
    CHECK(held.kind == psb::gateway::GatewayWriteLeasePlanKind::Reject);
    CHECK(held.response.status == 409);
    CHECK(held.response.body.find("\"leaseId\":\"lease-current\"") != std::string::npos);

    const auto free = psb::gateway::planWriteLeasePrecondition(
        psb::gateway::expectedLeaseIdParseFromBody(R"({"participantId":"tab-a"})"),
        freeLease);
    CHECK(free.kind == psb::gateway::GatewayWriteLeasePlanKind::AutoAcquire);

    const auto explicitLease = psb::gateway::planWriteLeasePrecondition(
        psb::gateway::expectedLeaseIdParseFromBody(R"({"expectedLeaseId":"lease-stale"})"),
        heldBySameOperator);
    CHECK(explicitLease.kind == psb::gateway::GatewayWriteLeasePlanKind::UseExpectedLease);
    CHECK(explicitLease.expectedLeaseId == "lease-stale");
}

TEST_CASE("GatewayServer - maps lease contention responses to conflict", "[gateway_server]") {
    psb::service::v1::WriteLeaseResponse ok;
    ok.set_ok(true);

    psb::service::v1::WriteLeaseResponse contended;
    contended.set_ok(false);
    contended.set_error("write lease is held by another operator");

    CHECK(psb::gateway::leaseResponseStatus(ok) == 200);
    CHECK(psb::gateway::leaseResponseStatus(contended) == 409);
}

TEST_CASE("GatewayServer - rejects shared credentials for write lease acquire or renew when configured",
          "[gateway_server]") {
    psb::gateway::OperatorIdentity shared;
    shared.credentialType = psb::gateway::CredentialType::Shared;
    shared.roles = {psb::gateway::OperatorRole::Operator};

    psb::gateway::OperatorIdentity individual;
    individual.credentialType = psb::gateway::CredentialType::Individual;
    individual.roles = {psb::gateway::OperatorRole::Operator};

    CHECK(psb::gateway::classifyLeaseAcquireOrRenewAccess(shared, false).status == 403);
    CHECK(psb::gateway::classifyLeaseAcquireOrRenewAccess(shared, true).status == 0);
    CHECK(psb::gateway::classifyLeaseAcquireOrRenewAccess(individual, false).status == 0);
}

TEST_CASE("GatewayServer - force lease access requires admin role", "[gateway_server]") {
    auto identityWithRole = [](psb::gateway::OperatorRole role) {
        psb::gateway::OperatorIdentity identity;
        identity.credentialType = psb::gateway::CredentialType::Individual;
        identity.roles = {role};
        return identity;
    };

    CHECK_FALSE(psb::gateway::canForceLease(identityWithRole(psb::gateway::OperatorRole::Viewer)));
    CHECK_FALSE(psb::gateway::canForceLease(identityWithRole(psb::gateway::OperatorRole::Operator)));
    CHECK_FALSE(psb::gateway::canForceLease(identityWithRole(psb::gateway::OperatorRole::Maintainer)));
    CHECK(psb::gateway::canForceLease(identityWithRole(psb::gateway::OperatorRole::Admin)));
}
