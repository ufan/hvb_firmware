#include "write_lease.h"

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;

namespace {
psb::svc::OperatorLeaseIdentity op(std::string id) {
    psb::svc::OperatorLeaseIdentity out;
    out.operatorId = std::move(id);
    out.displayName = out.operatorId;
    out.credentialType = "individual";
    return out;
}
} // namespace

TEST_CASE("WriteLeaseManager - acquire creates opaque lease id and renew keeps it", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();

    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);
    REQUIRE(acquired.state.held);
    CHECK(acquired.state.ownerId == "alice");
    CHECK_FALSE(acquired.state.leaseId.empty());
    CHECK(acquired.state.participantCount == 1);
    const auto leaseId = acquired.state.leaseId;

    auto renewed = leases.renew(op("alice"), "tab-a", leaseId, now + 10s, 30s);
    REQUIRE(renewed.allowed);
    CHECK(renewed.state.leaseId == leaseId);
}

TEST_CASE("WriteLeaseManager - stale expected lease is rejected", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto decision = leases.checkGatewayWrite(op("alice"), "old", now + 1s);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "lease precondition failed");
}

TEST_CASE("WriteLeaseManager - second tab same identity participates", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);

    auto second = leases.acquire(op("alice"), "tab-b", now + 1s, 30s);

    REQUIRE(second.allowed);
    CHECK(second.state.leaseId == first.state.leaseId);
    CHECK(second.state.participantCount == 2);
}

TEST_CASE("WriteLeaseManager - closing last normal participant releases lease", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    auto closed = leases.closeParticipant(op("alice"), "tab-a", now + 1s);

    REQUIRE(closed.allowed);
    CHECK_FALSE(closed.state.held);
}

TEST_CASE("WriteLeaseManager - force acquired zero participant lease remains until TTL", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);

    auto forced = leases.forceAcquire(op("admin"), now + 1s, 30s, "maintenance");

    REQUIRE(forced.allowed);
    CHECK(forced.state.held);
    CHECK(forced.state.ownerId == "admin");
    CHECK(forced.state.participantCount == 0);
    CHECK(forced.state.forceAcquired);
    CHECK(forced.state.leaseId != first.state.leaseId);
    CHECK(leases.status(now + 2s).held);
    CHECK_FALSE(leases.status(now + 40s).held);
}
