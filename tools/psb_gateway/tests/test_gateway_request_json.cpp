#include "gateway_request_json.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Gateway request JSON - extracts expected lease id string", "[gateway_request_json]") {
    CHECK(psb::gateway::expectedLeaseIdFromBody(R"({"expectedLeaseId":"lease-1"})") == "lease-1");
}

TEST_CASE("Gateway request JSON - missing and invalid expected lease id are empty",
          "[gateway_request_json]") {
    CHECK(psb::gateway::expectedLeaseIdFromBody(R"({"participantId":"tab-a"})").empty());
    CHECK(psb::gateway::expectedLeaseIdFromBody("not-json").empty());
}

TEST_CASE("Gateway request JSON - optional string extracts narrow JSON string keys",
          "[gateway_request_json]") {
    const auto participant = psb::gateway::optionalStringFromBody(
        R"({"expectedLeaseId":"lease-1","participantId":"tab-a"})",
        "participantId");

    REQUIRE(participant.has_value());
    CHECK(*participant == "tab-a");
    CHECK_FALSE(psb::gateway::optionalStringFromBody(R"({"participantId":42})", "participantId")
                    .has_value());
}
