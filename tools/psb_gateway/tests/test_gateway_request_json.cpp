#include "gateway_request_json.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Gateway request JSON - extracts expected lease id string", "[gateway_request_json]") {
    CHECK(psb::gateway::expectedLeaseIdFromBody(R"({"expectedLeaseId":"lease-1"})") == "lease-1");
}

TEST_CASE("Gateway request JSON - classifies expected lease id body state",
          "[gateway_request_json]") {
    const auto present = psb::gateway::expectedLeaseIdParseFromBody(R"({"expectedLeaseId":"lease-1"})");
    CHECK(present.status == psb::gateway::RequestJsonStringStatus::Present);
    CHECK(present.value == "lease-1");

    CHECK(psb::gateway::expectedLeaseIdParseFromBody("").status ==
          psb::gateway::RequestJsonStringStatus::EmptyBody);
    CHECK(psb::gateway::expectedLeaseIdParseFromBody(R"({"participantId":"tab-a"})").status ==
          psb::gateway::RequestJsonStringStatus::Missing);
    CHECK(psb::gateway::expectedLeaseIdParseFromBody("not-json").status ==
          psb::gateway::RequestJsonStringStatus::Invalid);
    CHECK(psb::gateway::expectedLeaseIdParseFromBody(R"({"expectedLeaseId":42})").status ==
          psb::gateway::RequestJsonStringStatus::Invalid);
    CHECK(psb::gateway::expectedLeaseIdParseFromBody(R"({"expectedLeaseId":""})").status ==
          psb::gateway::RequestJsonStringStatus::Invalid);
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

TEST_CASE("Gateway request JSON - expected lease parser tolerates numeric command fields",
          "[gateway_request_json]") {
    const auto lease = psb::gateway::expectedLeaseIdParseFromBody(
        R"({"expectedLeaseId":"lease-1","targetVoltageRaw":1234})");

    REQUIRE(lease.status == psb::gateway::RequestJsonStringStatus::Present);
    CHECK(lease.value == "lease-1");
    CHECK(psb::gateway::optionalIntFromBody(
              R"({"expectedLeaseId":"lease-1","targetVoltageRaw":-120})",
              "targetVoltageRaw") == -120);
}

TEST_CASE("Gateway request JSON - optional int rejects missing non-integer fields",
          "[gateway_request_json]") {
    CHECK_FALSE(psb::gateway::optionalIntFromBody(R"({"targetVoltageRaw":"120"})", "targetVoltageRaw")
                    .has_value());
    CHECK_FALSE(psb::gateway::optionalIntFromBody(R"({"expectedLeaseId":"lease-1"})", "targetVoltageRaw")
                    .has_value());
    CHECK_FALSE(psb::gateway::optionalIntFromBody("not-json", "targetVoltageRaw").has_value());
}

TEST_CASE("Gateway request JSON - jsoncpp parser accepts nested fields, booleans, unicode escapes, and rejects invalid scalar types",
          "[gateway_request_json]") {
    const std::string richBody = R"({
        "expectedLeaseId": "lease-\u0031\u0032",
        "participantId": "tab-main",
        "targetVoltageRaw": 2500,
        "force": false,
        "meta": { "windowId": 3, "tags": ["hv", "bench"] }
    })";
    const auto lease = psb::gateway::expectedLeaseIdParseFromBody(richBody);
    REQUIRE(lease.status == psb::gateway::RequestJsonStringStatus::Present);
    CHECK(lease.value == "lease-12");
    CHECK(psb::gateway::optionalStringFromBody(richBody, "participantId") == "tab-main");
    CHECK(psb::gateway::optionalIntFromBody(richBody, "targetVoltageRaw") == 2500);

    CHECK_FALSE(psb::gateway::optionalIntFromBody(R"({"targetVoltageRaw":true})", "targetVoltageRaw")
                    .has_value());
    CHECK_FALSE(psb::gateway::optionalIntFromBody(R"({"targetVoltageRaw":12.5})", "targetVoltageRaw")
                    .has_value());
    CHECK_FALSE(psb::gateway::optionalIntFromBody(R"({"targetVoltageRaw":9999999999999})", "targetVoltageRaw")
                    .has_value());
    CHECK(psb::gateway::expectedLeaseIdParseFromBody(R"(["not-an-object"])").status ==
          psb::gateway::RequestJsonStringStatus::Invalid);
    CHECK(psb::gateway::expectedLeaseIdParseFromBody(R"("just-a-string")").status ==
          psb::gateway::RequestJsonStringStatus::Invalid);
}
