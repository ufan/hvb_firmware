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
}

TEST_CASE("GatewayServer - rejects unsupported write routes before service call", "[gateway_server]") {
    CHECK_FALSE(psb::gateway::parseWriteRoute("GET", "/api/boards/hv1/connect").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/boards/hv1/mode").has_value());
    CHECK_FALSE(psb::gateway::parseWriteRoute("POST", "/api/calibration/unlock").has_value());

    CHECK(psb::gateway::classifyWriteGate(false).status == 403);
    CHECK(psb::gateway::classifyWriteGate(false).body.find("disabled") != std::string::npos);
    CHECK(psb::gateway::classifyWriteGate(true).status == 0);
}

TEST_CASE("GatewayServer - maps command RPC failures separately from transport unavailability", "[gateway_server]") {
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::PERMISSION_DENIED, "denied").status == 403);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::NOT_FOUND, "missing").status == 404);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::FAILED_PRECONDITION, "offline").status == 409);
    CHECK(psb::gateway::commandRpcErrorToResponse(grpc::StatusCode::UNAVAILABLE, "down").status == 503);
}
