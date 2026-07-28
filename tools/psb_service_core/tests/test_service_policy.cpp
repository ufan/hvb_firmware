#include "service_policy.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Service policy - read operations are allowed by default", "[service_policy]") {
    const psb::svc::ServiceAccessPolicy policy;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::ReadSnapshot,
    };

    const auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK(decision.allowed);
    CHECK(decision.reason.empty());
}

TEST_CASE("Service policy - mutating operations are denied by default", "[service_policy]") {
    const psb::svc::ServiceAccessPolicy policy;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };

    const auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "mutating operations are disabled");
}

TEST_CASE("Service policy - local mutating operations require explicit grant", "[service_policy]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };

    const auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK(decision.allowed);
    CHECK(decision.reason.empty());
}

TEST_CASE("Service policy - remote mutating operations require remote grant", "[service_policy]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };

    auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "remote mutating operations are disabled");

    policy.allowRemoteMutatingOperations = true;
    decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK(decision.allowed);
    CHECK(decision.reason.empty());
}

TEST_CASE("Service policy - gateway metadata preserves remote mutating grant behavior", "[service_policy]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:alice role=operator",
    };
    request.clientKind = "gateway";
    request.operatorId = "alice";
    request.operatorDisplayName = "Alice";
    request.credentialType = "individual";
    request.roles = {"operator"};
    request.expectedLeaseId = "lease-1";

    auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "remote mutating operations are disabled");

    policy.allowRemoteMutatingOperations = true;
    decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK(decision.allowed);
    CHECK(decision.reason.empty());
}

TEST_CASE("Service policy - calibration operations are never exposed", "[service_policy]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    const psb::svc::ServiceRequestContext request{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::Calibration,
    };

    const auto decision = psb::svc::authorizeServiceOperation(policy, request);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "calibration is outside psb-svc");
}
