#include "board_runtime.h"
#include "bus_scheduler.h"
#include "operator_auth.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "register_map.h"
#include "service_config.h"
#include "service_event.h"
#include "service_runtime.h"
#include "sha256.h"
#include "test_temp_dir.h"
#include "topology_config.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

std::string tempPath(const std::string& name) {
    return psb::test::tempPath(name);
}

void initCompatibleBoardArrays(uint16_t* input, uint16_t* holding, int supportedChannels = 2) {
    std::fill(input, input + 1200, uint16_t{0});
    std::fill(holding, holding + 1200, uint16_t{0});
    input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input[SYS_VARIANT_ID] = 1;
    input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(supportedChannels);
    input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << supportedChannels) - 1u);
    input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));
    holding[psb::reg::sysAddr(SYS_SLAVE_ADDRESS)] = 1;
    for (int ch = 0; ch < supportedChannels; ++ch) {
        const uint16_t base = psb::reg::chAddr(ch, 0);
        input[base + CH_CAPABILITY_FLAGS] =
            CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE | CH_CAP_VOLTAGE_MEASUREMENT;
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_OUTPUT_CAL_K_HI], holding[base + CH_OUTPUT_CAL_K_LO]);
        holding[base + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_V_CAL_K_HI], holding[base + CH_MEASURED_V_CAL_K_LO]);
        holding[base + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_I_CAL_K_HI], holding[base + CH_MEASURED_I_CAL_K_LO]);
        holding[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
    }
}

psb::svc::TopologyBoardSnapshot makeBoardTopo(const std::string& id,
                                              const std::string& port,
                                              int slaveId) {
    psb::svc::TopologyBoardSnapshot topo;
    topo.busName = "bus1";
    topo.boardId = id;
    topo.port = port;
    topo.baudRate = 115200;
    topo.slaveId = slaveId;
    topo.channelNames = {"bias", "guard"};
    return topo;
}

template <typename Pred>
bool waitUntil(Pred&& pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

} // namespace

TEST_CASE("Core upgrades - sha256Hex, constantTimeEquals, and authenticateApiKey RBAC",
          "[core_upgrades][auth]") {
    CHECK(psb::svc::sha256Hex("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(psb::svc::sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(psb::svc::formatSha256Prefixed("abc") ==
          "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    CHECK(psb::svc::constantTimeEquals("alpha", "alpha"));
    CHECK_FALSE(psb::svc::constantTimeEquals("alpha", "alphb"));
    CHECK_FALSE(psb::svc::constantTimeEquals("alpha", "alpha2"));

    psb::svc::OperatorAuthPolicy policy;
    policy.requireApiKey = false;
    const auto anon = psb::svc::authenticateApiKey(policy, "");
    REQUIRE(anon.authenticated);
    CHECK(anon.identity.id == "anonymous");
    CHECK(psb::svc::canRead(anon.identity));
    CHECK_FALSE(psb::svc::canWrite(anon.identity));
    CHECK_FALSE(psb::svc::canForceLease(anon.identity));

    policy.requireApiKey = true;
    psb::svc::OperatorConfig viewer;
    viewer.id = "viewer1";
    viewer.displayName = "Viewer";
    viewer.apiKey = "viewer-secret";
    viewer.credentialType = "shared";
    viewer.roles = {"viewer"};

    psb::svc::OperatorConfig op;
    op.id = "alice";
    op.displayName = "Alice";
    op.apiKeyHash = psb::svc::formatSha256Prefixed("alice-secret");
    op.credentialType = "individual";
    op.roles = {"operator"};

    psb::svc::OperatorConfig admin;
    admin.id = "root";
    admin.displayName = "Root";
    admin.apiKeyHash = psb::svc::formatSha256Prefixed("root-secret");
    admin.credentialType = "individual";
    admin.roles = {"operator", "admin"};

    policy.operators = {viewer, op, admin};

    CHECK_FALSE(psb::svc::authenticateApiKey(policy, "wrong").authenticated);

    const auto viewerRes = psb::svc::authenticateApiKey(policy, "viewer-secret");
    REQUIRE(viewerRes.authenticated);
    CHECK(viewerRes.identity.id == "viewer1");
    CHECK(viewerRes.identity.credentialType == psb::svc::CredentialType::Shared);
    CHECK(std::string(psb::svc::toString(viewerRes.identity.credentialType)) == "shared");
    CHECK(psb::svc::hasRole(viewerRes.identity, psb::svc::OperatorRole::Viewer));
    CHECK_FALSE(psb::svc::hasRole(viewerRes.identity, psb::svc::OperatorRole::Operator));
    CHECK(std::string(psb::svc::toString(psb::svc::OperatorRole::Viewer)) == "viewer");
    CHECK(psb::svc::canRead(viewerRes.identity));
    CHECK_FALSE(psb::svc::canWrite(viewerRes.identity));
    CHECK_FALSE(psb::svc::canForceLease(viewerRes.identity));

    const auto opRes = psb::svc::authenticateApiKey(policy, "alice-secret");
    REQUIRE(opRes.authenticated);
    CHECK(opRes.identity.id == "alice");
    CHECK(opRes.identity.credentialType == psb::svc::CredentialType::Individual);
    CHECK(std::string(psb::svc::toString(opRes.identity.credentialType)) == "individual");
    CHECK(psb::svc::hasRole(opRes.identity, psb::svc::OperatorRole::Operator));
    CHECK(std::string(psb::svc::toString(psb::svc::OperatorRole::Operator)) == "operator");
    CHECK(psb::svc::canRead(opRes.identity));
    CHECK(psb::svc::canWrite(opRes.identity));
    CHECK_FALSE(psb::svc::canForceLease(opRes.identity));

    const auto adminRes = psb::svc::authenticateApiKey(policy, "root-secret");
    REQUIRE(adminRes.authenticated);
    CHECK(psb::svc::hasRole(adminRes.identity, psb::svc::OperatorRole::Admin));
    CHECK(psb::svc::canRead(adminRes.identity));
    CHECK(psb::svc::canWrite(adminRes.identity));
    CHECK(psb::svc::canForceLease(adminRes.identity));

    // Legacy fallback when operators list is empty
    psb::svc::OperatorAuthPolicy legacyPolicy;
    legacyPolicy.requireApiKey = true;
    legacyPolicy.legacyApiKey = "legacy-key";
    legacyPolicy.legacyAllowWrites = false;
    const auto legacyRo = psb::svc::authenticateApiKey(legacyPolicy, "legacy-key");
    REQUIRE(legacyRo.authenticated);
    CHECK(legacyRo.identity.id == "legacy-api-key");
    CHECK(legacyRo.identity.displayName == "Legacy API Key");
    CHECK(psb::svc::canRead(legacyRo.identity));
    CHECK_FALSE(psb::svc::canWrite(legacyRo.identity));

    legacyPolicy.legacyAllowWrites = true;
    const auto legacyRw = psb::svc::authenticateApiKey(legacyPolicy, "legacy-key");
    REQUIRE(legacyRw.authenticated);
    CHECK(psb::svc::canWrite(legacyRw.identity));
}

TEST_CASE("Core upgrades - TopologyConfig::parseToml/toTomlString round-trip and ServiceConfig auth/backoff",
          "[core_upgrades][config]") {
    const std::string rawToml = R"(
[[bus]]
name = "bus-hv"
port = "/dev/ttyUSB0"
baud_rate = 115200
  [[bus.board]]
  nickname = "hvb-1"
  slave_id = 1
  channel_aliases = ["bias", "", "guard"]

[[group]]
name = "detector"
  [[group.channel]]
  board = "hvb-1"
  channel = 0
  alias = "bias"
  [[group.channel]]
  board = "hvb-1"
  channel = 1
)";

    std::string parseErr;
    const auto parsed = psb::TopologyConfig::parseToml(rawToml, &parseErr);
    REQUIRE(parsed.has_value());
    CHECK(parseErr.empty());
    REQUIRE(parsed->buses.size() == 1);
    REQUIRE(parsed->buses[0].boards.size() == 1);
    CHECK(parsed->buses[0].boards[0].channelAliases == std::vector<std::string>{"bias", "", "guard"});
    REQUIRE(parsed->groups.size() == 1);
    REQUIRE(parsed->groups[0].channels.size() == 2);
    CHECK(parsed->groups[0].channels[0].alias == "bias");
    CHECK(parsed->groups[0].channels[1].alias == "CH1");

    const std::string serialized = parsed->toTomlString();
    const auto roundTripped = psb::TopologyConfig::parseToml(serialized, &parseErr);
    REQUIRE(roundTripped.has_value());
    REQUIRE(roundTripped->buses.size() == 1);
    CHECK(roundTripped->buses[0].name == "bus-hv");
    CHECK(roundTripped->buses[0].boards[0].nickname == "hvb-1");
    CHECK(roundTripped->buses[0].boards[0].channelAliases == std::vector<std::string>{"bias", "", "guard"});
    REQUIRE(roundTripped->groups.size() == 1);
    CHECK(roundTripped->groups[0].channels[1].alias == "CH1");

    std::string badErr;
    CHECK_FALSE(psb::TopologyConfig::parseToml("bus = 123\n", &badErr).has_value());
    CHECK_FALSE(badErr.empty());

    const auto cfgPath = tempPath("psb_svc_auth_backoff.toml");
    {
        std::ofstream out(cfgPath);
        out << "instance_id = \"bench\"\n"
            << "reconnect_initial_backoff_ms = 20\n"
            << "reconnect_max_backoff_ms = 10\n"
            << "[auth]\n"
            << "require_auth = true\n"
            << "api_key = \"legacy-secret\"\n"
            << "legacy_allow_writes = true\n"
            << "[[operators]]\n"
            << "id = \"alice\"\n"
            << "display_name = \"Alice\"\n"
            << "api_key_hash = \"" << psb::svc::formatSha256Prefixed("pw") << "\"\n"
            << "credential_type = \"individual\"\n"
            << "roles = [\"operator\", \"admin\"]\n";
    }
    const auto loaded = psb::svc::ServiceConfig::load(cfgPath);
    REQUIRE(loaded.has_value());
    CHECK(loaded->reconnectInitialBackoffMs == 50);
    CHECK(loaded->reconnectMaxBackoffMs == 50);
    CHECK(loaded->authPolicy.requireApiKey);
    CHECK(loaded->authPolicy.legacyApiKey == "legacy-secret");
    CHECK(loaded->authPolicy.legacyAllowWrites);
    REQUIRE(loaded->authPolicy.operators.size() == 1);
    CHECK(loaded->authPolicy.operators[0].id == "alice");
    CHECK(loaded->authPolicy.operators[0].roles == std::vector<std::string>{"operator", "admin"});
    std::filesystem::remove(cfgPath);

    const auto badCfgPath = tempPath("psb_svc_auth_invalid.toml");
    {
        std::ofstream out(badCfgPath);
        out << "[[operators]]\n"
            << "id = \"alice\"\n"
            << "api_key = \"a\"\n"
            << "api_key_hash = \"sha256:12345678\"\n"
            << "roles = [\"operator\"]\n";
    }
    CHECK_FALSE(psb::svc::ServiceConfig::load(badCfgPath).has_value());
    std::filesystem::remove(badCfgPath);
}

TEST_CASE("Core upgrades - read*Checked failure propagation and ModbusBoardRuntimeIo partial connect failure",
          "[core_upgrades][session]") {
    auto bus = std::make_shared<psb::PsbSerialBus>();
    uint16_t shortInput[10] = {};
    shortInput[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    shortInput[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    bus->attachTestArrays(1, shortInput, nullptr, 10);

    psb::PsbBoardSession session(bus, 1);
    REQUIRE(session.verifyProtocol());

    psb::SystemInfo sysInfo;
    sysInfo.variantId = 99;
    CHECK_FALSE(session.readSystemInfoChecked(sysInfo));
    CHECK(sysInfo.variantId == 99);

    psb::SystemConfig sysCfg;
    CHECK_FALSE(session.readSystemConfigChecked(sysCfg));
    psb::ChannelInfo chInfo;
    CHECK_FALSE(session.readChannelInfoChecked(0, chInfo));
    psb::ChannelConfig chCfg;
    CHECK_FALSE(session.readChannelConfigChecked(0, CH_CAP_OUTPUT_ENABLE, chCfg));
    psb::ChannelCalConfig chCal;
    CHECK_FALSE(session.readChannelCalConfigChecked(0, CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE, chCal));

    // Partial Modbus error during ModbusBoardRuntimeIo::connect():
    // 60 registers fits SystemInfo (0..20), SystemConfig (0..3), CH0 ChannelInfo (40..51),
    // and CH0 ChannelConfig (40..52), but fails on CH0 ChannelCalConfig (offset 20..28 -> addr 60..68)!
    auto shared = std::make_shared<psb::svc::SharedSerialBus>();
    shared->port = "/dev/test-partial";
    shared->baudRate = 115200;

    uint16_t partialIn[60] = {};
    uint16_t partialHold[60] = {};
    partialIn[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    partialIn[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    partialIn[SYS_VARIANT_ID] = 1;
    partialIn[SYS_SUPPORTED_CHANNELS] = 1;
    partialIn[psb::reg::chAddr(0, CH_CAPABILITY_FLAGS)] =
        CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE | CH_CAP_VOLTAGE_MEASUREMENT;
    psb::reg::int32ToRegs(1234, partialHold[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                          partialHold[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]);
    shared->bus->attachTestArrays(1, partialIn, partialHold, 60);

    psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-partial", shared->port, 1), shared);
    CHECK_FALSE(runtime.connect(50));

    const auto snap = runtime.snapshot();
    CHECK(snap.state == psb::svc::BoardConnectionState::Offline);
    CHECK_FALSE(snap.lastError.empty());
    CHECK(snap.channels.empty());
    CHECK(shared->activeSessions == 0);

#if !defined(_WIN32)
    // Verify real PTY port lock is released if connect fails mid-handshake.
    const int masterFd = ::posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(masterFd >= 0);
    REQUIRE(::grantpt(masterFd) == 0);
    REQUIRE(::unlockpt(masterFd) == 0);
    const char* slaveName = ::ptsname(masterFd);
    REQUIRE(slaveName != nullptr);

    auto ptyShared = std::make_shared<psb::svc::SharedSerialBus>();
    ptyShared->port = slaveName;
    ptyShared->baudRate = 115200;
    ptyShared->bus->attachTestArrays(1, partialIn, partialHold, 60);

    psb::svc::BoardRuntime ptyRuntime(makeBoardTopo("hvb-pty-partial", slaveName, 1), ptyShared);
    CHECK_FALSE(ptyRuntime.connect(50));
    CHECK(ptyShared->activeSessions == 0);

    psb::PsbSerialBus probe;
    CHECK(probe.connect(slaveName, 115200, 20));
    probe.disconnect();
    ::close(masterFd);
#endif
}

TEST_CASE("Core upgrades - non-blocking BoardRuntime::snapshot() while poll() blocks",
          "[core_upgrades][snapshot]") {
    class BlockingPollIo final : public psb::svc::BoardRuntimeIo {
    public:
        std::promise<void> pollEntered;
        std::atomic<bool> release{false};

        bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                     int,
                     psb::svc::BoardSnapshot& snapshot,
                     std::string&) override {
            snapshot.systemInfo.supportedChannels = 1;
            psb::svc::ChannelSnapshot ch;
            ch.boardId = topology.boardId;
            ch.channelIndex = 0;
            ch.name = topology.channelName(0);
            ch.live.voltageRaw = 100;
            ch.online = true;
            snapshot.channels = {ch};
            return true;
        }

        bool poll(psb::svc::BoardSnapshot& snapshot, std::string&, int) override {
            pollEntered.set_value();
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            snapshot.channels[0].live.voltageRaw = 888;
            return true;
        }

        bool writeOperatingMode(psb::OpMode, std::string&) override { return true; }
        bool setExtEnvPollInterval(uint16_t, std::string&) override { return true; }
        bool writeConfiguredTargetVoltage(int, int32_t, std::string&) override { return true; }
        bool sendOutputAction(int, psb::OutputAction, std::string&) override { return true; }
        bool sendChannelFaultCommand(int, psb::ChannelFaultCommand, std::string&) override { return true; }
        bool sendParamAction(int, psb::ParamAction, std::string&) override { return true; }
        void disconnect() override {}
    };

    auto io = std::make_unique<BlockingPollIo>();
    auto* rawIo = io.get();
    auto enteredFuture = rawIo->pollEntered.get_future();

    psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-cow", "/dev/test", 1), std::move(io));
    REQUIRE(runtime.connect(100));
    const auto beforePtr = runtime.snapshotPtr();
    REQUIRE(beforePtr->channels.size() == 1);
    CHECK(beforePtr->channels[0].live.voltageRaw == 100);

    std::thread pollThread([&]() { runtime.pollOnce(); });
    REQUIRE(enteredFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready);

    const auto start = std::chrono::steady_clock::now();
    const auto duringPtr = runtime.snapshotPtr();
    const auto duringSnap = runtime.snapshot();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
            .count();

    CHECK(elapsedMs < 10);
    CHECK(duringPtr == beforePtr);
    CHECK(duringSnap.channels[0].live.voltageRaw == 100);

    pollThread.join();
    const auto afterSnap = runtime.snapshot();
    CHECK(afterSnap.channels[0].live.voltageRaw == 888);
    CHECK(beforePtr->channels[0].live.voltageRaw == 100);
}

TEST_CASE("Core upgrades - BusScheduler P0 Emergency preemption and exponential-backoff attemptReconnect",
          "[core_upgrades][scheduler]") {
    // 1. P0 Emergency preempts queued P2 Poll and P1 Command tasks
    {
        psb::svc::BusScheduler sched;
        sched.start();

        std::promise<void> gateEntered;
        std::promise<void> releaseGate;
        auto gateEnteredFut = gateEntered.get_future();
        auto releaseGateFut = releaseGate.get_future().share();

        auto gateTask = sched.submit(psb::svc::BusTaskPriority::Command, [&]() {
            gateEntered.set_value();
            releaseGateFut.wait();
        });
        REQUIRE(gateEnteredFut.wait_for(std::chrono::seconds(2)) == std::future_status::ready);

        std::mutex orderMutex;
        std::vector<std::string> order;
        auto record = [&](const std::string& label) {
            std::lock_guard<std::mutex> lk(orderMutex);
            order.push_back(label);
        };

        auto fPoll = sched.submit(psb::svc::BusTaskPriority::Poll, [&]() { record("P2_Poll"); });
        auto fCmd = sched.submit(psb::svc::BusTaskPriority::Command, [&]() { record("P1_Command"); });
        auto fEmerg = sched.submit(psb::svc::BusTaskPriority::Emergency, [&]() { record("P0_Emergency"); });

        releaseGate.set_value();
        gateTask.get();
        fPoll.get();
        fCmd.get();
        fEmerg.get();

        CHECK(order == std::vector<std::string>{"P0_Emergency", "P1_Command", "P2_Poll"});
        sched.stop();
    }

    // 2. BoardRuntime::emergencyOutputOff runs at P0 ahead of queued P1 commands
    {
        class RecordingIo final : public psb::svc::BoardRuntimeIo {
        public:
            std::mutex mtx;
            std::vector<std::string> ops;

            bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                         int,
                         psb::svc::BoardSnapshot& snapshot,
                         std::string&) override {
                snapshot.systemInfo.supportedChannels = 1;
                psb::svc::ChannelSnapshot ch;
                ch.boardId = topology.boardId;
                ch.channelIndex = 0;
                ch.name = "CH0";
                ch.online = true;
                snapshot.channels = {ch};
                return true;
            }
            bool poll(psb::svc::BoardSnapshot&, std::string&, int) override { return true; }
            bool writeOperatingMode(psb::OpMode, std::string&) override { return true; }
            bool setExtEnvPollInterval(uint16_t, std::string&) override { return true; }
            bool writeConfiguredTargetVoltage(int, int32_t raw, std::string&) override {
                std::lock_guard<std::mutex> lk(mtx);
                ops.push_back("target:" + std::to_string(raw));
                return true;
            }
            bool sendOutputAction(int, psb::OutputAction action, std::string&) override {
                std::lock_guard<std::mutex> lk(mtx);
                ops.push_back(std::string("action:") + psb::outputActionName(action));
                return true;
            }
            bool sendChannelFaultCommand(int, psb::ChannelFaultCommand, std::string&) override { return true; }
            bool sendParamAction(int, psb::ParamAction, std::string&) override { return true; }
            void disconnect() override {}
        };

        auto sched = std::make_shared<psb::svc::BusScheduler>();
        sched->start();

        auto io = std::make_unique<RecordingIo>();
        auto* rawIo = io.get();
        psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-emerg", "/dev/test", 1), std::move(io));
        REQUIRE(runtime.connect(100));
        runtime.setScheduler(sched);

        std::promise<void> gateEntered;
        std::promise<void> releaseGate;
        auto gateEnteredFut = gateEntered.get_future();
        auto releaseGateFut = releaseGate.get_future().share();
        auto gateTask = sched->submit(psb::svc::BusTaskPriority::Command, [&]() {
            gateEntered.set_value();
            releaseGateFut.wait();
        });
        REQUIRE(gateEnteredFut.wait_for(std::chrono::seconds(2)) == std::future_status::ready);

        auto cmdFut = std::async(std::launch::async, [&]() {
            std::string err;
            return runtime.setConfiguredTargetVoltage(0, 500, err);
        });
        // Give async thread a brief moment to enqueue P1 command behind gate
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        auto emergFut = std::async(std::launch::async, [&]() {
            std::string err;
            return runtime.emergencyOutputOff(0, true, err);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        releaseGate.set_value();
        gateTask.get();
        REQUIRE(emergFut.get());
        REQUIRE(cmdFut.get());

        REQUIRE(rawIo->ops.size() == 2);
        CHECK(rawIo->ops[0] == "action:DisableImmediate");
        CHECK(rawIo->ops[1] == "target:500");
        sched->stop();
    }

    // 3. Exponential-backoff attemptReconnect silently retries while offline and recovers cleanly
    {
        class ReconnectIo final : public psb::svc::BoardRuntimeIo {
        public:
            std::atomic<bool> allowConnect{false};
            std::atomic<int> connectAttempts{0};
            std::atomic<int> pollCount{0};

            bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                         int,
                         psb::svc::BoardSnapshot& snapshot,
                         std::string& error) override {
                ++connectAttempts;
                if (!allowConnect.load()) {
                    error = "still offline";
                    return false;
                }
                snapshot.systemInfo.supportedChannels = 1;
                psb::svc::ChannelSnapshot ch;
                ch.boardId = topology.boardId;
                ch.channelIndex = 0;
                ch.name = topology.channelName(0);
                ch.online = true;
                ch.live.voltageRaw = 420;
                snapshot.channels = {ch};
                return true;
            }
            bool poll(psb::svc::BoardSnapshot& snapshot, std::string&, int) override {
                ++pollCount;
                snapshot.channels[0].live.voltageRaw = 421;
                return true;
            }
            bool writeOperatingMode(psb::OpMode, std::string&) override { return true; }
            bool setExtEnvPollInterval(uint16_t, std::string&) override { return true; }
            bool writeConfiguredTargetVoltage(int, int32_t, std::string&) override { return true; }
            bool sendOutputAction(int, psb::OutputAction, std::string&) override { return true; }
            bool sendChannelFaultCommand(int, psb::ChannelFaultCommand, std::string&) override { return true; }
            bool sendParamAction(int, psb::ParamAction, std::string&) override { return true; }
            void disconnect() override {}
        };

        auto sched = std::make_shared<psb::svc::BusScheduler>();
        auto io = std::make_unique<ReconnectIo>();
        auto* rawIo = io.get();
        psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-rec", "/dev/test", 1), std::move(io));
        runtime.setScheduler(sched);

        std::mutex evMtx;
        std::vector<psb::svc::ServiceEventKind> events;
        std::atomic<int> samples{0};
        runtime.setEventSink([&](psb::svc::ServiceEventKind kind, const std::string&, const std::string&) {
            std::lock_guard<std::mutex> lk(evMtx);
            events.push_back(kind);
        });
        runtime.setSampleSink([&](const psb::svc::BoardSnapshot&) { ++samples; });

        sched->start();
        sched->registerBoard(&runtime, {40, 50, 20, 80}, false, {});

        REQUIRE(waitUntil([&]() { return rawIo->connectAttempts.load() >= 3; }));
        CHECK(runtime.snapshot().state == psb::svc::BoardConnectionState::Offline);
        CHECK(runtime.snapshot().lastError == "still offline");
        {
            std::lock_guard<std::mutex> lk(evMtx);
            // Repeated attemptReconnect failures while already Offline must NOT spam events
            CHECK(events.empty());
        }

        rawIo->allowConnect.store(true);
        REQUIRE(waitUntil([&]() {
            return runtime.snapshot().state == psb::svc::BoardConnectionState::Online &&
                   rawIo->pollCount.load() >= 1;
        }));
        CHECK(samples.load() >= 1);
        {
            std::lock_guard<std::mutex> lk(evMtx);
            REQUIRE_FALSE(events.empty());
            CHECK(events.front() == psb::svc::ServiceEventKind::BoardOnline);
        }

        sched->unregisterBoard(&runtime);
        sched->stop();
    }
}

TEST_CASE("Core upgrades - ParamAction::Load and FactoryReset invoke refreshConfig and update snapshot",
          "[core_upgrades][param_action]") {
    // 1. Mock BoardRuntimeIo verification
    {
        class RefreshMockIo final : public psb::svc::BoardRuntimeIo {
        public:
            int refreshCalls = 0;

            bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                         int,
                         psb::svc::BoardSnapshot& snapshot,
                         std::string&) override {
                snapshot.systemInfo.supportedChannels = 1;
                snapshot.systemConfig.operatingMode = psb::OpMode::Normal;
                psb::svc::ChannelSnapshot ch;
                ch.boardId = topology.boardId;
                ch.channelIndex = 0;
                ch.name = topology.channelName(0);
                ch.online = true;
                ch.config.configuredTargetVRaw = 100;
                ch.calibration.outCalK = 10000;
                snapshot.channels = {ch};
                return true;
            }
            bool poll(psb::svc::BoardSnapshot&, std::string&, int) override { return true; }
            bool refreshConfig(psb::svc::BoardSnapshot& snapshot, std::string&) override {
                ++refreshCalls;
                snapshot.systemConfig.operatingMode = psb::OpMode::Automatic;
                snapshot.channels[0].config.configuredTargetVRaw = static_cast<int16_t>(refreshCalls * 111);
                snapshot.channels[0].calibration.outCalK = static_cast<uint16_t>(9000 + refreshCalls);
                return true;
            }
            bool writeOperatingMode(psb::OpMode, std::string&) override { return true; }
            bool setExtEnvPollInterval(uint16_t, std::string&) override { return true; }
            bool writeConfiguredTargetVoltage(int, int32_t, std::string&) override { return true; }
            bool sendOutputAction(int, psb::OutputAction, std::string&) override { return true; }
            bool sendChannelFaultCommand(int, psb::ChannelFaultCommand, std::string&) override { return true; }
            bool sendParamAction(int, psb::ParamAction, std::string&) override { return true; }
            void disconnect() override {}
        };

        auto io = std::make_unique<RefreshMockIo>();
        auto* rawIo = io.get();
        psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-refresh", "/dev/test", 1), std::move(io));
        REQUIRE(runtime.connect(100));

        std::string err;
        REQUIRE(runtime.sendParamAction(std::nullopt, psb::ParamAction::Save, err));
        CHECK(rawIo->refreshCalls == 0);
        CHECK(runtime.snapshot().channels[0].config.configuredTargetVRaw == 100);

        REQUIRE(runtime.sendParamAction(std::nullopt, psb::ParamAction::Load, err));
        CHECK(rawIo->refreshCalls == 1);
        auto snap = runtime.snapshot();
        CHECK(snap.systemConfig.operatingMode == psb::OpMode::Automatic);
        CHECK(snap.channels[0].config.configuredTargetVRaw == 111);
        CHECK(snap.channels[0].calibration.outCalK == 9001);

        REQUIRE(runtime.sendParamAction(0, psb::ParamAction::FactoryReset, err));
        CHECK(rawIo->refreshCalls == 2);
        snap = runtime.snapshot();
        CHECK(snap.channels[0].config.configuredTargetVRaw == 222);
        CHECK(snap.channels[0].calibration.outCalK == 9002);
    }

    // 2. Real ModbusBoardRuntimeIo + SharedSerialBus test arrays verification
    {
        auto shared = std::make_shared<psb::svc::SharedSerialBus>();
        shared->port = "/dev/test-refresh";
        shared->baudRate = 115200;

        uint16_t input[1200] = {}, holding[1200] = {};
        initCompatibleBoardArrays(input, holding, 1);
        holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] = static_cast<uint16_t>(psb::OpMode::Normal);
        psb::reg::int32ToRegs(500, holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                              holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]);
        psb::reg::uint32ToRegs(10000, holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
                               holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]);
        shared->bus->attachTestArrays(1, input, holding, 1200);

        psb::svc::BoardRuntime runtime(makeBoardTopo("hvb-modbus-refresh", shared->port, 1), shared);
        REQUIRE(runtime.connect(100));
        CHECK(runtime.snapshot().channels[0].config.configuredTargetVRaw == 500);

        // Simulate firmware Load changing NVS-restored holding registers
        holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] = static_cast<uint16_t>(psb::OpMode::Automatic);
        psb::reg::int32ToRegs(1750, holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                              holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]);
        psb::reg::uint32ToRegs(10500, holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
                               holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]);

        std::string err;
        REQUIRE(runtime.sendParamAction(std::nullopt, psb::ParamAction::Load, err));
        auto snap = runtime.snapshot();
        CHECK(snap.systemConfig.operatingMode == psb::OpMode::Automatic);
        CHECK(snap.channels[0].config.configuredTargetVRaw == 1750);
        CHECK(snap.channels[0].calibration.outCalK == 10500);

        // Simulate firmware FactoryReset resetting defaults
        holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] = static_cast<uint16_t>(psb::OpMode::Normal);
        psb::reg::int32ToRegs(0, holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                              holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]);
        psb::reg::uint32ToRegs(10000, holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
                               holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]);

        REQUIRE(runtime.sendParamAction(0, psb::ParamAction::FactoryReset, err));
        snap = runtime.snapshot();
        CHECK(snap.systemConfig.operatingMode == psb::OpMode::Normal);
        CHECK(snap.channels[0].config.configuredTargetVRaw == 0);
        CHECK(snap.channels[0].calibration.outCalK == 10000);
    }
}

TEST_CASE("Core upgrades - lease-exempt allOutputsOff, observer notifications, Pass-2 rename, reconnect, and scan interleaving",
          "[core_upgrades][service_runtime]") {
    class RecordingObserver final : public psb::svc::IRuntimeObserver {
    public:
        std::mutex mtx;
        std::vector<std::pair<std::string, std::string>> renamed;
        std::vector<psb::svc::ServiceEventKind> events;
        std::vector<std::string> sampledBoards;

        void onBoardSampled(const psb::svc::TopologyBoardSnapshot& topo,
                            const psb::svc::BoardSnapshot& board) override {
            std::lock_guard<std::mutex> lk(mtx);
            sampledBoards.push_back(topo.boardId + ":" + std::to_string(board.channels.size()));
        }
        void onServiceEvent(const psb::svc::ServiceEvent& event) override {
            std::lock_guard<std::mutex> lk(mtx);
            events.push_back(event.kind);
        }
        void onBoardRenamed(const std::string& oldBoardId, const std::string& newBoardId) override {
            std::lock_guard<std::mutex> lk(mtx);
            renamed.emplace_back(oldBoardId, newBoardId);
        }
    };

    // Verify EventRing::subscribe does not hold mutex during listener callback
    {
        psb::svc::EventRing ring(8);
        bool reentered = false;
        const auto subId = ring.subscribe([&](const psb::svc::ServiceEvent& ev) {
            const auto replay = ring.replayAfter(0);
            reentered = (!replay.events.empty() && replay.events.back().sequence == ev.sequence);
        });
        REQUIRE(subId != 0);
        ring.append(psb::svc::ServiceEventKind::ServiceStarted, "test", "ok");
        CHECK(reentered);
        ring.unsubscribe(subId);
    }

    psb::svc::ServiceConfig cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = tempPath("psb_svc_upgrades_topo.toml");
    cfg.pollIntervalMs = 80;
    cfg.connectTimeoutMs = 100;
    cfg.reconnectInitialBackoffMs = 50;
    cfg.reconnectMaxBackoffMs = 150;

    psb::TopologyConfig topo;
    psb::BusConfig bus1{"bus1", "/dev/test-upg-1", 115200, {{"b1", 1, {"ch0", "ch1"}}}};
    psb::BusConfig bus2{"bus2", "/dev/test-upg-2", 115200, {{"b2", 2, {"lv0"}}}};
    topo.buses = {bus1, bus2};
    topo.groups.push_back({"hv-group", {{"b1", 0, "main"}}});
    REQUIRE(topo.save(cfg.topologyPath));

    auto runtimeOpt = psb::svc::ServiceRuntime::create(cfg);
    REQUIRE(runtimeOpt.has_value());
    auto& runtime = **runtimeOpt;

    auto observer = std::make_shared<RecordingObserver>();
    runtime.addObserver(observer);

    uint16_t in1[1200] = {}, hold1[1200] = {};
    uint16_t in2[1200] = {}, hold2[1200] = {};
    initCompatibleBoardArrays(in1, hold1, 2);
    initCompatibleBoardArrays(in2, hold2, 1);

    auto shared1 = runtime.sharedBusForEndpoint("/dev/test-upg-1", 115200);
    auto shared2 = runtime.sharedBusForEndpoint("/dev/test-upg-2", 115200);
    REQUIRE(shared1 != nullptr);
    REQUIRE(shared2 != nullptr);

    // Leave shared2 detached initially to test BusScheduler auto-recovery on ServiceRuntime
    shared1->bus->attachTestArrays(1, in1, hold1, 1200);

    runtime.start();

    auto snap = runtime.snapshot();
    REQUIRE(snap.boards.size() == 2);
    CHECK(snap.boards[0].state == psb::svc::BoardConnectionState::Online);
    CHECK(snap.boards[1].state == psb::svc::BoardConnectionState::Offline);

    // Attach shared2 test arrays after start() and verify BusScheduler brings b2 Online automatically
    shared2->bus->attachTestArrays(2, in2, hold2, 1200);
    REQUIRE(waitUntil([&]() {
        const auto s = runtime.snapshot();
        return s.boards.size() == 2 && s.boards[1].state == psb::svc::BoardConnectionState::Online;
    }));

    // Verify scanSerialPort works seamlessly while BusScheduler is running
    psb::svc::ServiceAccessPolicy allPolicy;
    allPolicy.allowLocalMutatingOperations = true;
    allPolicy.allowRemoteMutatingOperations = true;

    psb::svc::ServiceRequestContext aliceReq{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:alice",
    };
    aliceReq.clientKind = "gateway";
    aliceReq.operatorId = "alice";
    aliceReq.operatorDisplayName = "Alice";
    aliceReq.credentialType = "individual";
    aliceReq.roles = {"operator"};

    const auto lease = runtime.acquireWriteLease(aliceReq, "tab-1");
    REQUIRE(lease.allowed);
    REQUIRE(lease.state.held);

    // Bob does NOT hold the WriteLease: normal commands are rejected,
    // but lease-exempt allOutputsOff SUCCEEDS!
    psb::svc::ServiceRequestContext bobReq{
        psb::svc::ServiceClientLocation::Remote,
        psb::svc::ServiceOperationKind::MutatingCommand,
        "gateway:bob",
    };
    bobReq.clientKind = "gateway";
    bobReq.operatorId = "bob";
    bobReq.operatorDisplayName = "Bob";
    bobReq.credentialType = "individual";
    bobReq.roles = {"operator"};

    const auto normalDenied =
        runtime.sendOutputAction(allPolicy, bobReq, "b1", 0, psb::OutputAction::Enable);
    CHECK(normalDenied.status == psb::svc::ServiceCommandStatus::Rejected);

    // Policy check still enforced when remote mutating ops are disabled
    psb::svc::ServiceAccessPolicy localOnlyPolicy;
    localOnlyPolicy.allowLocalMutatingOperations = true;
    localOnlyPolicy.allowRemoteMutatingOperations = false;
    const auto policyRejected = runtime.allOutputsOff(localOnlyPolicy, bobReq, true);
    REQUIRE(policyRejected.size() == 1);
    CHECK(policyRejected[0].result.status == psb::svc::ServiceCommandStatus::Rejected);

    std::vector<psb::svc::ServiceCommandAuditRecord> audited;
    runtime.setCommandAuditSink([&](const psb::svc::ServiceCommandAuditRecord& rec) {
        audited.push_back(rec);
    });

    const auto allOffRes = runtime.allOutputsOff(allPolicy, bobReq, true);
    REQUIRE(allOffRes.size() == 3);
    for (const auto& item : allOffRes) {
        CHECK(item.result.status == psb::svc::ServiceCommandStatus::Completed);
        CHECK(item.result.completed);
    }
    CHECK(hold1[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
    CHECK(hold1[psb::reg::chAddr(1, CH_OUTPUT_ACTION)] ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
    CHECK(hold2[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
    REQUIRE_FALSE(audited.empty());
    CHECK(audited.back().command == "all-outputs-off");
    CHECK(audited.back().completed);

    // Scoped allOutputsOff (group filter + graceful)
    hold1[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] = 0;
    hold1[psb::reg::chAddr(1, CH_OUTPUT_ACTION)] = 0;
    const auto groupOffRes = runtime.allOutputsOff(allPolicy, bobReq, false, "", "hv-group");
    REQUIRE(groupOffRes.size() == 1);
    CHECK(groupOffRes[0].boardId == "b1");
    CHECK(groupOffRes[0].channelIndex == 0);
    CHECK(groupOffRes[0].result.completed);
    CHECK(hold1[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
          static_cast<uint16_t>(psb::OutputAction::DisableGraceful));
    CHECK(hold1[psb::reg::chAddr(1, CH_OUTPUT_ACTION)] == 0);

    // Unmatched board filter returns explicit NotFound failure instead of empty Completed
    const auto missingBoardRes = runtime.allOutputsOff(allPolicy, bobReq, true, "no-such-board", "");
    REQUIRE(missingBoardRes.size() == 1);
    CHECK(missingBoardRes[0].result.status == psb::svc::ServiceCommandStatus::NotFound);
    CHECK_FALSE(missingBoardRes[0].result.completed);

    // Disconnected, unreachable board targeted explicitly returns Failed (unconfirmed shutoff)
    shared2->bus->detachTestArrays(2);
    const auto discRes = runtime.disconnectBoard(allPolicy, bobReq, "b2");
    (void)discRes;
    const auto offlineFilteredRes = runtime.allOutputsOff(allPolicy, bobReq, true, "b2", "");
    REQUIRE_FALSE(offlineFilteredRes.empty());
    CHECK_FALSE(offlineFilteredRes[0].result.completed);
    CHECK(offlineFilteredRes[0].result.status == psb::svc::ServiceCommandStatus::Failed);

    // Live scan on scheduler-managed bus
    psb::svc::ServiceRequestContext localReq{
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };
    const auto scanRes = runtime.scanSerialPort(allPolicy, localReq, "/dev/test-upg-1", 115200, 1, 3);
    REQUIRE(scanRes.ok);
    REQUIRE(scanRes.discovered.size() == 1);
    CHECK(scanRes.discovered[0].slaveId == 1);

    // replaceTopology Pass-2 rename (same port, baud, slaveId, new nickname) invokes onBoardRenamed
    psb::TopologyConfig renamedTopo = topo;
    renamedTopo.buses[0].boards[0].nickname = "b1-renamed";
    renamedTopo.groups[0].channels[0].boardNickname = "b1-renamed";
    const auto replaceRes = runtime.replaceTopology(allPolicy, localReq, renamedTopo, false);
    REQUIRE(replaceRes.status == psb::svc::ServiceCommandStatus::Completed);

    {
        std::lock_guard<std::mutex> lk(observer->mtx);
        REQUIRE(observer->renamed.size() == 1);
        CHECK(observer->renamed[0].first == "b1");
        CHECK(observer->renamed[0].second == "b1-renamed");
        CHECK_FALSE(observer->sampledBoards.empty());
        CHECK_FALSE(observer->events.empty());
    }

    runtime.removeObserver(observer);
    runtime.stop();
    std::filesystem::remove(cfg.topologyPath);
}
