#include "service_commands.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <memory>
#include <string>

namespace {

class FakeBoardIo final : public psb::svc::BoardRuntimeIo {
public:
    bool connectOk = true;
    std::string connectError;
    bool opOk = true;
    std::string opError;
    int connectCalls = 0;
    int disconnectCalls = 0;

    bool connect(const psb::svc::TopologyBoardSnapshot& topology,
                 int,
                 psb::svc::BoardSnapshot& snapshot,
                 std::string& error) override {
        ++connectCalls;
        if (!connectOk) {
            error = connectError;
            return false;
        }
        snapshot.boardId = topology.boardId;
        snapshot.state = psb::svc::BoardConnectionState::Online;
        snapshot.systemInfo.sysCapFlags |= psb::SysCap::EXT_ENV_SENSOR;
        snapshot.systemInfo.extEnvStatus = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
        snapshot.systemInfo.extEnvPollIntervalSec = 5;
        psb::svc::ChannelSnapshot ch;
        ch.boardId = topology.boardId;
        ch.channelIndex = 0;
        ch.name = "CH0";
        ch.capabilityFlags = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE;
        ch.online = true;
        snapshot.channels = {ch};
        return true;
    }

    bool poll(psb::svc::BoardSnapshot&, std::string&, int) override { return true; }

    bool writeOperatingMode(psb::OpMode, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    bool setExtEnvPollInterval(uint16_t, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    bool writeConfiguredTargetVoltage(int, int16_t, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    bool sendOutputAction(int, psb::OutputAction, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    bool sendChannelFaultCommand(int, psb::ChannelFaultCommand, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    bool sendParamAction(int, psb::ParamAction, std::string& error) override {
        if (!opOk) {
            error = opError;
            return false;
        }
        return true;
    }

    void disconnect() override { ++disconnectCalls; }
};

psb::svc::TopologyBoardSnapshot makeBoardSnapshotSpec() {
    psb::svc::TopologyBoardSnapshot spec;
    spec.busName = "bus1";
    spec.boardId = "hvb-1";
    spec.port = "/dev/ttyFAKE0";
    spec.baudRate = 115200;
    spec.slaveId = 1;
    return spec;
}

psb::svc::ServiceCommandResult makeAcceptedAuthWithOverride() {
    return {
        psb::svc::ServiceCommandStatus::Completed,
        true,
        false,
        "",
        {"lease-1", "alice", "local_override"},
    };
}

} // namespace

TEST_CASE("service_commands - connect, reconnect, and disconnect emit expected events and preserve override",
          "[service_commands]") {
    auto io = std::make_unique<FakeBoardIo>();
    auto* rawIo = io.get();
    psb::svc::BoardRuntime board(makeBoardSnapshotSpec(), std::move(io));
    psb::svc::EventRing events(32);
    const auto auth = makeAcceptedAuthWithOverride();

    const auto connRes = psb::svc::executeBoardConnect(board, "hvb-1", auth, false, 100, 100, events);
    CHECK(connRes.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(connRes.accepted);
    CHECK(connRes.completed);
    CHECK(connRes.message == "board connected");
    CHECK(connRes.overrideMetadata.overrideKind == "local_override");
    CHECK(rawIo->connectCalls == 1);

    const auto reconnRes = psb::svc::executeBoardReconnect(board, "hvb-1", auth, false, 100, 100, events);
    CHECK(reconnRes.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(reconnRes.message == "board reconnected");
    CHECK(rawIo->disconnectCalls == 1);
    CHECK(rawIo->connectCalls == 2);

    const auto discRes = psb::svc::executeBoardDisconnect(board, "hvb-1", auth, events);
    CHECK(discRes.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(discRes.message == "board disconnected");
    CHECK(discRes.overrideMetadata.leaseId == "lease-1");
    CHECK(rawIo->disconnectCalls == 2);

    rawIo->connectOk = false;
    rawIo->connectError.clear();
    const auto failConn = psb::svc::executeBoardConnect(board, "hvb-1", auth, false, 100, 100, events);
    CHECK(failConn.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(failConn.accepted);
    CHECK_FALSE(failConn.completed);
    CHECK(failConn.message == "connect failed");
    CHECK(failConn.overrideMetadata.overrideKind == "local_override");
}

TEST_CASE("service_commands - board and channel actions handle success and fallback error messages",
          "[service_commands]") {
    auto io = std::make_unique<FakeBoardIo>();
    auto* rawIo = io.get();
    psb::svc::BoardRuntime board(makeBoardSnapshotSpec(), std::move(io));
    psb::svc::EventRing events(32);
    const auto auth = makeAcceptedAuthWithOverride();

    REQUIRE(board.connect(100));

    const auto modeOk = psb::svc::executeSetOperatingMode(board, "hvb-1", psb::OpMode::Normal, auth, events);
    CHECK(modeOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(modeOk.message == "operating mode set to Normal");
    CHECK(modeOk.overrideMetadata.leaseId == "lease-1");

    const auto targetOk =
        psb::svc::executeSetConfiguredTargetVoltage(board, "hvb-1", 0, 1000, auth, events);
    CHECK(targetOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(targetOk.message == "channel target set");

    const auto outOk =
        psb::svc::executeSendOutputAction(board, "hvb-1", 0, psb::OutputAction::Enable, auth, events);
    CHECK(outOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(outOk.message == std::string("output action sent: ") + psb::outputActionName(psb::OutputAction::Enable));

    const auto faultOk = psb::svc::executeSendChannelFaultCommand(
        board, "hvb-1", 0, psb::ChannelFaultCommand::ClearFaultHistory, auth, events);
    CHECK(faultOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(faultOk.message ==
          std::string("channel fault command sent: ") +
              psb::faultCommandName(psb::ChannelFaultCommand::ClearFaultHistory));

    const auto paramOk =
        psb::svc::executeSendParamAction(board, "hvb-1", std::nullopt, psb::ParamAction::Save, auth, events);
    CHECK(paramOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(paramOk.message == std::string("param action sent: ") + psb::paramActionName(psb::ParamAction::Save));

    const auto envPauseOk = psb::svc::executeSetExtEnvPollInterval(board, "hvb-1", 0, auth, events);
    CHECK(envPauseOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(envPauseOk.message == "ext env polling paused (0 s)");
    CHECK(envPauseOk.overrideMetadata.leaseId == "lease-1");

    const auto envSetOk = psb::svc::executeSetExtEnvPollInterval(board, "hvb-1", 30, auth, events);
    CHECK(envSetOk.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(envSetOk.message == "ext env poll interval set to 30 s");

    rawIo->opOk = false;
    rawIo->opError = "bus timeout";
    const auto envFail = psb::svc::executeSetExtEnvPollInterval(board, "hvb-1", 10, auth, events);
    CHECK(envFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(envFail.message == "bus timeout");
    CHECK(envFail.overrideMetadata.overrideKind == "local_override");
    const auto modeFail = psb::svc::executeSetOperatingMode(board, "hvb-1", psb::OpMode::Normal, auth, events);
    CHECK(modeFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(modeFail.message == "bus timeout");
    CHECK(modeFail.overrideMetadata.overrideKind == "local_override");

    const auto targetFail =
        psb::svc::executeSetConfiguredTargetVoltage(board, "hvb-1", 0, 1000, auth, events);
    CHECK(targetFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(targetFail.message == "bus timeout");

    const auto outFail =
        psb::svc::executeSendOutputAction(board, "hvb-1", 0, psb::OutputAction::DisableGraceful, auth, events);
    CHECK(outFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(outFail.message == "bus timeout");

    const auto faultFail = psb::svc::executeSendChannelFaultCommand(
        board, "hvb-1", 0, psb::ChannelFaultCommand::ClearActiveFaultBlock, auth, events);
    CHECK(faultFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(faultFail.message == "bus timeout");

    const auto paramFail =
        psb::svc::executeSendParamAction(board, "hvb-1", 0, psb::ParamAction::Load, auth, events);
    CHECK(paramFail.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(paramFail.message == "bus timeout");
}

TEST_CASE("service_commands - executeSaveTopology persists topology and reports save failures",
          "[service_commands]") {
    psb::svc::EventRing events(16);
    const auto auth = makeAcceptedAuthWithOverride();
    const auto topo = psb::TopologyConfig::singleBoard("/dev/ttyFAKE0", 115200, 1, "hvb-1");

    const auto okPath = psb::test::tempPath("cmd_save_topology.toml");
    const auto okRes = psb::svc::executeSaveTopology(topo, okPath, "topology", auth, events);
    CHECK(okRes.status == psb::svc::ServiceCommandStatus::Completed);
    CHECK(okRes.message == "topology saved");
    CHECK(okRes.overrideMetadata.leaseId == "lease-1");

    const auto dirPath = psb::test::tempPath("cmd_save_dir_conflict");
    std::filesystem::create_directories(dirPath);
    const auto badRes = psb::svc::executeSaveTopology(topo, dirPath, "topology", auth, events);
    CHECK(badRes.status == psb::svc::ServiceCommandStatus::Failed);
    CHECK(badRes.message == "topology save failed");
    CHECK(badRes.overrideMetadata.leaseId == "lease-1");
}
