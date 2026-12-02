#include "grpc_client.h"
#include "grpc_mapping.h"
#include "grpc_server.h"
#include "psb_service.grpc.pb.h"
#include "service_core.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <grpcpp/grpcpp.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

std::string tempPath(const std::string& name) {
    return psb::test::tempPath(name);
}

struct RunningServer {
    psb::svc::ServiceConfig config;
    std::unique_ptr<psb::svc::ServiceRuntime> runtime;
    psb::svc::GrpcServer server;

    RunningServer(psb::svc::ServiceConfig cfg,
                  std::unique_ptr<psb::svc::ServiceRuntime> rt,
                  std::string socketPath,
                  psb::svc::ServiceAccessPolicy policy = {})
        : config(std::move(cfg)),
          runtime(std::move(rt)),
          server(*runtime, std::move(socketPath), policy, "test-daemon") {}

    ~RunningServer() {
        server.stop();
    }
};

std::unique_ptr<RunningServer> startServer(const std::string& testName,
                                           size_t eventRingCapacity = 500,
                                           psb::svc::ServiceAccessPolicy policy = {}) {
    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.instanceId = "test";
    cfg.topologyPath = tempPath(testName + "_topology.toml");
    cfg.socketPath = tempPath(testName + ".sock");
    cfg.eventRingCapacity = eventRingCapacity;

    auto topo = psb::TopologyConfig::singleBoard("/dev/does-not-exist", 115200, 1, "bench");
    REQUIRE(topo.save(cfg.topologyPath));

    auto created = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(created.has_value());

    auto running = std::make_unique<RunningServer>(cfg, std::move(*created), cfg.socketPath, policy);
    REQUIRE(running->server.start());
    return running;
}

std::unique_ptr<psb::service::v1::PsbService::Stub> makeStub(const std::string& socketPath) {
    auto channel = grpc::CreateChannel("unix:" + socketPath, grpc::InsecureChannelCredentials());
    return psb::service::v1::PsbService::NewStub(channel);
}

psb::service::v1::OperatorContext aliceOperator() {
    psb::service::v1::OperatorContext op;
    op.set_operator_id("alice");
    op.set_display_name("Alice");
    op.set_credential_type("individual");
    op.add_roles("operator");
    op.set_client_kind("gateway");
    return op;
}

psb::service::v1::OperatorContext adminOperator() {
    psb::service::v1::OperatorContext op;
    op.set_operator_id("admin");
    op.set_display_name("Admin");
    op.set_credential_type("individual");
    op.add_roles("admin");
    op.set_client_kind("gateway");
    return op;
}

psb::svc::GatewayCommandContext aliceGatewayContext(std::string expectedLeaseId = {}) {
    psb::svc::GatewayCommandContext ctx;
    ctx.operatorId = "alice";
    ctx.displayName = "Alice";
    ctx.credentialType = "individual";
    ctx.roles = {"operator"};
    ctx.expectedLeaseId = std::move(expectedLeaseId);
    return ctx;
}

void applyAliceGatewayMetadata(grpc::ClientContext& ctx, const std::string& expectedLeaseId) {
    ctx.AddMetadata("x-psb-client-kind", "gateway");
    ctx.AddMetadata("x-psb-operator-id", "alice");
    ctx.AddMetadata("x-psb-operator-display-name", "Alice");
    ctx.AddMetadata("x-psb-credential-type", "individual");
    ctx.AddMetadata("x-psb-operator-role", "operator");
    ctx.AddMetadata("x-psb-expected-lease-id", expectedLeaseId);
}

} // namespace

TEST_CASE("gRPC server - Unix socket answers health topology and snapshot", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_health");
    psb::svc::GrpcClient client(running->config.socketPath);

    const auto health = client.health();
    CHECK(health.status() == "ok");
    CHECK(health.board_count() == 1);
    CHECK(health.online_board_count() == 0);
    CHECK(health.topology_revision() == 1);
    CHECK(health.service_api_version() == "0.13.0-experimental");
    CHECK(health.service_api_major() == 0);
    CHECK(health.service_api_minor() == 13);
    CHECK(health.service_api_patch() == 0);
    CHECK(health.service_api_experimental());
    CHECK(health.daemon_version() == "test-daemon");
    CHECK(health.instance_id() == "test");

    const auto topology = client.topology();
    REQUIRE(topology.boards_size() == 1);
    CHECK(topology.boards(0).board_id() == "bench");
    CHECK(topology.boards(0).port() == "/dev/does-not-exist");

    const auto snapshot = client.snapshot();
    CHECK(snapshot.instance_id() == "test");
    REQUIRE(snapshot.boards_size() == 1);
    CHECK(snapshot.boards(0).board_id() == "bench");
    CHECK(snapshot.boards(0).state() == psb::service::v1::BOARD_CONNECTION_STATE_OFFLINE);
    CHECK(snapshot.boards(0).supported_channels() == 0);
    CHECK(snapshot.boards(0).active_channel_mask() == 0);
    CHECK(snapshot.boards(0).system_capability_flags() == 0);
    CHECK(snapshot.boards(0).board_temperature_raw() == 0);
    CHECK(snapshot.boards(0).board_humidity_raw() == 0);
    CHECK(snapshot.boards(0).uptime_seconds() == 0);
    CHECK(snapshot.boards(0).active_operating_mode() == psb::service::v1::OPERATING_MODE_NORMAL);
    CHECK(snapshot.boards(0).system_status_flags() == 0);
    CHECK(snapshot.boards(0).fault_cause_flags() == 0);
    CHECK(snapshot.boards(0).current_unit_exponent() == -10);
}

TEST_CASE("gRPC server - unknown board returns NOT_FOUND", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_unknown_board");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::GetBoardRequest request;
    request.set_board_id("missing");
    psb::service::v1::BoardSnapshot response;

    const auto status = stub->GetBoard(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::NOT_FOUND);
    CHECK(status.error_message() == "board not found");
}

TEST_CASE("gRPC server - disconnect board is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_disconnect_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::DisconnectBoardRequest request;
    request.set_board_id("bench");
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->DisconnectBoard(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - replace topology is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_replace_topology_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::ReplaceTopologyRequest request;
    auto* bus = request.mutable_topology()->add_buses();
    bus->set_name("bus1");
    bus->set_port("/dev/other");
    bus->set_baud_rate(115200);
    auto* board = bus->add_boards();
    board->set_nickname("other");
    board->set_slave_id(2);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->ReplaceTopology(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - replace topology persists and updates revision", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_replace_topology_allowed", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::ReplaceTopologyRequest request;
    request.set_persist(true);
    auto* bus = request.mutable_topology()->add_buses();
    bus->set_name("bus1");
    bus->set_port("/dev/other");
    bus->set_baud_rate(115200);
    auto* board = bus->add_boards();
    board->set_nickname("other");
    board->set_slave_id(2);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->ReplaceTopology(&ctx, request, &response);

    REQUIRE(status.ok());
    CHECK(response.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    CHECK(response.accepted());
    CHECK(response.completed());
    CHECK(response.message() == "topology replaced");

    psb::service::v1::HealthRequest healthRequest;
    psb::service::v1::HealthResponse healthResponse;
    grpc::ClientContext healthCtx;
    REQUIRE(stub->Health(&healthCtx, healthRequest, &healthResponse).ok());
    CHECK(healthResponse.topology_revision() == 2);
    CHECK(healthResponse.board_count() == 1);

    auto loaded = psb::TopologyConfig::load(running->config.topologyPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->buses.size() == 1);
    REQUIRE(loaded->buses[0].boards.size() == 1);
    CHECK(loaded->buses[0].boards[0].nickname == "other");
}

TEST_CASE("gRPC server - save topology persists runtime-only topology changes", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_save_topology", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto addResponse = client.addGroup("load", false);
    const auto saveResponse = client.saveTopology();

    CHECK(addResponse.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    CHECK(saveResponse.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    CHECK(saveResponse.message() == "topology saved");

    auto loaded = psb::TopologyConfig::load(running->config.topologyPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->groups.size() == 1);
    CHECK(loaded->groups[0].name == "load");
}

TEST_CASE("gRPC server - command audit records transport peer identity", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_audit_peer", 500, policy);
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    running->runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto response = client.disconnectBoard("bench");

    CHECK(response.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    REQUIRE(records.size() == 1);
    CHECK(records[0].command == "disconnect");
    CHECK_FALSE(records[0].clientIdentity.empty());
}

TEST_CASE("gRPC server - write lease acquire and command expected lease metadata", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_write_lease_metadata", 500, policy);
    auto stub = makeStub(running->config.socketPath);
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    running->runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    grpc::ClientContext acquireCtx;
    psb::service::v1::AcquireWriteLeaseRequest acquireRequest;
    *acquireRequest.mutable_operator_() = aliceOperator();
    acquireRequest.set_participant_id("tab-a");
    psb::service::v1::WriteLeaseResponse acquireResponse;
    const auto acquireStatus = stub->AcquireWriteLease(&acquireCtx, acquireRequest, &acquireResponse);

    REQUIRE(acquireStatus.ok());
    REQUIRE(acquireResponse.ok());
    REQUIRE(acquireResponse.held());
    REQUIRE_FALSE(acquireResponse.lease_id().empty());
    CHECK(acquireResponse.owner_id() == "alice");
    CHECK(acquireResponse.owner_display_name() == "Alice");
    CHECK(acquireResponse.credential_type() == "individual");
    CHECK(acquireResponse.scope() == "service_instance");
    CHECK(acquireResponse.participant_count() == 1);
    CHECK(acquireResponse.ttl_ms() > 0);
    CHECK(acquireResponse.expires_at_unix_ms() > 0);

    grpc::ClientContext staleCtx;
    applyAliceGatewayMetadata(staleCtx, "stale");
    psb::service::v1::ConnectBoardRequest staleRequest;
    staleRequest.set_board_id("bench");
    psb::service::v1::ServiceCommandResponse staleResponse;
    const auto staleStatus = stub->ConnectBoard(&staleCtx, staleRequest, &staleResponse);

    CHECK_FALSE(staleStatus.ok());
    CHECK(staleStatus.error_code() == grpc::StatusCode::FAILED_PRECONDITION);
    CHECK(staleStatus.error_message().find("lease precondition") != std::string::npos);
    REQUIRE(records.size() == 1);
    CHECK(records.back().clientIdentity == "gateway:alice");
    CHECK(records.back().leaseId == "stale");

    grpc::ClientContext validCtx;
    applyAliceGatewayMetadata(validCtx, acquireResponse.lease_id());
    psb::service::v1::ConnectBoardRequest validRequest;
    validRequest.set_board_id("bench");
    psb::service::v1::ServiceCommandResponse validResponse;
    const auto validStatus = stub->ConnectBoard(&validCtx, validRequest, &validResponse);

    CHECK_FALSE(validStatus.ok());
    CHECK(validStatus.error_message().find("lease precondition") == std::string::npos);
    CHECK(validStatus.error_message().find("no response") != std::string::npos);
    REQUIRE(records.size() == 2);
    CHECK(records.back().clientIdentity == "gateway:alice");
    CHECK(records.back().leaseId == acquireResponse.lease_id());

    grpc::ClientContext getCtx;
    psb::service::v1::GetWriteLeaseRequest getRequest;
    psb::service::v1::WriteLeaseResponse getResponse;
    const auto getStatus = stub->GetWriteLease(&getCtx, getRequest, &getResponse);

    REQUIRE(getStatus.ok());
    CHECK(getResponse.ok());
    CHECK(getResponse.held());
    CHECK(getResponse.lease_id() == acquireResponse.lease_id());
    CHECK(getResponse.owner_id() == "alice");
}

TEST_CASE("gRPC server - force acquire write lease requires admin role", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_force_acquire_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::ForceAcquireWriteLeaseRequest request;
    *request.mutable_operator_() = aliceOperator();
    request.set_reason("maintenance");
    psb::service::v1::WriteLeaseResponse response;
    const auto status = stub->ForceAcquireWriteLease(&ctx, request, &response);

    REQUIRE(status.ok());
    CHECK_FALSE(response.ok());
    CHECK(response.error() == "admin role required");
    CHECK_FALSE(response.held());
}

TEST_CASE("gRPC server - admin force acquire takes over write lease", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_force_acquire_takeover");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext acquireCtx;
    psb::service::v1::AcquireWriteLeaseRequest acquireRequest;
    *acquireRequest.mutable_operator_() = aliceOperator();
    acquireRequest.set_participant_id("tab-a");
    psb::service::v1::WriteLeaseResponse acquireResponse;
    const auto acquireStatus = stub->AcquireWriteLease(&acquireCtx, acquireRequest, &acquireResponse);

    REQUIRE(acquireStatus.ok());
    REQUIRE(acquireResponse.ok());
    CHECK(acquireResponse.owner_id() == "alice");
    CHECK(acquireResponse.participant_count() == 1);

    grpc::ClientContext forceCtx;
    psb::service::v1::ForceAcquireWriteLeaseRequest forceRequest;
    *forceRequest.mutable_operator_() = adminOperator();
    forceRequest.set_reason("maintenance override");
    psb::service::v1::WriteLeaseResponse forceResponse;
    const auto forceStatus = stub->ForceAcquireWriteLease(&forceCtx, forceRequest, &forceResponse);

    REQUIRE(forceStatus.ok());
    REQUIRE(forceResponse.ok());
    CHECK(forceResponse.held());
    CHECK(forceResponse.owner_id() == "admin");
    CHECK(forceResponse.participant_count() == 0);
    CHECK(forceResponse.force_acquired());
}

TEST_CASE("gRPC client - gateway command overload sends lease metadata", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_client_gateway_metadata", 500, policy);
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    running->runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto acquired = client.acquireWriteLease(aliceGatewayContext(), "tab-a");
    REQUIRE(acquired.ok());
    REQUIRE_FALSE(acquired.lease_id().empty());

    auto stale = aliceGatewayContext("stale");
    try {
        (void)client.connectBoard("bench", stale);
        FAIL("stale gateway command should throw");
    } catch (const psb::svc::GrpcCommandError& error) {
        CHECK(error.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(error.what()).find("lease precondition") != std::string::npos);
    }
    REQUIRE(records.size() == 1);
    CHECK(records.back().clientIdentity == "gateway:alice");
    CHECK(records.back().leaseId == "stale");

    const auto current = client.getWriteLease();
    CHECK(current.ok());
    CHECK(current.lease_id() == acquired.lease_id());
}

TEST_CASE("gRPC client - gateway disconnect stale lease maps to failed precondition", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_client_disconnect_stale_lease", 500, policy);
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    running->runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto acquired = client.acquireWriteLease(aliceGatewayContext(), "tab-a");
    REQUIRE(acquired.ok());

    auto stale = aliceGatewayContext("stale");
    try {
        (void)client.disconnectBoard("bench", stale);
        FAIL("stale gateway disconnect should throw");
    } catch (const psb::svc::GrpcCommandError& error) {
        CHECK(error.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(error.what()).find("lease precondition") != std::string::npos);
    }

    REQUIRE(records.size() == 1);
    CHECK(records.back().command == "disconnect");
    CHECK(records.back().clientIdentity == "gateway:alice");
    CHECK(records.back().leaseId == "stale");
}

TEST_CASE("gRPC client - gateway set target overload sends lease metadata", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_client_target_stale_lease", 500, policy);
    std::vector<psb::svc::ServiceCommandAuditRecord> records;
    running->runtime->setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& record) {
        records.push_back(record);
    });

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto acquired = client.acquireWriteLease(aliceGatewayContext(), "tab-a");
    REQUIRE(acquired.ok());

    auto stale = aliceGatewayContext("stale");
    try {
        (void)client.setConfiguredTargetVoltage("bench", 0, 1234, stale);
        FAIL("stale gateway target command should throw");
    } catch (const psb::svc::GrpcCommandError& error) {
        CHECK(error.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(error.what()).find("lease precondition") != std::string::npos);
    }

    REQUIRE(records.size() == 1);
    CHECK(records.back().command == "set-channel-target");
    CHECK(records.back().clientIdentity == "gateway:alice");
    CHECK(records.back().leaseId == "stale");
}

TEST_CASE("gRPC server - rename board updates topology", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_rename_board", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::RenameBoardRequest request;
    request.set_previous_board_id("bench");
    request.set_next_board_id("supply");
    request.set_persist(false);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->RenameBoard(&ctx, request, &response);

    REQUIRE(status.ok());
    CHECK(response.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    CHECK(response.completed());

    psb::service::v1::GetTopologyRequest topologyRequest;
    psb::service::v1::TopologySnapshot topologyResponse;
    grpc::ClientContext topologyCtx;
    REQUIRE(stub->GetTopology(&topologyCtx, topologyRequest, &topologyResponse).ok());
    REQUIRE(topologyResponse.boards_size() == 1);
    CHECK(topologyResponse.revision() == 2);
    CHECK(topologyResponse.boards(0).board_id() == "supply");
}

TEST_CASE("gRPC server - disconnect board completes when local writes are enabled", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_disconnect_allowed", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);
    const auto response = client.disconnectBoard("bench");

    CHECK(response.status() == psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
    CHECK(response.accepted());
    CHECK(response.completed());
    CHECK(response.message() == "board disconnected");
}

TEST_CASE("gRPC server - connect board is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_connect_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::ConnectBoardRequest request;
    request.set_board_id("bench");
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->ConnectBoard(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - connect board reports failed precondition on connection failure", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_connect_failed", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    try {
        (void)client.connectBoard("bench");
        FAIL("connect should throw a command RPC error");
    } catch (const psb::svc::GrpcCommandError& error) {
        CHECK(error.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(error.what()).find("no response") != std::string::npos);
    }
}

TEST_CASE("gRPC server - reconnect board is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_reconnect_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::ReconnectBoardRequest request;
    request.set_board_id("bench");
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->ReconnectBoard(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - reconnect board reports failed precondition on connection failure", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_reconnect_failed", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.reconnectBoard("bench"));
}

TEST_CASE("gRPC server - set operating mode is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_mode_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SetOperatingModeRequest request;
    request.set_board_id("bench");
    request.set_mode(psb::service::v1::OPERATING_MODE_NORMAL);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SetOperatingMode(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - set operating mode rejects calibration", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_mode_calibration", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SetOperatingModeRequest request;
    request.set_board_id("bench");
    request.set_mode(psb::service::v1::OPERATING_MODE_CALIBRATION);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SetOperatingMode(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "calibration is outside psb-svc");
}

TEST_CASE("gRPC server - set operating mode reports failed precondition while offline", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_mode_offline", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.setOperatingMode("bench", psb::OpMode::Normal));
}

TEST_CASE("gRPC server - set channel target is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_target_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SetConfiguredTargetVoltageRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_target_voltage_raw(1234);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SetConfiguredTargetVoltage(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - set channel target reports failed precondition while offline", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_target_offline", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.setConfiguredTargetVoltage("bench", 0, 1234));
}

TEST_CASE("gRPC server - set channel target rejects raw values outside int16", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_target_range", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SetConfiguredTargetVoltageRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_target_voltage_raw(40000);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SetConfiguredTargetVoltage(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    CHECK(status.error_message() == "target voltage raw must fit int16");
}

TEST_CASE("gRPC server - output action is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_output_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendOutputActionRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_action(psb::service::v1::OUTPUT_ACTION_ENABLE);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendOutputAction(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - output action rejects protection-only action", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_output_invalid", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendOutputActionRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_action(psb::service::v1::OUTPUT_ACTION_FORCE_OUTPUT_ZERO);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendOutputAction(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    CHECK(status.error_message() == "invalid output action for host context");
}

TEST_CASE("gRPC server - output action reports failed precondition while offline", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_output_offline", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.sendOutputAction("bench", 0, psb::OutputAction::Enable));
}

TEST_CASE("gRPC server - channel fault command is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_fault_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendChannelFaultCommandRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_command(psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendChannelFaultCommand(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - channel fault command rejects unspecified command", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_fault_invalid", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendChannelFaultCommandRequest request;
    request.set_board_id("bench");
    request.set_channel_index(0);
    request.set_command(psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendChannelFaultCommand(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    CHECK(status.error_message() == "fault command must be active or history");
}

TEST_CASE("gRPC server - channel fault command reports failed precondition while offline", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_fault_offline", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.sendChannelFaultCommand("bench",
                                               0,
                                               psb::ChannelFaultCommand::ClearActiveFaultBlock));
}

TEST_CASE("gRPC server - param action is denied by default", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_param_denied");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendParamActionRequest request;
    request.set_board_id("bench");
    request.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    request.set_action(psb::service::v1::PARAM_ACTION_SAVE);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendParamAction(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    CHECK(status.error_message() == "mutating operations are disabled");
}

TEST_CASE("gRPC server - param action rejects software reset", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_param_invalid_action", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendParamActionRequest request;
    request.set_board_id("bench");
    request.set_scope(psb::service::v1::PARAM_SCOPE_SYSTEM);
    request.set_action(psb::service::v1::PARAM_ACTION_SOFTWARE_RESET);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendParamAction(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    CHECK(status.error_message() == "param action must be save, load, or factory-reset");
}

TEST_CASE("gRPC server - param action rejects unspecified scope", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_param_invalid_scope", 500, policy);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SendParamActionRequest request;
    request.set_board_id("bench");
    request.set_scope(psb::service::v1::PARAM_SCOPE_UNSPECIFIED);
    request.set_action(psb::service::v1::PARAM_ACTION_SAVE);
    psb::service::v1::ServiceCommandResponse response;

    const auto status = stub->SendParamAction(&ctx, request, &response);

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    CHECK(status.error_message() == "param scope must be system or channel");
}

TEST_CASE("gRPC server - param action reports failed precondition while offline", "[service_grpc]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_param_offline", 500, policy);

    psb::svc::GrpcClient client(running->config.socketPath);

    CHECK_THROWS(client.sendParamAction("bench", std::nullopt, psb::ParamAction::Save));
}

TEST_CASE("gRPC server - event stream replays retained events", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_event_replay");
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SubscribeEventsRequest request;
    request.set_after_sequence(1);
    auto reader = stub->SubscribeEvents(&ctx, request);

    psb::service::v1::ServiceEvent event;
    REQUIRE(reader->Read(&event));
    CHECK(event.sequence() == 2);
    CHECK(event.kind() == psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED);

    ctx.TryCancel();
    reader->Finish();
}

TEST_CASE("gRPC server - event stream reports out of range replay", "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_event_out_of_range", 1);
    auto stub = makeStub(running->config.socketPath);

    grpc::ClientContext ctx;
    psb::service::v1::SubscribeEventsRequest request;
    request.set_after_sequence(0);
    auto reader = stub->SubscribeEvents(&ctx, request);

    psb::service::v1::ServiceEvent event;
    CHECK_FALSE(reader->Read(&event));
    const auto status = reader->Finish();

    CHECK_FALSE(status.ok());
    CHECK(status.error_code() == grpc::StatusCode::OUT_OF_RANGE);
}

TEST_CASE("gRPC server - unary GetEvents returns retained events immediately without blocking",
          "[service_grpc]") {
    auto running = startServer("psb_svc_grpc_get_events");
    psb::svc::GrpcClient client(running->config.socketPath);

    const auto allEvents = client.getEvents(0, 50);
    REQUIRE(allEvents.size() >= 2);
    CHECK(allEvents.front().sequence() == 1);

    const auto limited = client.getEvents(0, 1);
    REQUIRE(limited.size() == 1);
    CHECK(limited[0].sequence() == 1);

    const auto lastSeq = allEvents.back().sequence();
    const auto start = std::chrono::steady_clock::now();
    const auto caughtUp = client.getEvents(lastSeq, 50);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
            .count();
    CHECK(caughtUp.empty());
    CHECK(elapsedMs < 100);

    auto wrapped = startServer("psb_svc_grpc_get_events_oor", 1);
    psb::svc::GrpcClient oorClient(wrapped->config.socketPath);
    CHECK_THROWS_AS(oorClient.getEvents(0, 10), psb::svc::GrpcCommandError);
}

TEST_CASE("gRPC server - SetExtEnvPollInterval validates range, policy, lease, and maps BoardSnapshot ext_env",
          "[service_grpc][ext-env]") {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = true;
    auto running = startServer("psb_svc_grpc_ext_env_interval", 500, policy);
    psb::svc::GrpcClient client(running->config.socketPath);

    // Range validation at gRPC boundary
    try {
        (void)client.setExtEnvPollInterval("bench", 3601);
        FAIL("interval > 3600 should throw INVALID_ARGUMENT");
    } catch (const psb::svc::GrpcCommandError& err) {
        CHECK(err.code() == grpc::StatusCode::INVALID_ARGUMENT);
    }

    // Valid range reaches runtime and fails cleanly when board is offline
    try {
        (void)client.setExtEnvPollInterval("bench", 10);
        FAIL("offline board should throw FAILED_PRECONDITION");
    } catch (const psb::svc::GrpcCommandError& err) {
        CHECK(err.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(err.what()) == "board offline");
    }

    // Gateway context enforces write lease precondition
    const auto acquired = client.acquireWriteLease(aliceGatewayContext(), "tab-a");
    REQUIRE(acquired.ok());
    try {
        (void)client.setExtEnvPollInterval("bench", 5, aliceGatewayContext("stale"));
        FAIL("stale lease should throw FAILED_PRECONDITION");
    } catch (const psb::svc::GrpcCommandError& err) {
        CHECK(err.code() == grpc::StatusCode::FAILED_PRECONDITION);
        CHECK(std::string(err.what()).find("lease precondition") != std::string::npos);
    }

    // Proto mapping preserves ext_env fields accurately
    psb::svc::BoardSnapshot snap;
    snap.boardId = "hvb-b";
    snap.systemInfo.sysCapFlags = psb::SysCap::EXT_ENV_SENSOR;
    snap.systemInfo.extEnvTempRaw = 234;
    snap.systemInfo.extEnvHumidityRaw = 452;
    snap.systemInfo.extEnvPressureRaw = 10132;
    snap.systemInfo.extEnvStatus = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
    snap.systemInfo.extEnvPollIntervalSec = 5;

    const auto proto = psb::svc::grpcmap::toProto(snap);
    CHECK(proto.ext_env_supported());
    CHECK(proto.ext_env_temperature_raw() == 234);
    CHECK(proto.ext_env_humidity_raw() == 452);
    CHECK(proto.ext_env_pressure_raw() == 10132);
    CHECK(proto.ext_env_status() == (psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID));
    CHECK(proto.ext_env_poll_interval_sec() == 5);
}
