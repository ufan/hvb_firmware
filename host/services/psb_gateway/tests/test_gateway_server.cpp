// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_config.h"
#include "gateway_event_relay.h"
#include "grpc_client.h"
#include "grpc_server.h"
#include "grpc_ui_backend.h"
#include "influx_push_sink.h"
#include "service_core.h"
#include "store_runtime_attachment.h"
#include "telemetry_store.h"
#include "test_temp_dir.h"
#include "ui_dispatcher.h"
#include "ui_json.h"

#include <catch2/catch_test_macros.hpp>
#include <json/json.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace {

Json::Value parseJson(const std::string& raw) {
    Json::Value val;
    REQUIRE(psb::ui::parseJsonObject(raw, val));
    return val;
}

psb::gateway::GatewayConfig makeGatewayAuthConfig(const std::string& upstreamTarget,
                                                  const std::string& upstreamApiKey = {}) {
    psb::gateway::GatewayConfig cfg = psb::gateway::GatewayConfig::defaults();
    cfg.serviceSocketPath = upstreamTarget;
    cfg.upstreamTarget = upstreamTarget;
    cfg.upstreamApiKey = upstreamApiKey;
    cfg.requireApiKey = true;
    cfg.allowWrites = true;
    cfg.allowSharedWriteLease = false;

    psb::gateway::OperatorConfig viewer;
    viewer.id = "viewer-1";
    viewer.displayName = "Viewer One";
    viewer.apiKey = "viewer-key";
    viewer.credentialType = "shared";
    viewer.roles = {"viewer"};

    psb::gateway::OperatorConfig op1;
    op1.id = "alice";
    op1.displayName = "Alice";
    op1.apiKey = "alice-key";
    op1.credentialType = "individual";
    op1.roles = {"operator"};

    psb::gateway::OperatorConfig op2;
    op2.id = "bob";
    op2.displayName = "Bob";
    op2.apiKey = "bob-key";
    op2.credentialType = "individual";
    op2.roles = {"operator"};

    psb::gateway::OperatorConfig admin;
    admin.id = "admin";
    admin.displayName = "Admin";
    admin.apiKey = "admin-key";
    admin.credentialType = "individual";
    admin.roles = {"operator", "admin"};

    cfg.operators = {viewer, op1, op2, admin};
    return cfg;
}

psb::ui::UiRequest makeReq(const std::string& method,
                           const std::string& path,
                           const std::string& apiKey = {},
                           const std::string& body = {},
                           const std::string& contentType = "application/json") {
    psb::ui::UiRequest req;
    req.method = method;
    req.path = path;
    req.body = body;
    if (!apiKey.empty()) {
        req.headers["x-psb-api-key"] = apiKey;
    }
    if (!contentType.empty() && !body.empty()) {
        req.headers["content-type"] = contentType;
    }
    return req;
}

} // namespace

TEST_CASE("psb-gateway GrpcUiBackend + PsbUiDispatcher - full REST, Store, Export, Lease-Exempt AllOutputsOff, and 501 Calibration",
          "[gateway_server][e2e]") {
    const std::string sockPath = psb::test::tempPath("gw_e2e.sock");
    const std::string topoPath = psb::test::tempPath("gw_e2e_topo.toml");
    const std::string dbPath = psb::test::tempPath("gw_e2e.sqlite");
    std::filesystem::remove(dbPath);

    const std::string topoToml = R"(
[[bus]]
name = "bus-main"
port = "/dev/does-not-exist"
baud_rate = 115200

  [[bus.board]]
  nickname = "hvb-1"
  slave_id = 1
  channel_aliases = ["Anode", "Grid"]
)";
    {
        std::ofstream out(topoPath);
        out << topoToml;
    }

    psb::svc::ServiceConfig svcCfg = psb::svc::ServiceConfig::defaults();
    svcCfg.instanceId = "gw-e2e";
    svcCfg.topologyPath = topoPath;
    svcCfg.socketPath = sockPath;
    svcCfg.allowLocalMutatingOperations = true;
    svcCfg.allowRemoteMutatingOperations = true;
    auto runtimeOpt = psb::svc::ServiceRuntime::create(svcCfg);
    REQUIRE(runtimeOpt.has_value());
    auto& runtime = **runtimeOpt;

    psb::store::TelemetryStore store;
    std::string storeErr;
    REQUIRE(store.open(dbPath, storeErr));
    store.initRetentionDefaults({7, 90});
    psb::store::InfluxPushSink sink(store, {});

    // Seed synthetic telemetry samples + event in TelemetryStore.
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    {
        psb::svc::ServiceSnapshot sampleSnap = runtime.snapshot();
        psb::svc::BoardSnapshot b;
        b.boardId = "hvb-1";
        b.state = psb::svc::BoardConnectionState::Online;
        b.systemInfo.currentUnitExp = -10;
        b.systemInfo.boardTempRaw = 295;
        b.systemInfo.boardHumidityRaw = 420;
        psb::svc::ChannelSnapshot ch;
        ch.boardId = "hvb-1";
        ch.channelIndex = 0;
        ch.online = true;
        ch.live.voltageRaw = 1250;
        ch.live.currentRaw = 340;
        ch.config.configuredTargetVRaw = 1250;
        ch.live.operationalTargetVoltageRaw = 1250;
        b.channels.push_back(ch);
        sampleSnap.boards = {b};
        REQUIRE(store.recordSnapshot(sampleSnap, nowMs - 2000));
        REQUIRE(store.recordSnapshot(sampleSnap, nowMs - 1000));
        REQUIRE(store.recordEvent(
            {1, psb::svc::ServiceEventKind::TopologyLoaded, "hvb-1", "seed-event", {}},
            nowMs - 1000));
    }

    psb::svc::GrpcServerConfig srvCfg;
    srvCfg.unixSocketPath = sockPath;
    srvCfg.tcpListenAddress = "127.0.0.1:0";
    srvCfg.allowInsecureTcp = true;
    srvCfg.requireLocalAuth = true;
    srvCfg.accessPolicy.allowLocalMutatingOperations = true;
    srvCfg.accessPolicy.allowRemoteMutatingOperations = true;
    srvCfg.authPolicy.requireApiKey = true;
    psb::svc::OperatorConfig upstreamOp;
    upstreamOp.id = "gateway-svc";
    upstreamOp.displayName = "Gateway Service";
    upstreamOp.credentialType = "individual";
    upstreamOp.apiKey = "upstream-secret";
    upstreamOp.roles = {"operator", "admin"};
    srvCfg.authPolicy.operators = {upstreamOp};
    srvCfg.daemonVersion = "e2e-svc";
    srvCfg.store = &store;
    srvCfg.influxSink = &sink;

    psb::svc::GrpcServer grpcServer(runtime, srvCfg);
    REQUIRE(grpcServer.start());
    const std::string tcpTarget = "127.0.0.1:" + std::to_string(grpcServer.boundTcpPort());

    const auto gwCfg = makeGatewayAuthConfig(tcpTarget, "upstream-secret");
    auto client = std::make_shared<psb::svc::GrpcClient>(gwCfg.upstreamClientOptions());
    psb::gateway::GrpcUiBackend backend(gwCfg, client);
    psb::ui::PsbUiDispatcher dispatcher(backend);

    // 1. Calibration routes return HTTP 501 permanently unsupported.
    {
        const auto cal = dispatcher.dispatch(makeReq("POST", "/api/calibration/unlock", "admin-key", "{}"));
        CHECK(cal.status == 501);
        CHECK(cal.body.find("permanently unsupported") != std::string::npos);
    }

    // 2. Embedded web UI SPA assets served over / without auth.
    {
        const auto root = dispatcher.dispatch(makeReq("GET", "/"));
        CHECK(root.status == 200);
        CHECK(root.contentType.find("text/html") != std::string::npos);
        CHECK(root.body.find("<html") != std::string::npos);
    }

    // 3. Static dir override serves disk index.html when configured.
    {
        const std::string staticDir = psb::test::tempPath("gw_static_override");
        std::filesystem::create_directories(staticDir);
        std::ofstream(staticDir + "/index.html") << "<!doctype html><html><body>CUSTOM_GW</body></html>";
        psb::ui::PsbUiDispatcher staticDisp(backend, {staticDir});
        const auto custom = staticDisp.dispatch(makeReq("GET", "/"));
        CHECK(custom.status == 200);
        CHECK(custom.body.find("CUSTOM_GW") != std::string::npos);
    }

    // 4. Auth discovery & RBAC
    {
        const auto status = dispatcher.dispatch(makeReq("GET", "/api/auth/status"));
        REQUIRE(status.status == 200);
        const auto j = parseJson(status.body);
        CHECK(j["authRequired"] == true);
        CHECK(j["authenticated"] == false);

        CHECK(dispatcher.dispatch(makeReq("GET", "/api/snapshot")).status == 401);
        CHECK(dispatcher.dispatch(makeReq("GET", "/api/me", "viewer-key")).status == 200);
        CHECK(dispatcher.dispatch(makeReq("POST", "/api/hv/all-off", "viewer-key", "{}")).status == 403);
    }

    // 5. Health, Bootstrap, Snapshot, Metrics & Serial Ports parity
    {
        const auto h = dispatcher.dispatch(makeReq("GET", "/api/health", "viewer-key"));
        REQUIRE(h.status == 200);
        const auto hj = parseJson(h.body);
        CHECK(hj["ok"] == true);
        CHECK(hj["instanceId"] == "gw-e2e");
        CHECK(hj["sampleCount"].asInt64() == 2);

        const auto snap = dispatcher.dispatch(makeReq("GET", "/api/snapshot", "viewer-key"));
        REQUIRE(snap.status == 200);
        const auto sj = parseJson(snap.body);
        REQUIRE(sj["boards"].size() == 1);
        CHECK(sj["boards"][0]["boardId"] == "hvb-1");
        CHECK(sj["boards"][0]["busName"] == "bus-main");

        const auto boot = dispatcher.dispatch(makeReq("GET", "/api/bootstrap", "alice-key"));
        REQUIRE(boot.status == 200);
        const auto bj = parseJson(boot.body);
        CHECK(bj["auth"]["operator"]["id"] == "alice");

        const auto metrics = dispatcher.dispatch(makeReq("GET", "/metrics", "viewer-key"));
        REQUIRE(metrics.status == 200);
        CHECK(metrics.body.find("psb_monitor_store_samples_total 2") != std::string::npos);

        const auto ports = dispatcher.dispatch(makeReq("GET", "/api/serial/ports", "viewer-key"));
        REQUIRE(ports.status == 200);
        const auto pj = parseJson(ports.body);
        CHECK(pj["baudRates"].size() > 0);
    }

    // 6. Write lease + Lease-Exempt AllOutputsOff
    std::string aliceLeaseId;
    {
        const auto acq = dispatcher.dispatch(
            makeReq("POST", "/api/lease/acquire", "alice-key", R"({"participantId":"tab-a"})"));
        REQUIRE(acq.status == 200);
        const auto aj = parseJson(acq.body);
        REQUIRE(aj["ok"] == true);
        aliceLeaseId = aj["leaseId"].asString();
        REQUIRE_FALSE(aliceLeaseId.empty());

        // Bob cannot mutate while Alice holds lease (409 Conflict).
        const auto conflict = dispatcher.dispatch(
            makeReq("POST",
                    "/api/boards/hvb-1/startup-policy",
                    "bob-key",
                    R"({"startupChannelPolicy":1})"));
        CHECK(conflict.status == 409);

        // Bob CAN invoke lease-exempt emergency safety all-off even while Alice holds lease!
        const auto allOff = dispatcher.dispatch(
            makeReq("POST", "/api/safety/all-off", "bob-key", R"({"immediate":true})"));
        REQUIRE(allOff.status == 200);
        CHECK(parseJson(allOff.body)["ok"] == true);

        const auto hvAllOff = dispatcher.dispatch(
            makeReq("POST", "/api/hv/all-off", "bob-key", R"({"immediate":false})"));
        REQUIRE(hvAllOff.status == 200);

        // With Alice's expectedLeaseId, topology mutation succeeds end-to-end.
        const auto patch = dispatcher.dispatch(
            makeReq("PATCH",
                    "/api/topology/boards/hvb-1",
                    "alice-key",
                    R"({"expectedLeaseId":")" + aliceLeaseId +
                        R"(","channelAliases":["Cathode","Screen"]})"));
        REQUIRE(patch.status == 200);
        CHECK(parseJson(patch.body)["completed"] == true);
    }

    // 7. History, Events, Retention, Prune & CSV/SQLite Export over gRPC
    {
        const std::string fromStr = std::to_string(nowMs - 60000);
        const std::string toStr = std::to_string(nowMs + 5000);
        const auto series = dispatcher.dispatch(makeReq("GET",
                                                        "/api/history/series?board=hvb-1&ch=0&from=" +
                                                            fromStr + "&to=" + toStr,
                                                        "viewer-key"));
        REQUIRE(series.status == 200);
        CHECK(parseJson(series.body)["points"].size() == 2);

        const auto hist = dispatcher.dispatch(makeReq("GET",
                                                      "/api/history/histogram?board=hvb-1&ch=0&from=" +
                                                          fromStr + "&to=" + toStr,
                                                      "viewer-key"));
        REQUIRE(hist.status == 200);
        CHECK(parseJson(hist.body)["voltage"]["sampleCount"].asInt64() == 2);

        const auto storedEvents =
            dispatcher.dispatch(makeReq("GET", "/api/events?from=" + fromStr + "&to=" + toStr, "viewer-key"));
        REQUIRE(storedEvents.status == 200);
        CHECK(parseJson(storedEvents.body)["events"].size() == 1);

        const auto ret = dispatcher.dispatch(
            makeReq("POST",
                    "/api/storage/retention",
                    "alice-key",
                    R"({"expectedLeaseId":")" + aliceLeaseId +
                        R"(","rawRetentionDays":14,"rollupRetentionDays":180})"));
        REQUIRE(ret.status == 200);
        CHECK(parseJson(ret.body)["retention"]["rawRetentionDays"] == 14);

        const auto prune = dispatcher.dispatch(
            makeReq("POST",
                    "/api/storage/prune",
                    "alice-key",
                    R"({"expectedLeaseId":")" + aliceLeaseId + R"("})"));
        REQUIRE(prune.status == 200);
        CHECK(parseJson(prune.body)["ok"] == true);

        const auto csv = dispatcher.dispatch(makeReq("GET",
                                                     "/api/export/csv?board=hvb-1&ch=0&from=" +
                                                         fromStr + "&to=" + toStr,
                                                     "viewer-key"));
        REQUIRE(csv.status == 200);
        CHECK(csv.contentType.find("text/csv") != std::string::npos);
        CHECK(csv.body.find("hvb-1") != std::string::npos);

        const auto sqlite = dispatcher.dispatch(makeReq("GET", "/api/export/sqlite", "viewer-key"));
        REQUIRE(sqlite.status == 200);
        CHECK(sqlite.contentType == "application/x-sqlite3");
        REQUIRE(sqlite.body.size() >= 16);
        CHECK(sqlite.body.rfind("SQLite format 3", 0) == 0);
    }

    grpcServer.stop();
}

TEST_CASE("psb-gateway anonymous bench write mode (require_api_key=false)",
          "[gateway_server][e2e]") {
    const std::string sockPath = psb::test::tempPath("gw_anon_bench.sock");
    const std::string topoPath = psb::test::tempPath("gw_anon_bench_topo.toml");
    const std::string dbPath = psb::test::tempPath("gw_anon_bench.sqlite");
    std::filesystem::remove(dbPath);

    {
        std::ofstream out(topoPath);
        out << R"(
[[bus]]
name = "bus-main"
port = "/dev/does-not-exist"
baud_rate = 115200

  [[bus.board]]
  nickname = "hvb-1"
  slave_id = 1
  channel_aliases = ["Anode", "Grid"]
)";
    }

    psb::svc::ServiceConfig svcCfg = psb::svc::ServiceConfig::defaults();
    svcCfg.instanceId = "gw-anon-bench";
    svcCfg.topologyPath = topoPath;
    svcCfg.socketPath = sockPath;
    svcCfg.allowLocalMutatingOperations = true;
    svcCfg.allowRemoteMutatingOperations = true;
    auto runtimeOpt = psb::svc::ServiceRuntime::create(svcCfg);
    REQUIRE(runtimeOpt.has_value());
    auto& runtime = **runtimeOpt;

    psb::store::TelemetryStore store;
    std::string storeErr;
    REQUIRE(store.open(dbPath, storeErr));
    store.initRetentionDefaults({7, 90});
    psb::store::InfluxPushSink sink(store, {});

    psb::svc::GrpcServerConfig srvCfg;
    srvCfg.unixSocketPath = sockPath;
    srvCfg.requireLocalAuth = false;
    srvCfg.accessPolicy.allowLocalMutatingOperations = true;
    srvCfg.accessPolicy.allowRemoteMutatingOperations = true;
    srvCfg.daemonVersion = "anon-bench-svc";
    srvCfg.store = &store;
    srvCfg.influxSink = &sink;

    psb::svc::GrpcServer grpcServer(runtime, srvCfg);
    REQUIRE(grpcServer.start());

    const std::string unixTarget = "unix://" + sockPath;

    // 1. require_api_key=false + allow_writes=false remains strictly read-only.
    {
        psb::gateway::GatewayConfig roCfg = psb::gateway::GatewayConfig::defaults();
        roCfg.serviceSocketPath = unixTarget;
        roCfg.upstreamTarget = unixTarget;
        roCfg.requireApiKey = false;
        roCfg.allowWrites = false;

        auto client = std::make_shared<psb::svc::GrpcClient>(roCfg.upstreamClientOptions());
        psb::gateway::GrpcUiBackend backend(roCfg, client);
        psb::ui::PsbUiDispatcher dispatcher(backend);

        const auto st = dispatcher.dispatch(makeReq("GET", "/api/auth/status"));
        REQUIRE(st.status == 200);
        const auto sj = parseJson(st.body);
        CHECK(sj["authRequired"] == false);
        CHECK(sj["allowWrites"] == false);
        CHECK(sj["canWrite"] == false);

        const auto denied = dispatcher.dispatch(
            makeReq("PATCH",
                    "/api/topology/boards/hvb-1",
                    "",
                    R"({"channelAliases":["Blocked"]})"));
        CHECK(denied.status == 403);
    }

    // 2. require_api_key=false + allow_writes=true enables passwordless bench writes
    //    via an auto-acquired anonymous gateway lease while respecting other lease holders.
    {
        psb::gateway::GatewayConfig rwCfg = psb::gateway::GatewayConfig::defaults();
        rwCfg.serviceSocketPath = unixTarget;
        rwCfg.upstreamTarget = unixTarget;
        rwCfg.requireApiKey = false;
        rwCfg.allowWrites = true;
        rwCfg.allowSharedWriteLease = true;

        auto client = std::make_shared<psb::svc::GrpcClient>(rwCfg.upstreamClientOptions());
        psb::gateway::GrpcUiBackend backend(rwCfg, client);
        psb::ui::PsbUiDispatcher dispatcher(backend);

        const auto st = dispatcher.dispatch(makeReq("GET", "/api/auth/status"));
        REQUIRE(st.status == 200);
        const auto sj = parseJson(st.body);
        CHECK(sj["authRequired"] == false);
        CHECK(sj["authenticated"] == true);
        CHECK(sj["allowWrites"] == true);
        CHECK(sj["canWrite"] == true);
        CHECK(sj["operator"]["id"] == "anonymous");

        const auto boot = dispatcher.dispatch(makeReq("GET", "/api/bootstrap"));
        REQUIRE(boot.status == 200);
        CHECK(parseJson(boot.body)["auth"]["canWrite"] == true);

        const auto patch = dispatcher.dispatch(
            makeReq("PATCH",
                    "/api/topology/boards/hvb-1",
                    "",
                    R"({"channelAliases":["Drift","Gem1"]})"));
        REQUIRE(patch.status == 200);
        CHECK(parseJson(patch.body)["completed"] == true);

        const auto ret = dispatcher.dispatch(
            makeReq("POST",
                    "/api/storage/retention",
                    "",
                    R"({"rawRetentionDays":10,"rollupRetentionDays":120})"));
        REQUIRE(ret.status == 200);
        CHECK(parseJson(ret.body)["retention"]["rawRetentionDays"] == 10);

        const auto prune = dispatcher.dispatch(makeReq("POST", "/api/storage/prune", "", "{}"));
        REQUIRE(prune.status == 200);
        CHECK(parseJson(prune.body)["ok"] == true);

        const auto allOff = dispatcher.dispatch(
            makeReq("POST", "/api/safety/all-off", "", R"({"immediate":true})"));
        REQUIRE(allOff.status == 200);
        CHECK(parseJson(allOff.body)["ok"] == true);

        // Release anonymous lease, then let an authenticated operator take the lease;
        // subsequent anonymous mutations must fail with 409 rather than overriding.
        psb::svc::GatewayCommandContext anonCtx;
        anonCtx.operatorId = "anonymous";
        anonCtx.displayName = "Anonymous";
        anonCtx.credentialType = "shared";
        anonCtx.roles = {"operator"};
        REQUIRE(client->releaseWriteLease(anonCtx).ok());

        psb::svc::GatewayCommandContext aliceCtx;
        aliceCtx.operatorId = "alice";
        aliceCtx.displayName = "Alice";
        aliceCtx.credentialType = "individual";
        aliceCtx.roles = {"operator"};
        REQUIRE(client->acquireWriteLease(aliceCtx, "alice-tab").ok());

        const auto conflict = dispatcher.dispatch(
            makeReq("PATCH",
                    "/api/topology/boards/hvb-1",
                    "",
                    R"({"channelAliases":["ShouldConflict"]})"));
        CHECK(conflict.status == 409);

        psb::gateway::GatewayEventRelay relay(client, 2);
        CHECK(relay.canAcceptSubscriber());
        CHECK(relay.subscriberCount() == 0);
        const std::string f1 = relay.buildLiveSnapshotFrame();
        const std::string f2 = relay.buildLiveSnapshotFrame();
        CHECK(f1.rfind("event: snapshot\ndata: ", 0) == 0);
        CHECK(f2.rfind("event: snapshot\ndata: ", 0) == 0);
        CHECK(f1.find("hvb-1") != std::string::npos);
        CHECK(f2.find("hvb-1") != std::string::npos);
    }

    grpcServer.stop();
}
