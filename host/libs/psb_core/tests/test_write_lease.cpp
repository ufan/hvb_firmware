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

TEST_CASE("WriteLeaseManager - missing expected lease is rejected", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto decision = leases.checkGatewayWrite(op("alice"), "", now + 1s);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "lease precondition failed");
}

TEST_CASE("WriteLeaseManager - wrong owner with matching lease is rejected", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto decision = leases.checkGatewayWrite(op("bob"), acquired.state.leaseId, now + 1s);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "lease held by another operator");
}

TEST_CASE("WriteLeaseManager - wrong owner with stale lease is rejected as stale first", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto decision = leases.checkGatewayWrite(op("bob"), "old", now + 1s);

    CHECK_FALSE(decision.allowed);
    CHECK(decision.reason == "lease precondition failed");
}

TEST_CASE("WriteLeaseManager - acquiring while another owner holds lease is rejected", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);

    const auto rejected = leases.acquire(op("bob"), "tab-b", now + 1s, 30s);

    CHECK_FALSE(rejected.allowed);
    CHECK(rejected.reason == "lease held by another operator");
    CHECK(rejected.state.ownerId == "alice");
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

TEST_CASE("WriteLeaseManager - closing one of two participants keeps lease held", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);
    auto second = leases.acquire(op("alice"), "tab-b", now + 1s, 30s);
    REQUIRE(second.allowed);

    auto closed = leases.closeParticipant(op("alice"), "tab-a", now + 2s);

    REQUIRE(closed.allowed);
    CHECK(closed.state.held);
    CHECK(closed.state.leaseId == first.state.leaseId);
    CHECK(closed.state.participantCount == 1);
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

TEST_CASE("WriteLeaseManager - explicit release clears all participants", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);
    auto second = leases.acquire(op("alice"), "tab-b", now + 1s, 30s);
    REQUIRE(second.allowed);

    auto released = leases.release(op("alice"), now + 2s);

    REQUIRE(released.allowed);
    CHECK_FALSE(released.state.held);
    CHECK(released.state.participantCount == 0);

    auto reacquired = leases.acquire(op("alice"), "tab-c", now + 3s, 30s);
    REQUIRE(reacquired.allowed);
    CHECK(reacquired.state.participantCount == 1);
}

TEST_CASE("WriteLeaseManager - expiry allows another owner to acquire new lease", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto first = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(first.allowed);

    auto second = leases.acquire(op("bob"), "tab-b", now + 31s, 30s);

    REQUIRE(second.allowed);
    CHECK(second.state.ownerId == "bob");
    CHECK(second.state.leaseId != first.state.leaseId);
    CHECK(second.state.participantCount == 1);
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

TEST_CASE("WriteLeaseManager - acquire rejects non-positive ttl", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();

    auto zero = leases.acquire(op("alice"), "tab-a", now, 0ms);
    CHECK_FALSE(zero.allowed);
    CHECK(zero.reason == "invalid lease ttl");
    CHECK_FALSE(zero.state.held);

    auto negative = leases.acquire(op("alice"), "tab-a", now, -1ms);
    CHECK_FALSE(negative.allowed);
    CHECK(negative.reason == "invalid lease ttl");
    CHECK_FALSE(negative.state.held);
}

TEST_CASE("WriteLeaseManager - renew rejects non-positive ttl without extending lease", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);
    const auto leaseId = acquired.state.leaseId;
    const auto expiresAt = acquired.state.expiresAt;

    auto zero = leases.renew(op("alice"), "tab-a", leaseId, now + 1s, 0ms);
    CHECK_FALSE(zero.allowed);
    CHECK(zero.reason == "invalid lease ttl");
    CHECK(zero.state.leaseId == leaseId);
    CHECK(zero.state.expiresAt == expiresAt);

    auto negative = leases.renew(op("alice"), "tab-a", leaseId, now + 2s, -1ms);
    CHECK_FALSE(negative.allowed);
    CHECK(negative.reason == "invalid lease ttl");
    CHECK(negative.state.leaseId == leaseId);
    CHECK(negative.state.expiresAt == expiresAt);
}

TEST_CASE("WriteLeaseManager - force acquire rejects non-positive ttl without changing lease", "[write_lease]") {
    psb::svc::WriteLeaseManager leases;
    const auto now = std::chrono::system_clock::now();
    auto acquired = leases.acquire(op("alice"), "tab-a", now, 30s);
    REQUIRE(acquired.allowed);
    const auto leaseId = acquired.state.leaseId;

    auto zero = leases.forceAcquire(op("admin"), now + 1s, 0ms, "maintenance");
    CHECK_FALSE(zero.allowed);
    CHECK(zero.reason == "invalid lease ttl");
    CHECK(zero.state.ownerId == "alice");
    CHECK(zero.state.leaseId == leaseId);
    CHECK_FALSE(zero.state.forceAcquired);

    auto negative = leases.forceAcquire(op("admin"), now + 2s, -1ms, "maintenance");
    CHECK_FALSE(negative.allowed);
    CHECK(negative.reason == "invalid lease ttl");
    CHECK(negative.state.ownerId == "alice");
    CHECK(negative.state.leaseId == leaseId);
    CHECK_FALSE(negative.state.forceAcquired);
}

TEST_CASE("WriteLeaseManager - steady_clock expiry ignores NTP wall-clock jumps", "[write_lease][monotonic]") {
    psb::svc::WriteLeaseManager leases;
    const auto wall0 = std::chrono::system_clock::now();
    const auto mono0 = std::chrono::steady_clock::now();

    auto acquired = leases.acquire(op("alice"), "tab-a", wall0, 30s, mono0);
    REQUIRE(acquired.allowed);
    const auto leaseId = acquired.state.leaseId;

    // Wall clock jumps +1 hour forward while monotonic clock advances only +5 s: still held!
    auto checkFwd = leases.checkGatewayWrite(op("alice"), leaseId, wall0 + 3600s, mono0 + 5s);
    CHECK(checkFwd.allowed);
    CHECK(checkFwd.state.held);

    // Wall clock jumps -1 hour backward while monotonic clock advances +31 s: expires cleanly!
    auto checkExpired = leases.checkGatewayWrite(op("alice"), leaseId, wall0 - 3600s, mono0 + 31s);
    CHECK_FALSE(checkExpired.allowed);
    CHECK_FALSE(checkExpired.state.held);
}
