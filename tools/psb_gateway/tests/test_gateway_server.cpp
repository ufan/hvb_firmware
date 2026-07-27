#include "gateway_server.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("GatewayServer - normal writes are deferred and calibration is permanently rejected", "[gateway_server]") {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.requireApiKey = false;
    cfg.allowWrites = false;

    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/boards/hv1/connect").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/boards/hv1/connect")
              .body.find("deferred") != std::string::npos);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock").status == 501);
    CHECK(psb::gateway::classifyUnsupportedPath("POST", "/api/calibration/unlock")
              .body.find("permanently unsupported") != std::string::npos);
    CHECK(psb::gateway::classifyUnsupportedPath("PUT", "/api/topology").status == 501);
}
