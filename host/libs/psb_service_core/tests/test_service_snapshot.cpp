#include "service_snapshot.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Snapshots - topology projection uses names as IDs", "[service_snapshot]") {
    psb::TopologyConfig topo;
    psb::BusConfig bus;
    bus.name = "bench";
    bus.port = "/dev/ttyACM2";
    psb::BoardConfig board;
    board.nickname = "hvb-left";
    board.slaveId = 1;
    board.channelAliases = {"bias", "guard"};
    bus.boards.push_back(board);
    topo.buses.push_back(bus);
    psb::GroupConfig group;
    group.name = "detectors";
    group.channels.push_back({"hvb-left", 0, "D0"});
    topo.groups.push_back(group);

    auto snapshot = psb::svc::makeTopologySnapshot(topo, 7);

    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.revision == 7);
    CHECK(snapshot.boards[0].boardId == "hvb-left");
    CHECK(snapshot.boards[0].channelNames[0] == "bias");
    REQUIRE(snapshot.groups.size() == 1);
    CHECK(snapshot.groups[0].groupId == "detectors");
    CHECK(snapshot.groups[0].channels[0].groupChannelId == "detectors/D0");
}

TEST_CASE("Snapshots - empty channel alias falls back to CHn", "[service_snapshot]") {
    psb::TopologyConfig topo = psb::TopologyConfig::singleBoard("/dev/ttyACM2", 115200, 1, "board1");
    topo.buses[0].boards[0].channelAliases = {"", "named"};

    auto snapshot = psb::svc::makeTopologySnapshot(topo, 1);

    REQUIRE(snapshot.boards.size() == 1);
    CHECK(snapshot.boards[0].channelName(0) == "CH0");
    CHECK(snapshot.boards[0].channelName(1) == "named");
    CHECK(snapshot.boards[0].channelName(2) == "CH2");
}
