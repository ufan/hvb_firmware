#include "board_runtime.h"
#include "bus_scheduler.h"
#include "psb/transport/modbus_transport.h"
#include "register_map.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

class FakeBoardRuntimeIo : public psb::svc::BoardRuntimeIo {
public:
    bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                 int,
                 psb::svc::BoardSnapshot& snapshot,
                 std::string& error) override {
        if (!connectOk) {
            error = connectError;
            return false;
        }

        snapshot.systemInfo.supportedChannels = static_cast<int>(channelCount);
        snapshot.systemInfo.protoMajor = VC_PROTOCOL_MAJOR;
        snapshot.systemInfo.protoMinor = VC_PROTOCOL_MINOR;
        if (extEnvSupported) {
            snapshot.systemInfo.sysCapFlags |= psb::SysCap::EXT_ENV_SENSOR;
            snapshot.systemInfo.extEnvTempRaw = 234;
            snapshot.systemInfo.extEnvHumidityRaw = 452;
            snapshot.systemInfo.extEnvPressureRaw = 10132;
            snapshot.systemInfo.extEnvStatus = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
            snapshot.systemInfo.extEnvPollIntervalSec = 5;
            snapshot.systemConfig.extEnvPollIntervalSec = 5;
        }
        snapshot.systemConfig.slaveAddr = snapshot.slaveId;
        snapshot.channels.clear();
        for (int ch = 0; ch < snapshot.systemInfo.supportedChannels; ++ch) {
            psb::svc::ChannelSnapshot channel;
            channel.boardId = topology.boardId;
            channel.channelIndex = ch;
            channel.name = topology.channelName(ch);
            channel.online = true;
            channel.live.voltageRaw = static_cast<int16_t>(100 + ch);
            channel.live.currentRaw = static_cast<int16_t>(200 + ch);
            channel.capabilityFlags = 0x55;
            channel.live.chCapFlags = channel.capabilityFlags;
            snapshot.channels.push_back(channel);
        }
        return true;
    }

    bool poll(psb::svc::BoardSnapshot& snapshot, std::string& error, int timeoutMs) override {
        ++pollCalls;
        lastPollTimeoutMs = timeoutMs;
        if (!pollOk) {
            error = pollError;
            return false;
        }

        for (auto& channel : snapshot.channels) {
            channel.live.voltageRaw = pollVoltage;
            channel.online = true;
        }
        return true;
    }

    bool writeOperatingMode(psb::OpMode mode, std::string& error) override {
        ++writeOperatingModeCalls;
        if (!writeOperatingModeOk) {
            error = writeOperatingModeError;
            return false;
        }
        lastMode = mode;
        return true;
    }

    bool setExtEnvPollInterval(uint16_t seconds, std::string& error) override {
        ++setExtEnvPollIntervalCalls;
        if (!setExtEnvPollIntervalOk) {
            error = setExtEnvPollIntervalError;
            return false;
        }
        lastExtEnvPollIntervalSec = seconds;
        return true;
    }

    bool writeConfiguredTargetVoltage(int channelIndex, int32_t raw, std::string& error) override {
        ++writeTargetVoltageCalls;
        if (!writeTargetVoltageOk) {
            error = writeTargetVoltageError;
            return false;
        }
        lastTargetChannel = channelIndex;
        lastTargetVoltageRaw = raw;
        return true;
    }

    bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) override {
        ++sendOutputActionCalls;
        const int active = ++activeOutputActionCalls;
        int observed = maxConcurrentOutputActionCalls.load();
        while (active > observed &&
               !maxConcurrentOutputActionCalls.compare_exchange_weak(observed, active)) {
        }
        if (sendOutputActionDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sendOutputActionDelayMs));
        }
        if (!sendOutputActionOk) {
            --activeOutputActionCalls;
            error = sendOutputActionError;
            return false;
        }
        lastOutputActionChannel = channelIndex;
        lastOutputAction = action;
        --activeOutputActionCalls;
        return true;
    }

    bool sendChannelFaultCommand(int channelIndex,
                                 psb::ChannelFaultCommand command,
                                 std::string& error) override {
        ++sendFaultCommandCalls;
        if (!sendFaultCommandOk) {
            error = sendFaultCommandError;
            return false;
        }
        lastFaultCommandChannel = channelIndex;
        lastFaultCommand = command;
        return true;
    }

    bool sendParamAction(int channelScope, psb::ParamAction action, std::string& error) override {
        ++sendParamActionCalls;
        if (!sendParamActionOk) {
            error = sendParamActionError;
            return false;
        }
        lastParamActionScope = channelScope;
        lastParamAction = action;
        return true;
    }

    void disconnect() override {
        disconnected = true;
    }

    bool connectOk = true;
    bool pollOk = true;
    bool writeOperatingModeOk = true;
    bool setExtEnvPollIntervalOk = true;
    bool extEnvSupported = false;
    bool writeTargetVoltageOk = true;
    bool sendOutputActionOk = true;
    bool sendFaultCommandOk = true;
    bool sendParamActionOk = true;
    bool disconnected = false;
    size_t channelCount = 2;
    int pollCalls = 0;
    int lastPollTimeoutMs = -1;
    int writeOperatingModeCalls = 0;
    int setExtEnvPollIntervalCalls = 0;
    uint16_t lastExtEnvPollIntervalSec = 0;
    int writeTargetVoltageCalls = 0;
    int sendOutputActionCalls = 0;
    int sendFaultCommandCalls = 0;
    int sendParamActionCalls = 0;
    std::atomic<int> activeOutputActionCalls{0};
    std::atomic<int> maxConcurrentOutputActionCalls{0};
    int lastTargetChannel = -1;
    int lastOutputActionChannel = -1;
    int lastFaultCommandChannel = -1;
    int lastParamActionScope = -99;
    int16_t pollVoltage = 321;
    int32_t lastTargetVoltageRaw = 0;
    int sendOutputActionDelayMs = 0;
    psb::OpMode lastMode = psb::OpMode::Normal;
    psb::OutputAction lastOutputAction = psb::OutputAction::None;
    psb::ChannelFaultCommand lastFaultCommand = psb::ChannelFaultCommand::None;
    psb::ParamAction lastParamAction = psb::ParamAction::None;
    std::string connectError = "connect failed";
    std::string pollError = "poll failed";
    std::string writeOperatingModeError = "write mode failed";
    std::string setExtEnvPollIntervalError = "set ext env poll interval failed";
    std::string writeTargetVoltageError = "write target failed";
    std::string sendOutputActionError = "send action failed";
    std::string sendFaultCommandError = "send fault command failed";
    std::string sendParamActionError = "send param action failed";
};

psb::svc::TopologyBoardSnapshot testTopology() {
    psb::svc::TopologyBoardSnapshot topology;
    topology.boardId = "bench";
    topology.port = "/dev/test";
    topology.baudRate = 115200;
    topology.slaveId = 3;
    topology.channelNames = {"bias", "anode"};
    return topology;
}

} // namespace

TEST_CASE("BoardRuntime - fake IO connect populates online snapshot", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));

    REQUIRE(runtime.connect(100));

    const auto snapshot = runtime.snapshot();
    CHECK(snapshot.state == psb::svc::BoardConnectionState::Online);
    CHECK(snapshot.lastError.empty());
    REQUIRE(snapshot.channels.size() == fake->channelCount);
    CHECK(snapshot.channels[0].name == "bias");
    CHECK(snapshot.channels[1].name == "anode");
    CHECK(snapshot.channels[0].online);
}

TEST_CASE("BoardRuntime - fake IO poll refreshes cached channel values", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    fake->pollVoltage = 777;
    runtime.pollOnce();

    const auto snapshot = runtime.snapshot();
    CHECK(fake->pollCalls == 1);
    REQUIRE(snapshot.channels.size() == 2);
    CHECK(snapshot.channels[0].live.voltageRaw == 777);
    CHECK(snapshot.channels[1].live.voltageRaw == 777);
    CHECK(snapshot.state == psb::svc::BoardConnectionState::Online);
}

TEST_CASE("BoardRuntime - poll uses fixed 300 ms transaction timeout", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    runtime.pollOnce();

    CHECK(fake->lastPollTimeoutMs == 300);
}

TEST_CASE("BoardRuntime - fake IO poll failure marks board offline", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io), 1);
    REQUIRE(runtime.connect(100));

    fake->pollOk = false;
    fake->pollError = "timeout";
    runtime.pollOnce();

    const auto snapshot = runtime.snapshot();
    CHECK(snapshot.state == psb::svc::BoardConnectionState::Offline);
    CHECK(snapshot.lastError == "timeout");
    REQUIRE(snapshot.channels.size() == 2);
    CHECK_FALSE(snapshot.channels[0].online);
    CHECK_FALSE(snapshot.channels[1].online);
}

TEST_CASE("BoardRuntime - transient poll failures are tolerated until threshold", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io), 2);
    REQUIRE(runtime.connect(100));

    fake->pollOk = false;
    fake->pollError = "timeout";
    runtime.pollOnce();

    auto snapshot = runtime.snapshot();
    CHECK(snapshot.state == psb::svc::BoardConnectionState::Online);
    CHECK(snapshot.lastError.empty());

    runtime.pollOnce();

    snapshot = runtime.snapshot();
    CHECK(snapshot.state == psb::svc::BoardConnectionState::Offline);
    CHECK(snapshot.lastError == "timeout");
}

TEST_CASE("BoardRuntime - stop disconnects fake IO and marks offline", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    runtime.stop();

    CHECK(fake->disconnected);
    CHECK(runtime.snapshot().state == psb::svc::BoardConnectionState::Offline);
}

TEST_CASE("BoardRuntime - set operating mode writes IO and updates cache", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.setOperatingMode(psb::OpMode::Automatic, error));

    CHECK(fake->writeOperatingModeCalls == 1);
    CHECK(fake->lastMode == psb::OpMode::Automatic);
    CHECK(error.empty());
    CHECK(runtime.snapshot().systemConfig.operatingMode == psb::OpMode::Automatic);
}

TEST_CASE("BoardRuntime - set operating mode failure leaves cache unchanged", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    fake->writeOperatingModeOk = false;
    fake->writeOperatingModeError = "denied";
    std::string error;

    CHECK_FALSE(runtime.setOperatingMode(psb::OpMode::Automatic, error));
    CHECK(fake->writeOperatingModeCalls == 1);
    CHECK(error == "denied");
    CHECK(runtime.snapshot().systemConfig.operatingMode == psb::OpMode::Normal);
}

TEST_CASE("BoardRuntime - set configured target voltage writes IO and updates cache", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.setConfiguredTargetVoltage(1, 1234, error));

    CHECK(fake->writeTargetVoltageCalls == 1);
    CHECK(fake->lastTargetChannel == 1);
    CHECK(fake->lastTargetVoltageRaw == 1234);
    CHECK(error.empty());
    REQUIRE(runtime.snapshot().channels.size() == 2);
    CHECK(runtime.snapshot().channels[1].config.configuredTargetVRaw == 1234);
}

TEST_CASE("BoardRuntime - set configured target voltage rejects invalid channel", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.setConfiguredTargetVoltage(2, 1234, error));

    CHECK(error == "channel not found");
}

TEST_CASE("BoardRuntime - set configured target voltage failure leaves cache unchanged", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    fake->writeTargetVoltageOk = false;
    fake->writeTargetVoltageError = "denied";
    std::string error;

    CHECK_FALSE(runtime.setConfiguredTargetVoltage(1, 1234, error));
    CHECK(fake->writeTargetVoltageCalls == 1);
    CHECK(error == "denied");
    REQUIRE(runtime.snapshot().channels.size() == 2);
    CHECK(runtime.snapshot().channels[1].config.configuredTargetVRaw == 0);
}

TEST_CASE("BoardRuntime - send output action writes IO", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.sendOutputAction(1, psb::OutputAction::Enable, error));

    CHECK(fake->sendOutputActionCalls == 1);
    CHECK(fake->lastOutputActionChannel == 1);
    CHECK(fake->lastOutputAction == psb::OutputAction::Enable);
}

TEST_CASE("BoardRuntime - send output action rejects invalid channel", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendOutputAction(2, psb::OutputAction::Enable, error));

    CHECK(error == "channel not found");
    CHECK(fake->sendOutputActionCalls == 0);
}

TEST_CASE("BoardRuntime - send output action rejects protection-only actions", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendOutputAction(0, psb::OutputAction::ForceOutputZero, error));

    CHECK(error == "invalid output action for host context");
    CHECK(fake->sendOutputActionCalls == 0);
}

TEST_CASE("BoardRuntime - send output action failure is reported", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    fake->sendOutputActionOk = false;
    fake->sendOutputActionError = "action denied";
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendOutputAction(0, psb::OutputAction::Enable, error));

    CHECK(error == "action denied");
}

TEST_CASE("BoardRuntime - commands against one board are serialized", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    fake->sendOutputActionDelayMs = 50;
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    bool firstOk = false;
    bool secondOk = false;
    std::thread first([&] {
        std::string error;
        firstOk = runtime.sendOutputAction(0, psb::OutputAction::Enable, error);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::thread second([&] {
        std::string error;
        secondOk = runtime.sendOutputAction(1, psb::OutputAction::DisableGraceful, error);
    });

    first.join();
    second.join();

    CHECK(firstOk);
    CHECK(secondOk);
    CHECK(fake->sendOutputActionCalls == 2);
    CHECK(fake->maxConcurrentOutputActionCalls.load() == 1);
}

TEST_CASE("BoardRuntime - send channel fault command writes IO", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.sendChannelFaultCommand(1, psb::ChannelFaultCommand::ClearActiveFaultBlock, error));

    CHECK(fake->sendFaultCommandCalls == 1);
    CHECK(fake->lastFaultCommandChannel == 1);
    CHECK(fake->lastFaultCommand == psb::ChannelFaultCommand::ClearActiveFaultBlock);
}

TEST_CASE("BoardRuntime - send channel fault command rejects invalid channel", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendChannelFaultCommand(2, psb::ChannelFaultCommand::ClearActiveFaultBlock, error));

    CHECK(error == "channel not found");
    CHECK(fake->sendFaultCommandCalls == 0);
}

TEST_CASE("BoardRuntime - send channel fault command failure is reported", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    fake->sendFaultCommandOk = false;
    fake->sendFaultCommandError = "fault command denied";
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendChannelFaultCommand(0, psb::ChannelFaultCommand::ClearFaultHistory, error));

    CHECK(error == "fault command denied");
}

TEST_CASE("BoardRuntime - send system param action writes IO", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.sendParamAction(std::nullopt, psb::ParamAction::Save, error));

    CHECK(fake->sendParamActionCalls == 1);
    CHECK(fake->lastParamActionScope == -1);
    CHECK(fake->lastParamAction == psb::ParamAction::Save);
}

TEST_CASE("BoardRuntime - send channel param action writes IO", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    REQUIRE(runtime.sendParamAction(1, psb::ParamAction::Load, error));

    CHECK(fake->sendParamActionCalls == 1);
    CHECK(fake->lastParamActionScope == 1);
    CHECK(fake->lastParamAction == psb::ParamAction::Load);
}

TEST_CASE("BoardRuntime - send channel param action rejects invalid channel", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendParamAction(2, psb::ParamAction::Save, error));

    CHECK(error == "channel not found");
    CHECK(fake->sendParamActionCalls == 0);
}

TEST_CASE("BoardRuntime - send param action rejects software reset", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendParamAction(std::nullopt, psb::ParamAction::SoftwareReset, error));

    CHECK(error == "param action must be save, load, or factory-reset");
    CHECK(fake->sendParamActionCalls == 0);
}

TEST_CASE("BoardRuntime - send param action failure is reported", "[board_runtime]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    fake->sendParamActionOk = false;
    fake->sendParamActionError = "param action denied";
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    std::string error;
    CHECK_FALSE(runtime.sendParamAction(std::nullopt, psb::ParamAction::FactoryReset, error));

    CHECK(error == "param action denied");
}

TEST_CASE("BoardRuntime - setExtEnvPollInterval validates capability, range, and updates snapshot",
          "[board_runtime][ext-env]") {
    auto io = std::make_unique<FakeBoardRuntimeIo>();
    auto* fake = io.get();
    fake->extEnvSupported = true;
    psb::svc::BoardRuntime runtime(testTopology(), std::move(io));
    REQUIRE(runtime.connect(100));

    auto snap = runtime.snapshot();
    CHECK(snap.extEnv().supported);
    CHECK(snap.extEnv().pollIntervalSec == 5);
    CHECK(snap.extEnv().temperatureRaw == 234);

    std::string error;
    REQUIRE(runtime.setExtEnvPollInterval(0, error));
    CHECK(fake->setExtEnvPollIntervalCalls == 1);
    CHECK(fake->lastExtEnvPollIntervalSec == 0);
    snap = runtime.snapshot();
    CHECK(snap.extEnv().pollIntervalSec == 0);
    CHECK((snap.extEnv().status & psb::ExtEnvStatus::PAUSED) != 0);

    REQUIRE(runtime.setExtEnvPollInterval(3600, error));
    snap = runtime.snapshot();
    CHECK(snap.extEnv().pollIntervalSec == 3600);
    CHECK((snap.extEnv().status & psb::ExtEnvStatus::PAUSED) == 0);

    CHECK_FALSE(runtime.setExtEnvPollInterval(3601, error));
    CHECK(error.find("0..3600") != std::string::npos);

    // Unsupported board rejects write cleanly
    auto ioUnsupported = std::make_unique<FakeBoardRuntimeIo>();
    ioUnsupported->extEnvSupported = false;
    psb::svc::BoardRuntime legacyBoard(testTopology(), std::move(ioUnsupported));
    REQUIRE(legacyBoard.connect(100));
    CHECK_FALSE(legacyBoard.snapshot().extEnv().supported);
    CHECK_FALSE(legacyBoard.setExtEnvPollInterval(10, error));
    CHECK(error.find("not supported") != std::string::npos);
}

#if !defined(_WIN32)
TEST_CASE("BoardRuntime - SharedSerialBus refcounts active sessions across 2 multi-drop boards and poll-offline cleanup",
          "[board_runtime][shared_bus]") {
    const int masterFd = ::posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(masterFd >= 0);
    REQUIRE(::grantpt(masterFd) == 0);
    REQUIRE(::unlockpt(masterFd) == 0);
    const char* slaveName = ::ptsname(masterFd);
    REQUIRE(slaveName != nullptr);
    const std::string port = slaveName;

    auto isPortLocked = [&]() {
        psb::PsbSerialBus probe;
        if (probe.connect(port, 115200, 20)) {
            probe.disconnect();
            return false;
        }
        return true;
    };

    auto shared = std::make_shared<psb::svc::SharedSerialBus>();
    shared->port = port;
    shared->baudRate = 115200;

    // 1. Opening port when verifyProtocol fails and activeSessions == 0 closes the OS port immediately.
    psb::svc::TopologyBoardSnapshot deadTopo;
    deadTopo.boardId = "dead";
    deadTopo.port = port;
    deadTopo.baudRate = 115200;
    deadTopo.slaveId = 9;
    psb::svc::BoardRuntime deadRuntime(deadTopo, shared, 2);
    CHECK_FALSE(deadRuntime.connect(30));
    CHECK(shared->activeSessions == 0);
    CHECK_FALSE(isPortLocked());

    // 2. Open the physical pty port on shared->bus and attach two responder test arrays (slave #1 and #2).
    uint16_t input1[1200] = {}, holding1[1200] = {};
    input1[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input1[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input1[SYS_VARIANT_ID] = 1;
    input1[SYS_SUPPORTED_CHANNELS] = 2;

    uint16_t input2[1200] = {}, holding2[1200] = {};
    input2[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input2[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input2[SYS_VARIANT_ID] = 2;
    input2[SYS_SUPPORTED_CHANNELS] = 1;

    REQUIRE(shared->bus->connect(port, 115200, 50));
    shared->bus->attachTestArrays(1, input1, holding1, 1200);
    shared->bus->attachTestArrays(2, input2, holding2, 1200);
    REQUIRE(isPortLocked());

    psb::svc::TopologyBoardSnapshot topo1;
    topo1.boardId = "hvb-1";
    topo1.port = port;
    topo1.baudRate = 115200;
    topo1.slaveId = 1;

    psb::svc::TopologyBoardSnapshot topo2;
    topo2.boardId = "lvb-2";
    topo2.port = port;
    topo2.baudRate = 115200;
    topo2.slaveId = 2;

    psb::svc::BoardRuntime board1(topo1, shared, 2);
    psb::svc::BoardRuntime board2(topo2, shared, 2);

    REQUIRE(board1.connect(50));
    CHECK(shared->activeSessions == 1);
    REQUIRE(board2.connect(50));
    CHECK(shared->activeSessions == 2);

    // Disconnecting board 1 keeps the shared OS serial port open for board 2.
    board1.stop();
    CHECK(shared->activeSessions == 1);
    CHECK(isPortLocked());
    board2.pollOnce();
    CHECK(board2.snapshot().state == psb::svc::BoardConnectionState::Online);

    // Disconnecting board 2 drops activeSessions to 0 and releases the OS serial port.
    board2.stop();
    CHECK(shared->activeSessions == 0);
    CHECK_FALSE(isPortLocked());

    // 3. Verify pollOnce() transitioning both boards Offline also releases the OS serial port.
    REQUIRE(shared->bus->connect(port, 115200, 50));
    REQUIRE(board1.connect(50));
    REQUIRE(board2.connect(50));
    CHECK(shared->activeSessions == 2);
    CHECK(isPortLocked());

    shared->bus->detachTestArrays(1);
    board1.pollOnce();
    CHECK(board1.snapshot().state == psb::svc::BoardConnectionState::Online);
    board1.pollOnce(); // hits threshold = 2 -> transitions Offline & disconnects session 1
    CHECK(board1.snapshot().state == psb::svc::BoardConnectionState::Offline);
    CHECK(shared->activeSessions == 1);
    CHECK(isPortLocked());

    shared->bus->detachTestArrays(2);
    board2.pollOnce();
    board2.pollOnce(); // hits threshold = 2 -> transitions Offline & releases last session -> closes fd!
    CHECK(board2.snapshot().state == psb::svc::BoardConnectionState::Offline);
    CHECK(shared->activeSessions == 0);
    CHECK_FALSE(isPortLocked());

    ::close(masterFd);
}
#endif

TEST_CASE("BoardRuntime::fromTransport polls and emergency-shuts-down over MemoryModbusTransport", "[board_runtime][sdk]") {
    auto mem = std::make_shared<psb::MemoryModbusTransport>();
    mem->addSlave(1);
    const uint16_t s = psb::reg::sysAddr(0);
    mem->setInputReg(1, s + SYS_PROTOCOL_MAJOR, VC_PROTOCOL_MAJOR);
    mem->setInputReg(1, s + SYS_PROTOCOL_MINOR, VC_PROTOCOL_MINOR);
    mem->setInputReg(1, s + SYS_VARIANT_ID, 1);
    mem->setInputReg(1, s + SYS_SUPPORTED_CHANNELS, 1);
    mem->setInputReg(1, s + SYS_CURRENT_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-12)));
    mem->setInputReg(1, s + SYS_VOLTAGE_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-3)));

    const uint16_t c0 = psb::reg::chAddr(0, 0);
    mem->setInputReg(1, c0 + CH_CAPABILITY_FLAGS,
                     CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                     CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT);
    mem->setInputReg32Signed(1, c0 + CH_MEASURED_VOLTAGE_HI, 500000);

    psb::svc::TopologyBoardSnapshot topo;
    topo.busName = "ext";
    topo.boardId = "ext_hvb";
    topo.port = "external";
    topo.slaveId = 1;

    auto runtime = psb::svc::BoardRuntime::fromTransport(topo, mem);
    auto sched = std::make_shared<psb::svc::BusScheduler>();
    sched->start();
    runtime->setScheduler(sched);

    REQUIRE(runtime->connect(100));
    CHECK(runtime->snapshot().state == psb::svc::BoardConnectionState::Online);
    CHECK(runtime->snapshot().channels.size() == 1);
    CHECK(runtime->snapshot().channels[0].live.voltageRaw == 500000);

    mem->setInputReg32Signed(1, c0 + CH_MEASURED_VOLTAGE_HI, 512345);
    runtime->pollOnce();
    CHECK(runtime->snapshot().channels[0].live.voltageRaw == 512345);

    std::string err;
    REQUIRE(runtime->emergencyOutputOff(0, true, err));
    CHECK(mem->getHoldingReg(1, c0 + CH_OUTPUT_ACTION) ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));

    runtime->stop();
    sched->stop();
    // Borrowed transport remains connected even after BoardRuntime stops.
    CHECK(mem->isConnected());
}
