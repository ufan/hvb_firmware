// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "asset_decompress.h"
#include "embedded_assets.h"
#include "in_process_ui_backend.h"
#include "register_map.h"
#include "service_config.h"
#include "sha256.h"
#include "test_temp_dir.h"
#include "ui_dispatcher.h"
#include "ui_json.h"

#include <catch2/catch_test_macros.hpp>
#include <json/json.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace psb::ui;

namespace {

Json::Value parseJson(const std::string& raw) {
    Json::Value out;
    std::string err;
    REQUIRE(parseJsonObject(raw, out, &err));
    return out;
}

std::string toJsonString(const Json::Value& v) {
    return serializeJson(v);
}

void initVirtualBoardArrays(uint16_t* input, uint16_t* holding, int numChannels = 2) {
    std::fill(input, input + 1200, uint16_t{0});
    std::fill(holding, holding + 1200, uint16_t{0});

    input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input[SYS_VARIANT_ID] = 1;
    input[SYS_BOARD_HW_REVISION] = 1;
    input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(numChannels);
    input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << numChannels) - 1u);
    input[SYS_BOARD_TEMPERATURE] = 265;
    input[SYS_BOARD_HUMIDITY] = 430;
    input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));
    input[SYS_CAPABILITY_FLAGS] =
        psb::SysCap::AUTOMATIC_MODE | psb::SysCap::ENV_SENSOR | psb::SysCap::EXT_ENV_SENSOR;
    input[SYS_EXT_ENV_TEMPERATURE] = 242;
    input[SYS_EXT_ENV_HUMIDITY] = 455;
    input[SYS_EXT_ENV_PRESSURE] = 10125;
    input[SYS_EXT_ENV_STATUS] = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;

    holding[psb::reg::sysAddr(SYS_SLAVE_ADDRESS)] = 1;
    holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] = static_cast<uint16_t>(psb::OpMode::Normal);
    holding[psb::reg::sysAddr(SYS_EXT_ENV_POLL_INTERVAL)] = 5;

    for (int ch = 0; ch < numChannels; ++ch) {
        const uint16_t base = psb::reg::chAddr(ch, 0);
        input[base + CH_CAPABILITY_FLAGS] =
            CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
            CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        psb::reg::int32ToRegs(120000 + ch * 10000, input[base + CH_MEASURED_VOLTAGE_HI],
                              input[base + CH_MEASURED_VOLTAGE_LO]);
        psb::reg::int32ToRegs(2500 + ch * 500, input[base + CH_MEASURED_CURRENT_HI],
                              input[base + CH_MEASURED_CURRENT_LO]);
        psb::reg::int32ToRegs(120000 + ch * 10000, input[base + CH_OPER_TARGET_VOLTAGE_HI],
                              input[base + CH_OPER_TARGET_VOLTAGE_LO]);
        input[base + CH_STATUS_BITS] =
            psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;

        psb::reg::int32ToRegs(120000 + ch * 10000, holding[base + CH_CFG_TARGET_VOLTAGE_HI],
                              holding[base + CH_CFG_TARGET_VOLTAGE_LO]);
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_OUTPUT_CAL_K_HI],
                               holding[base + CH_OUTPUT_CAL_K_LO]);
        holding[base + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_V_CAL_K_HI],
                               holding[base + CH_MEASURED_V_CAL_K_LO]);
        holding[base + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_I_CAL_K_HI],
                               holding[base + CH_MEASURED_I_CAL_K_LO]);
        holding[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
    }
}

std::set<std::string> listTempTomlFiles() {
    std::set<std::string> files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::temp_directory_path(), ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const auto name = entry.path().filename().string();
        if (name.rfind("psb_monitor_", 0) == 0 && entry.path().extension() == ".toml") {
            files.insert(name);
        }
    }
    return files;
}

class SimulatedAuthBackend final : public IPsbUiBackend {
public:
    SimulatedAuthBackend() {
        psb::BusConfig bus;
        bus.name = "bus1";
        bus.port = "/dev/test-sim-0";
        bus.baudRate = 115200;
        bus.boards.push_back({"hvb-1", 1, {"cathode", "anode"}});
        m_topo.buses.push_back(bus);

        m_snap.serviceInstanceId = "sim-auth";
        m_snap.topologyRevision = 3;
        m_snap.topologyPath = "/etc/psb/topology.toml";
        m_snap.topology = psb::svc::makeTopologySnapshot(m_topo, m_snap.topologyRevision);

        psb::svc::BoardSnapshot b;
        b.boardId = "hvb-1";
        b.port = bus.port;
        b.baudRate = bus.baudRate;
        b.slaveId = 1;
        b.state = psb::svc::BoardConnectionState::Online;
        b.systemInfo.variantId = 1;
        b.systemInfo.supportedChannels = 1;
        psb::svc::ChannelSnapshot ch;
        ch.boardId = "hvb-1";
        ch.channelIndex = 0;
        ch.name = "cathode";
        ch.online = true;
        b.channels.push_back(ch);
        m_snap.boards.push_back(std::move(b));
    }

    UiHealthInfo health() const override {
        UiHealthInfo h;
        h.ok = true;
        h.status = "ok";
        h.instanceId = m_snap.serviceInstanceId;
        h.boardsOnline = 1;
        h.boardsTotal = 1;
        h.topologyRevision = m_snap.topologyRevision;
        return h;
    }
    psb::svc::ServiceSnapshot snapshot() const override { return m_snap; }
    psb::TopologyConfig topologyConfig() const override { return m_topo; }
    std::string topologyPath() const override { return m_snap.topologyPath; }
    psb::svc::EventReplay eventsAfter(uint64_t) const override { return {}; }
    uint64_t latestEventSequence() const override { return 0; }

    UiAuthStatus authStatus(const std::string& apiKey, bool peerIsLocal) const override {
        UiAuthStatus out;
        out.authRequired = true;
        out.allowWrites = peerIsLocal || allowRemoteWrites;
        out.allowSharedWriteLease = allowSharedLease;

        if (apiKey == "viewer-key") {
            out.authenticated = true;
            out.canRead = true;
            out.canWrite = false;
            out.canForceLease = false;
            out.operatorIdentity = {"viewer1", "Viewer", psb::svc::CredentialType::Individual,
                                    {psb::svc::OperatorRole::Viewer}};
        } else if (apiKey == "alice-key") {
            out.authenticated = true;
            out.canRead = true;
            out.canWrite = out.allowWrites;
            out.canForceLease = false;
            out.operatorIdentity = {"alice", "Alice", psb::svc::CredentialType::Individual,
                                    {psb::svc::OperatorRole::Operator}};
        } else if (apiKey == "bob-key") {
            out.authenticated = true;
            out.canRead = true;
            out.canWrite = out.allowWrites;
            out.canForceLease = false;
            out.operatorIdentity = {"bob", "Bob", psb::svc::CredentialType::Individual,
                                    {psb::svc::OperatorRole::Operator}};
        } else if (apiKey == "shared-key") {
            out.authenticated = true;
            out.canRead = true;
            out.canWrite = out.allowWrites;
            out.canForceLease = false;
            out.operatorIdentity = {"shared-op", "Shared", psb::svc::CredentialType::Shared,
                                    {psb::svc::OperatorRole::Operator}};
        } else if (apiKey == "admin-key") {
            out.authenticated = true;
            out.canRead = true;
            out.canWrite = out.allowWrites;
            out.canForceLease = true;
            out.operatorIdentity = {"root", "Admin", psb::svc::CredentialType::Individual,
                                    {psb::svc::OperatorRole::Operator, psb::svc::OperatorRole::Admin}};
        } else {
            out.authenticated = false;
            out.canRead = false;
            out.canWrite = false;
            out.canForceLease = false;
            out.reason = "unauthorized";
        }
        return out;
    }

    psb::svc::WriteLeaseState writeLeaseStatus() override {
        return m_lease.status(std::chrono::system_clock::now());
    }

    UiLeaseResult acquireWriteLease(const UiMutationRequest& req) override {
        const auto id = leaseIdFor(req);
        const auto d = m_lease.acquire(id, req.participantId, std::chrono::system_clock::now(),
                                       std::chrono::seconds(30));
        return {d.allowed, d.reason, d.state};
    }
    UiLeaseResult renewWriteLease(const UiMutationRequest& req) override {
        const auto id = leaseIdFor(req);
        const auto d = m_lease.renew(id, req.participantId, req.expectedLeaseId,
                                     std::chrono::system_clock::now(), std::chrono::seconds(30));
        return {d.allowed, d.reason, d.state};
    }
    UiLeaseResult releaseWriteLease(const UiMutationRequest& req) override {
        const auto d = m_lease.release(leaseIdFor(req), std::chrono::system_clock::now());
        return {d.allowed, d.reason, d.state};
    }
    UiLeaseResult closeWriteLeaseParticipant(const UiMutationRequest& req) override {
        const auto d = m_lease.closeParticipant(
            leaseIdFor(req), req.participantId, std::chrono::system_clock::now());
        return {d.allowed, d.reason, d.state};
    }
    UiLeaseResult forceAcquireWriteLease(const UiMutationRequest& req, const std::string& reason) override {
        const auto d = m_lease.forceAcquire(leaseIdFor(req), std::chrono::system_clock::now(),
                                            std::chrono::seconds(30), reason);
        return {d.allowed, d.reason, d.state};
    }
    UiLeaseResult forceReleaseWriteLease(const UiMutationRequest& req, const std::string& reason) override {
        const auto d = m_lease.forceRelease(leaseIdFor(req), std::chrono::system_clock::now(), reason);
        return {d.allowed, d.reason, d.state};
    }

    std::vector<psb::svc::SerialPortEntry> listSerialPorts() const override { return {}; }
    std::vector<int> availableBaudRates() const override { return {115200}; }
    psb::svc::SerialScanResult scanSerialPort(const std::string&, int, int, int,
                                              const UiMutationRequest&) override {
        return {true, "", {}};
    }
    psb::svc::ServiceCommandResult replaceTopology(psb::TopologyConfig t, bool,
                                                   const UiMutationRequest&) override {
        m_topo = std::move(t);
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "topology replaced"};
    }
    psb::svc::ServiceCommandResult saveTopology(const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "topology saved"};
    }
    psb::svc::ServiceCommandResult addBoard(const std::string&, const std::string&, int, int,
                                            const std::string&, bool, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "added"};
    }
    psb::svc::ServiceCommandResult removeBoard(const std::string&, bool, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "removed"};
    }
    psb::svc::ServiceCommandResult renameBoard(const std::string&, const std::string&, bool,
                                               const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "renamed"};
    }
    psb::svc::ServiceCommandResult setBoardChannelAliases(const std::string&,
                                                          const std::vector<std::string>&,
                                                          bool,
                                                          const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "aliases"};
    }
    psb::svc::ServiceCommandResult addGroup(const std::string&, bool, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "group"};
    }
    psb::svc::ServiceCommandResult removeGroup(const std::string&, bool, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "group"};
    }
    psb::svc::ServiceCommandResult renameGroup(const std::string&, const std::string&, bool,
                                               const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "group"};
    }
    psb::svc::ServiceCommandResult addGroupChannel(const std::string&, const std::string&, int,
                                                   const std::string&, bool,
                                                   const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "gc"};
    }
    psb::svc::ServiceCommandResult removeGroupChannel(const std::string&, const std::string&, bool,
                                                      const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "gc"};
    }
    psb::svc::ServiceCommandResult renameGroupChannel(const std::string&, const std::string&,
                                                      const std::string&, bool,
                                                      const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "gc"};
    }

    psb::svc::ServiceCommandResult connectBoard(const std::string& boardId,
                                                const UiMutationRequest& req) override {
        lastExpectedLeaseId = req.expectedLeaseId;
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "connected " + boardId};
    }
    psb::svc::ServiceCommandResult reconnectBoard(const std::string&, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "reconnected"};
    }
    psb::svc::ServiceCommandResult disconnectBoard(const std::string&, const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "disconnected"};
    }
    psb::svc::ServiceCommandResult setOperatingMode(const std::string&, psb::OpMode mode,
                                                    const UiMutationRequest&) override {
        if (mode == psb::OpMode::Calibration) {
            return {psb::svc::ServiceCommandStatus::Rejected, false, false, "calibration disabled"};
        }
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "mode set"};
    }
    psb::svc::ServiceCommandResult setStartupChannelPolicy(const std::string&, uint16_t,
                                                           const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "policy"};
    }
    psb::svc::ServiceCommandResult setExtEnvPollInterval(const std::string&, uint16_t,
                                                         const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "interval"};
    }
    psb::svc::ServiceCommandResult sendParamAction(const std::string&, std::optional<int>,
                                                   psb::ParamAction act,
                                                   const UiMutationRequest&) override {
        if (act == psb::ParamAction::SoftwareReset) {
            return {psb::svc::ServiceCommandStatus::Rejected, false, false, "reset disabled"};
        }
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "param"};
    }
    psb::svc::ServiceCommandResult setConfiguredTargetVoltage(const std::string&, int, int32_t,
                                                              const UiMutationRequest& req) override {
        lastExpectedLeaseId = req.expectedLeaseId;
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "target set"};
    }
    psb::svc::ServiceCommandResult sendOutputAction(const std::string&, int, psb::OutputAction,
                                                    const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "output"};
    }
    psb::svc::ServiceCommandResult sendChannelFaultCommand(const std::string&, int,
                                                           psb::ChannelFaultCommand,
                                                           const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "fault"};
    }
    psb::svc::ServiceCommandResult setChannelRampConfig(const std::string&, int, uint32_t, uint16_t,
                                                        uint32_t, uint16_t,
                                                        const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "ramp"};
    }
    psb::svc::ServiceCommandResult setChannelCurrentProtection(const std::string&, int,
                                                               psb::ProtectionMode, psb::OutputAction,
                                                               int32_t, uint16_t, uint32_t,
                                                               const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "prot"};
    }
    psb::svc::ServiceCommandResult setChannelRecovery(const std::string&, int, psb::RecoveryPolicy,
                                                      uint16_t, uint16_t, uint16_t,
                                                      const UiMutationRequest&) override {
        return {psb::svc::ServiceCommandStatus::Completed, true, true, "rec"};
    }
    std::vector<psb::svc::AllOffItemResult> allOutputsOff(
        bool immediate,
        const std::string&,
        const std::string&,
        const psb::svc::ServiceRequestContext& ctx) override {
        allOffCalls++;
        lastAllOffImmediate = immediate;
        lastAllOffOperator = ctx.operatorId;
        return {{"hvb-1", 0, {psb::svc::ServiceCommandStatus::Completed, true, true, "off"}}};
    }

    psb::store::SeriesResult querySeries(const std::string& b, int ch, int64_t, int64_t, int) const override {
        psb::store::SeriesResult r;
        r.boardId = b;
        r.ch = ch;
        r.tier = "raw";
        return r;
    }
    psb::store::HistogramResult queryHistogram(const std::string& b, int ch, int64_t, int64_t, int) const override {
        psb::store::HistogramResult r;
        r.boardId = b;
        r.ch = ch;
        return r;
    }
    std::vector<psb::store::SearchEpisode> searchEpisodes(
        const std::string&, int, const std::string&, int64_t, int64_t, int, int,
        const std::string&, int) const override {
        return {};
    }
    std::vector<psb::store::StoredEvent> queryEvents(int64_t, int64_t, int) const override {
        return {};
    }
    psb::store::RetentionConfig getRetentionConfig() const override { return {}; }
    psb::store::PruneResult lastPruneResult() const override { return {}; }
    bool setRetentionConfig(const psb::store::RetentionConfig&, const UiMutationRequest&, std::string&) override {
        return true;
    }
    psb::store::PruneResult pruneStorageNow(const UiMutationRequest&) override { return {}; }
    std::string exportCsv(const std::string&, int, int64_t, int64_t) const override { return "ts_ms\n"; }
    bool exportSqliteSnapshot(std::string& bytesOut, std::string&) override {
        bytesOut = "SQLite format 3";
        return true;
    }
    std::string formatMetrics() const override { return "psb_board_online{board=\"hvb-1\"} 1\n"; }

    bool allowRemoteWrites = true;
    bool allowSharedLease = false;
    int allOffCalls = 0;
    bool lastAllOffImmediate = false;
    std::string lastAllOffOperator;
    std::string lastExpectedLeaseId;

private:
    static psb::svc::OperatorLeaseIdentity leaseIdFor(const UiMutationRequest& req) {
        psb::svc::OperatorLeaseIdentity id;
        if (req.operatorIdentity.has_value()) {
            id.operatorId = req.operatorIdentity->id;
            id.displayName = req.operatorIdentity->displayName;
            id.credentialType = psb::svc::toString(req.operatorIdentity->credentialType);
        }
        return id;
    }

    psb::TopologyConfig m_topo;
    psb::svc::ServiceSnapshot m_snap;
    psb::svc::WriteLeaseManager m_lease;
};

} // namespace

TEST_CASE("Psb::UiApi embedded assets decompress cleanly and MIME lookup handles extensions",
          "[psb_ui_api][assets]") {
    CHECK(guessMimeType("/") == "application/octet-stream");
    CHECK(guessMimeType("/index.html") == "text/html; charset=utf-8");
    CHECK(guessMimeType("/assets/APP.JS?v=1") == "application/javascript; charset=utf-8");
    CHECK(guessMimeType("/assets/style.css") == "text/css; charset=utf-8");
    CHECK(guessMimeType("/favicon.ico") == "image/x-icon");
    CHECK(guessMimeType("/topology.toml") == "application/toml; charset=utf-8");
    CHECK(guessMimeType("/export.csv") == "text/csv; charset=utf-8");

    REQUIRE(findEmbeddedAsset("/") != nullptr);
    REQUIRE(findEmbeddedAsset("/index.html") == findEmbeddedAsset("/"));

    for (const auto& asset : kEmbeddedAssets) {
        std::string inflated;
        REQUIRE(gunzipAssetBytes(asset.gzipData, asset.gzipSize, inflated));
        CHECK(inflated.size() == asset.rawSize);
    }

    std::string bad;
    CHECK_FALSE(gunzipAssetBytes(nullptr, 0, bad));
    const uint8_t garbage[4] = {0x01, 0x02, 0x03, 0x04};
    CHECK_FALSE(gunzipAssetBytes(garbage, sizeof(garbage), bad));

    // Check Case-Insensitive header lookup on UiRequest
    UiRequest req;
    req.headers["X-PSB-API-Key"] = "secret-123";
    CHECK(req.headerValue("x-psb-api-key") == "secret-123");
    CHECK(req.headerValue("X-Psb-Api-Key") == "secret-123");
    CHECK_FALSE(req.findHeader("missing").has_value());
}

TEST_CASE("PsbUiDispatcher routes full in-process lifecycle, virtual board controls, SQLite exports, and zero temp TOML files",
          "[psb_ui_api][dispatcher][in_process]") {
    const std::string topoPath = psb::test::tempPath("ui_api_topo.toml");
    const std::string fakePort = "/dev/test-ui-api-0";

    InProcessUiConfig cfg = InProcessUiConfig::defaults();
    cfg.instanceId = "ui-test-inst";
    cfg.ephemeral = true; // opens :memory:
    cfg.topologyPath = topoPath;
    cfg.port = fakePort;
    cfg.pollIntervalMs = 120;
    cfg.connectTimeoutMs = 100;

    // Seed single-board topology and attach test arrays before starting
    {
        auto initialTopo = psb::TopologyConfig::singleBoard(fakePort, 115200, 1, "hvb-main");
        initialTopo.buses[0].boards[0].channelAliases = {"cathode", "guard"};
        REQUIRE(initialTopo.save(topoPath));
    }

    InProcessUiBackend backend;
    std::string err;
    REQUIRE(backend.init(cfg, err));
    REQUIRE(err.empty());
    REQUIRE(backend.runtime() != nullptr);
    REQUIRE(backend.store() != nullptr);

    uint16_t input[1200] = {};
    uint16_t holding[1200] = {};
    initVirtualBoardArrays(input, holding, 2);
    auto sharedBus = backend.runtime()->sharedBusForEndpoint(fakePort, 115200);
    REQUIRE(sharedBus != nullptr);
    sharedBus->bus->attachTestArrays(1, input, holding, 1200);

    REQUIRE(backend.start());
    struct StopGuard {
        InProcessUiBackend& b;
        ~StopGuard() { b.stop(); }
    } guard{backend};

    PsbUiDispatcher dispatcher(backend);

    // 1. CORS Origin enforcement, OPTIONS & Calibration 501
    {
        const auto optNoOrigin = dispatcher.dispatch({"OPTIONS", "/api/snapshot", {}, {}, "", true});
        CHECK(optNoOrigin.status == 204);
        CHECK(optNoOrigin.headers.find("Access-Control-Allow-Origin") == optNoOrigin.headers.end());

        const auto optSameOrigin = dispatcher.dispatch(
            {"OPTIONS", "/api/safety/all-off", {},
             {{"Origin", "http://127.0.0.1:8080"}, {"Host", "127.0.0.1:8080"}}, "", true});
        CHECK(optSameOrigin.status == 204);
        CHECK(optSameOrigin.headers.at("Access-Control-Allow-Origin") == "http://127.0.0.1:8080");
        CHECK(optSameOrigin.headers.at("Vary") == "Origin");

        const auto optCrossOrigin = dispatcher.dispatch(
            {"OPTIONS", "/api/safety/all-off", {},
             {{"Origin", "https://evil.example"}, {"Host", "127.0.0.1:8080"}}, "", true});
        CHECK(optCrossOrigin.status == 403);
        CHECK(optCrossOrigin.headers.find("Access-Control-Allow-Origin") == optCrossOrigin.headers.end());

        const auto postCrossOrigin = dispatcher.dispatch(
            {"POST", "/api/safety/all-off", {},
             {{"Origin", "https://evil.example"}, {"Host", "127.0.0.1:8080"}}, "{}", true});
        CHECK(postCrossOrigin.status == 403);
        CHECK(postCrossOrigin.headers.find("Access-Control-Allow-Origin") == postCrossOrigin.headers.end());

        const auto postCrossSiteNoOrigin = dispatcher.dispatch(
            {"POST", "/api/safety/all-off", {},
             {{"Sec-Fetch-Site", "cross-site"}, {"Host", "127.0.0.1:8080"}}, "{}", true});
        CHECK(postCrossSiteNoOrigin.status == 403);

        const auto postUnknownBoard = dispatcher.dispatch(
            {"POST", "/api/safety/all-off", {},
             {{"Origin", "http://127.0.0.1:8080"}, {"Host", "127.0.0.1:8080"}},
             R"({"boardId":"no-such-board"})", true});
        CHECK(postUnknownBoard.status == 404);
        CHECK(postUnknownBoard.headers.at("Access-Control-Allow-Origin") == "http://127.0.0.1:8080");

        for (const char* calPath : {"/api/calibration", "/api/calibration/unlock", "/api/calibration/sample"}) {
            const auto cal = dispatcher.dispatch({"POST", calPath, {}, {}, "{}", true});
            CHECK(cal.status == 501);
            const auto j = parseJson(cal.body);
            CHECK_FALSE(j["ok"].asBool());
            CHECK(j["error"].asString().find("permanently unsupported") != std::string::npos);
        }
    }

    // 2. Embedded assets serving (raw, gzip, ETag 304, traversal 400)
    {
        const auto idx = dispatcher.dispatch({"GET", "/", {}, {}, "", true});
        CHECK(idx.status == 200);
        CHECK(idx.contentType.find("text/html") != std::string::npos);
        CHECK(idx.body.find("<!doctype html>") != std::string::npos);
        const std::string etag = idx.headers.at("ETag");

        const auto notMod = dispatcher.dispatch(
            {"GET", "/index.html", {}, {{"If-None-Match", etag}}, "", true});
        CHECK(notMod.status == 304);

        const auto gz = dispatcher.dispatch(
            {"GET", "/", {}, {{"Accept-Encoding", "gzip, deflate"}}, "", true});
        CHECK(gz.status == 200);
        CHECK(gz.isBinary);
        CHECK(gz.headers.at("Content-Encoding") == "gzip");

        const auto trav = dispatcher.dispatch({"GET", "/assets/../etc/passwd", {}, {}, "", true});
        CHECK(trav.status == 400);

        // Live override via staticDir
        const std::string customStaticDir = psb::test::tempPath("ui_static_override");
        std::filesystem::create_directories(customStaticDir);
        {
            std::ofstream ofs(std::filesystem::path(customStaticDir) / "index.html");
            ofs << "<html><body>Custom Override</body></html>";
        }
        PsbUiDispatcher staticDisp(backend, {customStaticDir});
        const auto customIdx = staticDisp.dispatch({"GET", "/", {}, {}, "", true});
        CHECK(customIdx.status == 200);
        CHECK(customIdx.body.find("Custom Override") != std::string::npos);
        std::filesystem::remove_all(customStaticDir);
    }

    // 3. Health, Auth Status, Me, Snapshot, Bootstrap
    {
        const auto h = dispatcher.dispatch({"GET", "/api/health", {}, {}, "", true});
        REQUIRE(h.status == 200);
        const auto hj = parseJson(h.body);
        CHECK(hj["ok"].asBool());
        CHECK(hj["status"].asString() == "ok");
        CHECK(hj["instanceId"].asString() == "ui-test-inst");
        CHECK(hj["boardsTotal"].asInt() == 1);
        CHECK(hj["boardsOnline"].asInt() == 1);

        const auto au = dispatcher.dispatch({"GET", "/api/auth/status", {}, {}, "", true});
        REQUIRE(au.status == 200);
        const auto auj = parseJson(au.body);
        CHECK(auj["ok"].asBool());
        CHECK_FALSE(auj["authRequired"].asBool());
        CHECK(auj["authenticated"].asBool());
        CHECK(auj["canWrite"].asBool());
        CHECK(auj["lease"].isObject());

        const auto me = dispatcher.dispatch({"GET", "/api/me", {}, {}, "", true});
        REQUIRE(me.status == 200);
        CHECK(parseJson(me.body)["operator"]["id"].asString() == "local-operator");

        const auto snap = dispatcher.dispatch({"GET", "/api/snapshot", {}, {}, "", true});
        REQUIRE(snap.status == 200);
        const auto sj = parseJson(snap.body);
        CHECK(sj["ok"].asBool());
        REQUIRE(sj["boards"].size() == 1);
        CHECK(sj["boards"][0]["boardId"].asString() == "hvb-main");
        CHECK(sj["boards"][0]["state"].asString() == "online");
        CHECK(sj["boards"][0]["channels"].size() == 2);
        CHECK(sj["boards"][0]["channels"][0]["voltageV"].asDouble() > 119.0);

        const auto boot = dispatcher.dispatch({"GET", "/api/bootstrap", {}, {}, "", true});
        REQUIRE(boot.status == 200);
        const auto bj = parseJson(boot.body);
        CHECK(bj["ok"].asBool());
        CHECK(bj["boards"].size() == 1);
        CHECK(bj["auth"].isObject());
        CHECK_FALSE(bj["auth"]["authRequired"].asBool());
        CHECK(bj["lease"].isObject());
    }

    // 4. Board & channel controls against virtual Modbus arrays
    {
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/mode/automatic", {}, {}, "", true})
                  .status == 200);
        CHECK(holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] ==
              static_cast<uint16_t>(psb::OpMode::Automatic));

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/mode/calibration", {}, {}, "", true})
                  .status == 403);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/startup-policy", {}, {}, R"({"startupChannelPolicy":1})", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/ext-env/poll-interval", {}, {}, R"({"seconds":15})", true})
                  .status == 200);
        CHECK(holding[psb::reg::sysAddr(SYS_EXT_ENV_POLL_INTERVAL)] == 15);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/params/save", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/params/load", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/params/software-reset", {}, {}, "", true})
                  .status == 403);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/target-voltage", {}, {}, R"({"targetVoltageV":155.0})", true})
                  .status == 200);
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                                      holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]) == 155000);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/output/enable", {}, {}, "", true})
                  .status == 200);
        CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::Enable));
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/output/disable", {}, {}, "", true})
                  .status == 200);
        CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::DisableGraceful));
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/output/kill", {}, {}, "", true})
                  .status == 200);
        CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::DisableImmediate));

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/fault/clear-active", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/fault/clear-history", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/params/save", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/params/load", {}, {}, "", true})
                  .status == 200);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/reconnect", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/disconnect", {}, {}, "", true})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/connect", {}, {}, "", true})
                  .status == 200);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/ramp", {}, {},
                   R"({"rampUpStepRaw":25,"rampUpInterval":1,"rampDownStepRaw":50,"rampDownInterval":2})", true})
                  .status == 200);
        CHECK(psb::reg::uint32FromRegs(holding[psb::reg::chAddr(0, CH_RAMP_UP_STEP_HI)],
                                       holding[psb::reg::chAddr(0, CH_RAMP_UP_STEP_LO)]) == 25);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/protection", {}, {},
                   R"({"iProtMode":"ApplyAction","iProtOutputAction":"DisableImmediate","iLimitThresholdRaw":500,"currentSafeBandPct":10,"derateStepRaw":5})",
                   true})
                  .status == 200);
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_CURRENT_LIMIT_THRESHOLD_HI)],
                                      holding[psb::reg::chAddr(0, CH_CURRENT_LIMIT_THRESHOLD_LO)]) == 500);

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-main/channels/0/recovery", {}, {},
                   R"({"recoveryPolicy":"AutoRetry","autoRetryDelay":5,"autoRetryMaxCount":3,"autoRetryWindow":60})",
                   true})
                  .status == 200);
        CHECK(holding[psb::reg::chAddr(0, CH_AUTO_RETRY_MAX_COUNT)] == 3);

        const auto safety = dispatcher.dispatch(
            {"POST", "/api/safety/all-off", {}, {}, "{}", true});
        REQUIRE(safety.status == 200);
        const auto sj = parseJson(safety.body);
        CHECK(sj["ok"].asBool());
        CHECK(sj["immediate"].asBool());
        CHECK(sj["results"].size() == 2);
        CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
        CHECK(holding[psb::reg::chAddr(1, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
    }

    // 5. History, Storage, Exports & Metrics (with live samples recorded by StoreRuntimeAttachment)
    {
        for (int i = 0; i < 15 && backend.store()->totalSampleCount() < 2; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
        }
        REQUIRE(backend.store()->totalSampleCount() >= 2);

        const auto retRes = dispatcher.dispatch(
            {"POST", "/api/storage/retention", {}, {}, R"({"rawRetentionDays":14,"rollupRetentionDays":120})", true});
        REQUIRE(retRes.status == 200);
        CHECK(parseJson(retRes.body)["retention"]["rawRetentionDays"].asInt() == 14);

        const auto pruneRes = dispatcher.dispatch(
            {"POST", "/api/storage/prune", {}, {}, "{}", true});
        REQUIRE(pruneRes.status == 200);
        CHECK(parseJson(pruneRes.body)["ok"].asBool());

        const auto seriesRes = dispatcher.dispatch(
            {"GET", "/api/history/series", {{"board", "hvb-main"}, {"ch", "0"}}, {}, "", true});
        REQUIRE(seriesRes.status == 200);
        CHECK(parseJson(seriesRes.body)["points"].size() >= 1);

        const auto histRes = dispatcher.dispatch(
            {"GET", "/api/history/histogram", {{"board", "hvb-main"}, {"ch", "0"}}, {}, "", true});
        REQUIRE(histRes.status == 200);
        CHECK(parseJson(histRes.body)["voltage"]["sampleCount"].asInt64() >= 1);

        const auto searchRes = dispatcher.dispatch(
            {"GET", "/api/history/search", {{"board", "hvb-main"}, {"ch", "0"}, {"kind", "all"}}, {}, "", true});
        REQUIRE(searchRes.status == 200);
        CHECK(parseJson(searchRes.body)["ok"].asBool());

        const auto evRes = dispatcher.dispatch({"GET", "/api/events", {}, {}, "", true});
        REQUIRE(evRes.status == 200);
        CHECK(parseJson(evRes.body)["events"].size() >= 1);

        const auto evAfterRes = dispatcher.dispatch(
            {"GET", "/api/events", {{"after", "0"}, {"limit", "20"}}, {}, "", true});
        REQUIRE(evAfterRes.status == 200);
        CHECK(parseJson(evAfterRes.body)["events"].size() >= 1);

        const auto portsRes = dispatcher.dispatch({"GET", "/api/serial/ports", {}, {}, "", true});
        REQUIRE(portsRes.status == 200);
        CHECK(parseJson(portsRes.body)["baudRates"].size() >= 1);

        const auto badScan = dispatcher.dispatch(
            {"POST", "/api/serial/scan", {}, {},
             R"({"port":"/dev/does-not-exist-ui","startSlaveId":10,"endSlaveId":2})", true});
        CHECK(badScan.status == 400);

        const auto csvRes = dispatcher.dispatch(
            {"GET", "/api/export/csv", {{"board", "hvb-main"}, {"ch", "0"}}, {}, "", true});
        REQUIRE(csvRes.status == 200);
        CHECK(csvRes.contentType.find("text/csv") != std::string::npos);
        CHECK(csvRes.body.find("ts_ms,board_id,ch") != std::string::npos);
        CHECK(csvRes.body.find("hvb-main") != std::string::npos);

        const auto sqlRes = dispatcher.dispatch({"GET", "/api/export/sqlite", {}, {}, "", true});
        REQUIRE(sqlRes.status == 200);
        CHECK(sqlRes.isBinary);
        CHECK(sqlRes.contentType == "application/x-sqlite3");
        REQUIRE(sqlRes.body.size() >= 100);
        CHECK(sqlRes.body.rfind("SQLite format 3", 0) == 0);

        const auto metricsRes = dispatcher.dispatch({"GET", "/metrics", {}, {}, "", true});
        REQUIRE(metricsRes.status == 200);
        CHECK(metricsRes.body.find("psb_channel_voltage_volts") != std::string::npos);
        CHECK(metricsRes.body.find("psb_monitor_store_samples_total") != std::string::npos);
    }

    // 6. Topology CRUD, URL decoding, /api/export/topology.toml & PUT /api/topology with ZERO /tmp/*.toml files!
    {
        const auto beforeTmpTomls = listTempTomlFiles();

        // Add board with space in boardId (tests URL decoding on PATCH/DELETE)
        const auto addBd = dispatcher.dispatch(
            {"POST", "/api/topology/boards", {}, {},
             R"({"port":"/dev/test-ui-api-2","baudRate":115200,"slaveId":2,"boardId":"hv aux 1","channelAliases":["bias"]})",
             true});
        REQUIRE(addBd.status == 200);

        const auto patchBd = dispatcher.dispatch(
            {"PATCH", "/api/topology/boards/hv%20aux%201", {}, {},
             R"({"nextBoardId":"hv-aux-renamed","channelAliases":["bias2"]})", true});
        REQUIRE(patchBd.status == 200);

        // Groups CRUD with URL-encoded names
        REQUIRE(dispatcher.dispatch(
                    {"POST", "/api/topology/groups", {}, {}, R"({"groupId":"drift group"})", true})
                    .status == 200);
        REQUIRE(dispatcher.dispatch(
                    {"POST", "/api/topology/groups/drift%20group/channels", {}, {},
                     R"({"boardId":"hv-aux-renamed","ch":0,"alias":"ch alpha"})", true})
                    .status == 200);
        REQUIRE(dispatcher.dispatch(
                    {"PATCH", "/api/topology/groups/drift%20group/channels/ch%20alpha", {}, {},
                     R"({"nextAlias":"ch-beta"})", true})
                    .status == 200);
        REQUIRE(dispatcher.dispatch(
                    {"PATCH", "/api/topology/groups/drift%20group", {}, {},
                     R"({"nextGroupId":"drift-main"})", true})
                    .status == 200);

        const auto exported = dispatcher.dispatch({"GET", "/api/export/topology.toml", {}, {}, "", true});
        REQUIRE(exported.status == 200);
        CHECK(exported.contentType.find("application/toml") != std::string::npos);
        CHECK(exported.body.find("hv-aux-renamed") != std::string::npos);
        CHECK(exported.body.find("drift-main") != std::string::npos);

        // Delete board & group, then restore via PUT /api/topology (both application/toml and {"toml":...})
        REQUIRE(dispatcher.dispatch(
                    {"DELETE", "/api/topology/groups/drift-main/channels/ch-beta", {}, {}, "", true})
                    .status == 200);
        REQUIRE(dispatcher.dispatch(
                    {"DELETE", "/api/topology/groups/drift-main", {}, {}, "", true})
                    .status == 200);
        REQUIRE(dispatcher.dispatch(
                    {"DELETE", "/api/topology/boards/hv-aux-renamed", {}, {}, "", true})
                    .status == 200);

        const auto putRawToml = dispatcher.dispatch(
            {"PUT", "/api/topology", {}, {{"Content-Type", "application/toml"}}, exported.body, true});
        REQUIRE(putRawToml.status == 200);

        const auto topoGet = dispatcher.dispatch({"GET", "/api/topology", {}, {}, "", true});
        REQUIRE(topoGet.status == 200);
        const auto tg = parseJson(topoGet.body);
        CHECK(tg["buses"].size() == 2);
        CHECK(tg["groups"].size() == 1);

        Json::Value putWrap(Json::objectValue);
        putWrap["toml"] = exported.body;
        const auto putJsonToml = dispatcher.dispatch(
            {"PUT", "/api/topology", {}, {{"Content-Type", "application/json"}}, toJsonString(putWrap), true});
        REQUIRE(putJsonToml.status == 200);

        Json::Value putStructJson(Json::objectValue);
        putStructJson["buses"] = tg["buses"];
        putStructJson["groups"] = tg["groups"];
        const auto putObjJson = dispatcher.dispatch(
            {"PUT", "/api/topology", {}, {{"Content-Type", "application/json"}}, toJsonString(putStructJson), true});
        REQUIRE(putObjJson.status == 200);

        // SQLite rename collision (409) vs valid rename preserving history
        {
            psb::svc::ServiceSnapshot collideSnap;
            psb::svc::BoardSnapshot cb;
            cb.boardId = "hvb-taken";
            cb.state = psb::svc::BoardConnectionState::Online;
            cb.systemInfo.supportedChannels = 1;
            psb::svc::ChannelSnapshot cch;
            cch.boardId = "hvb-taken";
            cch.channelIndex = 0;
            cb.channels.push_back(cch);
            collideSnap.boards.push_back(cb);
            REQUIRE(backend.store()->recordSnapshot(collideSnap, 1700050000000LL));

            const auto colRes = dispatcher.dispatch(
                {"PATCH", "/api/topology/boards/hvb-main", {}, {},
                 R"({"nextBoardId":"hvb-taken"})", true});
            CHECK(colRes.status == 409);

            const auto renRes = dispatcher.dispatch(
                {"PATCH", "/api/topology/boards/hvb-main", {}, {},
                 R"({"nextBoardId":"hvb-primary"})", true});
            REQUIRE(renRes.status == 200);

            const auto oldSeries = dispatcher.dispatch(
                {"GET", "/api/history/series", {{"board", "hvb-main"}, {"ch", "0"}}, {}, "", true});
            REQUIRE(oldSeries.status == 200);
            CHECK(parseJson(oldSeries.body)["points"].empty());

            const auto newSeries = dispatcher.dispatch(
                {"GET", "/api/history/series", {{"board", "hvb-primary"}, {"ch", "0"}}, {}, "", true});
            REQUIRE(newSeries.status == 200);
            CHECK(parseJson(newSeries.body)["points"].size() >= 1);
        }

        // Verify ZERO psb_monitor_*.toml temporary files were created in tmpdir!
        const auto afterTmpTomls = listTempTomlFiles();
        CHECK(afterTmpTomls == beforeTmpTomls);
    }

    std::error_code ec;
    std::filesystem::remove(topoPath, ec);
}

TEST_CASE("PsbUiDispatcher enforces authRequired=true RBAC, write leases, and lease-exempt all-off",
          "[psb_ui_api][auth][lease]") {
    SimulatedAuthBackend sim;
    PsbUiDispatcher dispatcher(sim);

    // 1. /api/auth/status is accessible unauthenticated and reports authRequired=true
    {
        const auto res = dispatcher.dispatch({"GET", "/api/auth/status", {}, {}, "", false});
        REQUIRE(res.status == 200);
        const auto j = parseJson(res.body);
        CHECK(j["authRequired"].asBool());
        CHECK_FALSE(j["authenticated"].asBool());
        CHECK(j["operator"].isNull());
        CHECK(j["lease"].isNull());
    }

    // 2. Unauthenticated callers get 401 on protected routes
    {
        CHECK(dispatcher.dispatch({"GET", "/api/health", {}, {}, "", false}).status == 401);
        CHECK(dispatcher.dispatch({"GET", "/api/snapshot", {}, {}, "", false}).status == 401);
        CHECK(dispatcher.dispatch({"GET", "/api/bootstrap", {}, {}, "", false}).status == 401);
        CHECK(dispatcher.dispatch({"GET", "/api/me", {}, {}, "", false}).status == 401);
        CHECK(dispatcher.dispatch({"POST", "/api/safety/all-off", {}, {}, "{}", false}).status == 401);
        CHECK(dispatcher.dispatch({"GET", "/metrics", {}, {}, "", false}).status == 401);
    }

    // 3. Query param api_key works and viewer role cannot write (including all-off)
    {
        const auto boot = dispatcher.dispatch(
            {"GET", "/api/bootstrap", {{"api_key", "viewer-key"}}, {}, "", false});
        REQUIRE(boot.status == 200);
        const auto bj = parseJson(boot.body);
        CHECK(bj["auth"]["authenticated"].asBool());
        CHECK_FALSE(bj["auth"]["canWrite"].asBool());

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-1/connect", {}, {{"X-PSB-API-Key", "viewer-key"}}, "", false})
                  .status == 403);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/safety/all-off", {}, {{"X-PSB-API-Key", "viewer-key"}}, "{}", false})
                  .status == 403);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/hv/all-off", {}, {{"X-PSB-API-Key", "viewer-key"}}, "{}", false})
                  .status == 403);
    }

    // 4. Shared credential cannot acquire/auto-acquire lease when allowSharedWriteLease=false
    {
        const auto acq = dispatcher.dispatch(
            {"POST", "/api/lease/acquire", {}, {{"X-PSB-API-Key", "shared-key"}}, "{}", false});
        CHECK(acq.status == 403);
        const auto cmd = dispatcher.dispatch(
            {"POST", "/api/boards/hvb-1/connect", {}, {{"X-PSB-API-Key", "shared-key"}}, "{}", false});
        CHECK(cmd.status == 403);
    }

    // 5. Alice auto-acquires write lease on unheld normal mutation
    std::string aliceLeaseId;
    {
        const auto cmd = dispatcher.dispatch(
            {"POST", "/api/boards/hvb-1/connect", {}, {{"X-PSB-API-Key", "alice-key"}},
             R"({"participantId":"tab-a"})", false});
        REQUIRE(cmd.status == 200);
        CHECK_FALSE(sim.lastExpectedLeaseId.empty());
        aliceLeaseId = sim.lastExpectedLeaseId;

        const auto status = dispatcher.dispatch(
            {"GET", "/api/lease", {}, {{"X-PSB-API-Key", "alice-key"}}, "", false});
        REQUIRE(status.status == 200);
        const auto lj = parseJson(status.body);
        CHECK(lj["held"].asBool());
        CHECK(lj["ownerId"].asString() == "alice");
        CHECK(lj["leaseId"].asString() == aliceLeaseId);
    }

    // 6. Bob is blocked (409) on normal writes AND Alice fails with mismatched lease ID (409)
    {
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-1/connect", {}, {{"X-PSB-API-Key", "bob-key"}}, "{}", false})
                  .status == 409);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-1/connect", {},
                   {{"X-PSB-API-Key", "alice-key"}, {"X-PSB-Lease-Id", "lease-wrong"}}, "{}", false})
                  .status == 409);

        // Alice succeeds with matching header x-psb-lease-id
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/boards/hvb-1/connect", {},
                   {{"X-PSB-API-Key", "alice-key"}, {"X-PSB-Lease-Id", aliceLeaseId}}, "{}", false})
                  .status == 200);
    }

    // 7. LEASE-EXEMPT /api/safety/all-off & /api/hv/all-off SUCCEED for Bob while Alice holds lease!
    {
        const int beforeCalls = sim.allOffCalls;
        const auto s1 = dispatcher.dispatch(
            {"POST", "/api/safety/all-off", {}, {{"X-PSB-API-Key", "bob-key"}}, "{}", false});
        REQUIRE(s1.status == 200);
        CHECK(parseJson(s1.body)["ok"].asBool());
        CHECK(parseJson(s1.body)["immediate"].asBool());
        CHECK(sim.allOffCalls == beforeCalls + 1);
        CHECK(sim.lastAllOffOperator == "bob");

        const auto s2 = dispatcher.dispatch(
            {"POST", "/api/hv/all-off", {}, {{"X-PSB-API-Key", "bob-key"}}, R"({"immediate":false})", false});
        REQUIRE(s2.status == 200);
        CHECK(parseJson(s2.body)["ok"].asBool());
        CHECK_FALSE(parseJson(s2.body)["immediate"].asBool());
        CHECK(sim.allOffCalls == beforeCalls + 2);

        // Alice's lease was NOT disturbed
        const auto leaseAfter = sim.writeLeaseStatus();
        CHECK(leaseAfter.held);
        CHECK(leaseAfter.ownerId == "alice");
        CHECK(leaseAfter.leaseId == aliceLeaseId);
    }

    // 8. Lease renew, close, force-acquire (admin only), force-release (admin only), and release
    {
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/write-lease/renew", {}, {{"X-PSB-API-Key", "alice-key"}},
                   "{\"expectedLeaseId\":\"" + aliceLeaseId + "\",\"participantId\":\"tab-a\"}", false})
                  .status == 200);
        CHECK(dispatcher.dispatch(
                  {"POST", "/api/lease/force-acquire", {}, {{"X-PSB-API-Key", "bob-key"}}, "{}", false})
                  .status == 403);
        const auto fa = dispatcher.dispatch(
            {"POST", "/api/lease/force-acquire", {}, {{"X-PSB-API-Key", "admin-key"}},
             R"({"reason":"emergency"})", false});
        REQUIRE(fa.status == 200);
        CHECK(parseJson(fa.body)["ownerId"].asString() == "root");

        CHECK(dispatcher.dispatch(
                  {"POST", "/api/write-lease/force-release", {}, {{"X-PSB-API-Key", "admin-key"}}, "{}", false})
                  .status == 200);
        CHECK_FALSE(sim.writeLeaseStatus().held);
    }
}

TEST_CASE("InProcessUiBackend with authRequired=true enforces ServiceWriteGate and lease-exempt allOutputsOff",
          "[psb_ui_api][in_process_auth]") {
    InProcessUiConfig cfg = InProcessUiConfig::defaults();
    cfg.ephemeral = true;
    cfg.authRequired = true;
    cfg.allowRemoteWrites = true;
    cfg.allowSharedWriteLease = false;

    psb::svc::OperatorConfig alice;
    alice.id = "alice";
    alice.displayName = "Alice";
    alice.apiKeyHash = psb::svc::formatSha256Prefixed("alice-pw");
    alice.credentialType = "individual";
    alice.roles = {"operator"};

    psb::svc::OperatorConfig bob;
    bob.id = "bob";
    bob.displayName = "Bob";
    bob.apiKeyHash = psb::svc::formatSha256Prefixed("bob-pw");
    bob.credentialType = "individual";
    bob.roles = {"operator"};

    cfg.authPolicy.requireApiKey = true;
    cfg.authPolicy.operators = {alice, bob};

    InProcessUiBackend backend;
    std::string err;
    REQUIRE(backend.init(cfg, err));
    REQUIRE(backend.start());
    struct StopGuard {
        InProcessUiBackend& b;
        ~StopGuard() { b.stop(); }
    } guard{backend};

    PsbUiDispatcher dispatcher(backend);

    // Alice acquires lease explicitly
    const auto acq = dispatcher.dispatch(
        {"POST", "/api/lease/acquire", {}, {{"X-PSB-API-Key", "alice-pw"}}, R"({"participantId":"p1"})", false});
    REQUIRE(acq.status == 200);
    const std::string leaseId = parseJson(acq.body)["leaseId"].asString();
    REQUIRE(!leaseId.empty());

    // Bob cannot run normal topology mutations (409 conflict)
    const auto bobAdd = dispatcher.dispatch(
        {"POST", "/api/topology/groups", {}, {{"X-PSB-API-Key", "bob-pw"}}, R"({"groupId":"g1"})", false});
    CHECK(bobAdd.status == 409);

    // Bob CAN run lease-exempt /api/safety/all-off even while Alice holds the lease!
    const auto bobSafety = dispatcher.dispatch(
        {"POST", "/api/safety/all-off", {}, {{"X-PSB-API-Key", "bob-pw"}}, "{}", false});
    REQUIRE(bobSafety.status == 200);
    CHECK(parseJson(bobSafety.body)["ok"].asBool());

    // Alice CAN run topology mutation using expectedLeaseId
    const auto aliceAdd = dispatcher.dispatch(
        {"POST", "/api/topology/groups", {},
         {{"X-PSB-API-Key", "alice-pw"}, {"X-PSB-Lease-Id", leaseId}}, R"({"groupId":"g1"})", false});
    CHECK(aliceAdd.status == 200);
}

TEST_CASE("UI JSON mapping preserves extEnv ABSENT/FAULT/STALE states and historical env series",
          "[psb_ui_api][ext_env]") {
    psb::svc::ServiceSnapshot snap;
    snap.serviceInstanceId = "ext-env-test";

    psb::svc::BoardSnapshot absentBoard;
    absentBoard.boardId = "hvb-revb-absent";
    absentBoard.state = psb::svc::BoardConnectionState::Online;
    absentBoard.systemInfo.variantId = 1;
    absentBoard.systemInfo.boardHwRevision = 1;
    absentBoard.systemInfo.sysCapFlags = psb::SysCap::ENV_SENSOR | psb::SysCap::EXT_ENV_SENSOR;
    absentBoard.systemInfo.boardTempRaw = 215;
    absentBoard.systemInfo.boardHumidityRaw = 374;
    absentBoard.systemInfo.extEnvTempRaw = ENV_TEMP_INVALID_RAW;
    absentBoard.systemInfo.extEnvHumidityRaw = ENV_HUMIDITY_INVALID_RAW;
    absentBoard.systemInfo.extEnvPressureRaw = ENV_PRESSURE_INVALID_RAW;
    absentBoard.systemInfo.extEnvStatus = 0;
    absentBoard.systemInfo.extEnvPollIntervalSec = 5;
    snap.boards.push_back(absentBoard);

    psb::svc::BoardSnapshot faultBoard = absentBoard;
    faultBoard.boardId = "hvb-revb-fault";
    faultBoard.systemInfo.extEnvStatus =
        psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::FAULT | psb::ExtEnvStatus::STALE;
    snap.boards.push_back(faultBoard);

    const auto sj = snapshotToJsonValue(snap, 1700000000000LL, {}, nullptr);
    REQUIRE(sj["boards"].size() == 2);

    const auto& jAbsent = sj["boards"][0]["extEnv"];
    CHECK(jAbsent["supported"].asBool());
    CHECK_FALSE(jAbsent["valid"].asBool());
    CHECK(jAbsent["status"].asUInt() == 0);
    CHECK(jAbsent["statusText"].asString() == "ABSENT");
    CHECK(jAbsent["pollIntervalSec"].asUInt() == 5);
    CHECK(jAbsent["temperatureC"].isNull());
    CHECK(jAbsent["humidityPct"].isNull());
    CHECK(jAbsent["pressureHpa"].isNull());

    const auto& jFault = sj["boards"][1]["extEnv"];
    CHECK(jFault["supported"].asBool());
    CHECK_FALSE(jFault["valid"].asBool());
    CHECK(jFault["statusText"].asString() == "PRESENT,STALE,FAULT");
    CHECK(jFault["temperatureC"].isNull());

    // Historical series preserves prior BME280 samples alongside subsequent ABSENT null-gaps
    psb::store::SeriesResult series;
    series.boardId = "hvb-revb-absent";
    series.ch = 0;
    series.tier = "raw";
    psb::store::EnvSeriesPoint pValid;
    pValid.tsMs = 1796714396000LL;
    pValid.boardTempC = 20.0;
    pValid.boardRhPct = 35.0;
    pValid.extTempC = 18.0;
    pValid.extRhPct = 13.6;
    pValid.extPressHpa = 1012.6;
    pValid.extStatus = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
    series.env.push_back(pValid);

    psb::store::EnvSeriesPoint pAbsent;
    pAbsent.tsMs = 1797064821000LL;
    pAbsent.boardTempC = 21.3;
    pAbsent.boardRhPct = 40.5;
    pAbsent.extStatus = 0;
    series.env.push_back(pAbsent);

    const auto serJ = seriesToJsonValue(series);
    REQUIRE(serJ["env"].size() == 2);
    CHECK(serJ["env"][0]["extTempC"].asDouble() == 18.0);
    CHECK(serJ["env"][0]["extPressHpa"].asDouble() == 1012.6);
    CHECK(serJ["env"][1]["extTempC"].isNull());
    CHECK(serJ["env"][1]["extRhPct"].isNull());
    CHECK(serJ["env"][1]["extPressHpa"].isNull());
}

TEST_CASE("PsbUiDispatcher - GET/POST /api/storage/influx persists TOML and preserves token",
          "[psb_ui_api][influx]") {
    const std::string cfgPath = psb::test::tempPath("psb_ui_api_influx_test.toml");
    std::filesystem::remove(cfgPath);

    InProcessUiConfig uiCfg = InProcessUiConfig::defaults();
    uiCfg.ephemeral = true;
    uiCfg.dbPath = ":memory:";
    uiCfg.influxConfigPath = cfgPath;
    uiCfg.authRequired = false;

    InProcessUiBackend backend;
    std::string initErr;
    REQUIRE(backend.init(uiCfg, initErr));

    PsbUiDispatcher dispatcher(backend);

    // 1. Initial GET returns editable=true, enabled=false, hasToken=false
    {
        UiRequest req;
        req.method = "GET";
        req.path = "/api/storage/influx";
        const auto resp = dispatcher.dispatch(req);
        REQUIRE(resp.status == 200);
        Json::Value j;
        REQUIRE(parseJsonObject(resp.body, j));
        CHECK(j["ok"].asBool());
        CHECK(j["config"]["editable"].asBool());
        CHECK_FALSE(j["config"]["enabled"].asBool());
        CHECK_FALSE(j["config"]["hasToken"].asBool());
        CHECK(j["config"]["configPath"].asString() == cfgPath);
        CHECK_FALSE(j["status"]["enabled"].asBool());
    }

    // 2. Enabling without URL is rejected with 400
    {
        UiRequest req;
        req.method = "POST";
        req.path = "/api/storage/influx";
        req.body = R"({"enabled":true,"url":"","org":"lab","bucket":"psb"})";
        const auto resp = dispatcher.dispatch(req);
        CHECK(resp.status == 400);
    }

    // 3. Valid POST enables push, hides raw token, and persists telemetry_push.toml
    {
        UiRequest req;
        req.method = "POST";
        req.path = "/api/storage/influx";
        req.body = R"({
            "enabled": true,
            "url": "http://127.0.0.1:8086",
            "org": "lab-org",
            "bucket": "lab-bucket",
            "token": "top-secret-token",
            "batchSize": 300,
            "intervalMs": 1500,
            "requestTimeoutSec": 7
        })";
        const auto resp = dispatcher.dispatch(req);
        REQUIRE(resp.status == 200);
        CHECK(resp.body.find("top-secret-token") == std::string::npos);

        Json::Value j;
        REQUIRE(parseJsonObject(resp.body, j));
        CHECK(j["ok"].asBool());
        CHECK(j["config"]["enabled"].asBool());
        CHECK(j["config"]["url"].asString() == "http://127.0.0.1:8086");
        CHECK(j["config"]["org"].asString() == "lab-org");
        CHECK(j["config"]["bucket"].asString() == "lab-bucket");
        CHECK(j["config"]["hasToken"].asBool());
        CHECK(j["config"]["batchSize"].asInt() == 300);
        CHECK(j["config"]["intervalMs"].asInt() == 1500);
        CHECK(j["status"]["enabled"].asBool());

        const auto persisted = psb::svc::ServiceInfluxConfig::load(cfgPath);
        REQUIRE(persisted.has_value());
        CHECK(persisted->enabled);
        CHECK(persisted->url == "http://127.0.0.1:8086");
        CHECK(persisted->token == "top-secret-token");
    }

    // 4. Subsequent POST with blank token preserves saved token; disabling stops sink
    {
        UiRequest req;
        req.method = "POST";
        req.path = "/api/storage/influx";
        req.body = R"({"enabled":false,"token":""})";
        const auto resp = dispatcher.dispatch(req);
        REQUIRE(resp.status == 200);
        Json::Value j;
        REQUIRE(parseJsonObject(resp.body, j));
        CHECK_FALSE(j["config"]["enabled"].asBool());
        CHECK(j["config"]["hasToken"].asBool());
        CHECK_FALSE(j["status"]["enabled"].asBool());

        const auto persisted = psb::svc::ServiceInfluxConfig::load(cfgPath);
        REQUIRE(persisted.has_value());
        CHECK_FALSE(persisted->enabled);
        CHECK(persisted->token == "top-secret-token");
    }

    // 5. Explicit clearToken clears stored token
    {
        UiRequest req;
        req.method = "POST";
        req.path = "/api/storage/influx";
        req.body = R"({"clearToken":true})";
        const auto resp = dispatcher.dispatch(req);
        REQUIRE(resp.status == 200);
        Json::Value j;
        REQUIRE(parseJsonObject(resp.body, j));
        CHECK_FALSE(j["config"]["hasToken"].asBool());

        const auto persisted = psb::svc::ServiceInfluxConfig::load(cfgPath);
        REQUIRE(persisted.has_value());
        CHECK(persisted->token.empty());
    }

    backend.stop();
    std::filesystem::remove(cfgPath);
}

TEST_CASE("UiJson pruneResult emits deletedRows alias and sanitizes NaN/Inf floats", "[ui_json]") {
    psb::store::PruneResult pr;
    pr.deletedChannelSamples = 10;
    pr.deletedBoardSamples = 4;
    pr.deletedRollups = 2;
    pr.deletedEvents = 1;
    const Json::Value pj = pruneResultToJsonValue(pr, 4096, 100);
    CHECK(pj["totalDeleted"].asInt64() == 17);
    CHECK(pj["deletedRows"].asInt64() == 17);

    psb::store::HistogramResult hr;
    hr.boardId = "hvb";
    hr.ch = 0;
    hr.voltageUnitExp = -3;
    hr.currentUnitExp = -12;
    hr.voltage.mean = std::numeric_limits<double>::quiet_NaN();
    hr.voltage.stddev = std::numeric_limits<double>::infinity();
    hr.current.minVal = -std::numeric_limits<double>::infinity();
    const std::string raw = serializeJson(histogramToJsonValue(hr));
    CHECK(raw.find("NaN") == std::string::npos);
    CHECK(raw.find("Infinity") == std::string::npos);
    const Json::Value parsed = parseJson(raw);
    CHECK(parsed["voltage"]["mean"].asDouble() == 0.0);
    CHECK(parsed["voltage"]["stddev"].asDouble() == 0.0);
    CHECK(parsed["current"]["min"].asDouble() == 0.0);
}
