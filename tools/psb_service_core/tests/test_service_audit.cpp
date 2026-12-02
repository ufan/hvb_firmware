#include "service_audit.h"

#include <catch2/catch_test_macros.hpp>
#include <vector>

namespace {

psb::svc::ServiceAccessPolicy allowAllWrites() {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    return policy;
}

psb::svc::ServiceRequestContext makeGatewayRequest(std::string operatorId,
                                                   std::vector<std::string> roles) {
    psb::svc::ServiceRequestContext req{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:" + operatorId,
    };
    req.clientKind = "gateway";
    req.operatorId = std::move(operatorId);
    req.operatorDisplayName = "Operator";
    req.credentialType = "individual";
    req.roles = std::move(roles);
    return req;
}

psb::svc::ServiceRequestContext makeLocalRequest() {
    return {
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "unix:local",
    };
}

} // namespace

TEST_CASE("service_audit - override formatting and audit record construction", "[service_audit]") {
    psb::svc::ServiceCommandOverrideMetadata meta{"lease-42", "alice", "local_override"};
    CHECK(psb::svc::formatLocalOverrideEventText(meta, "disconnect") ==
          "local_override lease=lease-42 owner=alice command=disconnect");

    psb::svc::WriteLeaseState prev;
    prev.held = true;
    prev.leaseId = "lease-7";
    prev.ownerId = "bob";
    const auto adminReq = makeGatewayRequest("root", {"admin"});
    CHECK(psb::svc::formatAdminOverrideEventText(prev, adminReq, "force-release") ==
          "admin_lease_override lease=lease-7 previous_owner=bob admin=root action=force-release");

    psb::svc::ServiceCommandResult acceptedAuth{
        psb::svc::ServiceCommandStatus::Completed, true, false, "", meta};
    const auto completed = psb::svc::withOverrideMetadata(
        {psb::svc::ServiceCommandStatus::Completed, true, true, "ok"}, acceptedAuth);
    CHECK(completed.overrideMetadata.leaseId == "lease-42");

    auto req = makeLocalRequest();
    req.expectedLeaseId = "ignored-when-overridden";
    const auto now = std::chrono::system_clock::now();
    const auto record = psb::svc::buildCommandAuditRecord("disconnect", "hvb-1", completed, req, now);
    CHECK(record.command == "disconnect");
    CHECK(record.boardId == "hvb-1");
    CHECK(record.clientIdentity == "unix:local");
    CHECK(record.leaseId == "lease-42");
    CHECK(record.overrideKind == "local_override");
    CHECK(record.previousLeaseOwnerId == "alice");

    const psb::svc::ServiceCommandResult rejected{
        psb::svc::ServiceCommandStatus::Rejected, false, false, "denied", meta};
    auto staleReq = makeGatewayRequest("alice", {"operator"});
    staleReq.expectedLeaseId = "stale-lease";
    const auto rejRecord = psb::svc::buildCommandAuditRecord("connect", "hvb-1", rejected, staleReq, now);
    CHECK(rejRecord.leaseId == "stale-lease");
    CHECK(rejRecord.overrideKind.empty());
    CHECK(rejRecord.previousLeaseOwnerId.empty());
}

TEST_CASE("service_audit - ServiceWriteGate enforces lease preconditions, local overrides, and admin role",
          "[service_audit]") {
    psb::svc::ServiceWriteGate gate;
    psb::svc::EventRing events(16);
    const auto policy = allowAllWrites();

    const auto alice = makeGatewayRequest("alice", {"operator"});
    const auto acquired = gate.acquire(alice, "tab-1");
    REQUIRE(acquired.allowed);

    auto staleAlice = alice;
    staleAlice.expectedLeaseId = "wrong-lease";
    const auto staleAuth = gate.authorizeMutatingCommand(policy, staleAlice);
    CHECK(staleAuth.status == psb::svc::ServiceCommandStatus::Rejected);
    CHECK_FALSE(staleAuth.accepted);

    auto validAlice = alice;
    validAlice.expectedLeaseId = acquired.state.leaseId;
    const auto validAuth = gate.authorizeMutatingCommand(policy, validAlice);
    CHECK(validAuth.accepted);
    CHECK(validAuth.overrideMetadata.overrideKind.empty());

    const auto localAuth = gate.authorizeMutatingCommand(policy, makeLocalRequest());
    CHECK(localAuth.accepted);
    CHECK(localAuth.overrideMetadata.overrideKind == "local_override");
    CHECK(localAuth.overrideMetadata.leaseId == acquired.state.leaseId);
    CHECK(localAuth.overrideMetadata.previousLeaseOwnerId == "alice");

    const auto deniedForce = gate.forceRelease(alice, "not-admin", events);
    CHECK_FALSE(deniedForce.allowed);
    CHECK(deniedForce.reason == "admin role required");
    CHECK(events.replayAfter(0).events.empty());

    const auto admin = makeGatewayRequest("admin", {"operator", "admin"});
    const auto forced = gate.forceRelease(admin, "maintenance", events);
    REQUIRE(forced.allowed);
    CHECK_FALSE(forced.state.held);
    const auto replay = events.replayAfter(0);
    REQUIRE(replay.events.size() == 1);
    CHECK(replay.events[0].kind == psb::svc::ServiceEventKind::MessageRecord);
    CHECK(replay.events[0].source == "write-lease");
    CHECK(replay.events[0].text.find("action=force-release") != std::string::npos);
}

TEST_CASE("service_audit - ServiceCommandAuditor emits local override events and invokes sink",
          "[service_audit]") {
    psb::svc::ServiceCommandAuditor auditor;
    psb::svc::EventRing events(16);

    psb::svc::ServiceCommandResult result{
        psb::svc::ServiceCommandStatus::Completed,
        true,
        true,
        "done",
        {"lease-9", "alice", "local_override"},
    };

    // Without sink, local override event is still appended.
    const auto returned = auditor.record("connect", "hvb-1", result, makeLocalRequest(), events);
    CHECK(returned.completed);
    auto replay = events.replayAfter(0);
    REQUIRE(replay.events.size() == 1);
    CHECK(replay.events[0].kind == psb::svc::ServiceEventKind::MessageRecord);
    CHECK(replay.events[0].text == "local_override lease=lease-9 owner=alice command=connect");

    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    auditor.setSink([&](const psb::svc::ServiceCommandAuditRecord& rec) { records.push_back(rec); });
    auditor.record("disconnect", "hvb-1", result, makeLocalRequest(), events);
    REQUIRE(records.size() == 1);
    CHECK(records[0].command == "disconnect");
    CHECK(records[0].leaseId == "lease-9");
    CHECK(records[0].overrideKind == "local_override");
    CHECK(records[0].previousLeaseOwnerId == "alice");
}
