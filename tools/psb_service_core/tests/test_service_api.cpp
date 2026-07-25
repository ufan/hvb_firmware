#include "service_api.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Service API - version metadata is explicit and source-level", "[service_api]") {
    const auto version = psb::svc::serviceApiVersion();

    CHECK(version.major == 0);
    CHECK(version.minor == 1);
    CHECK(version.patch == 0);
    CHECK(version.stability == psb::svc::ServiceApiStability::Experimental);
    CHECK(psb::svc::formatServiceApiVersion() == "0.1.0-experimental");
}

TEST_CASE("Service API - capability metadata documents adapter boundary", "[service_api]") {
    const auto capabilities = psb::svc::serviceApiCapabilities();

    CHECK(capabilities.readOnlySnapshotApi);
    CHECK(capabilities.unixDomainGrpcBaseline);
    CHECK(capabilities.transportIndependentCore);
    CHECK_FALSE(capabilities.mutatingOperations);
    CHECK_FALSE(capabilities.calibrationOperations);
}
