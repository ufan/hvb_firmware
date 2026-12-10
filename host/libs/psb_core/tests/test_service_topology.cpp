#include "service_topology.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {

psb::TopologyConfig makeBaseTopology() {
    auto topo = psb::TopologyConfig::singleBoard("/dev/ttyTEST0", 115200, 1, "hvb-1");
    topo.buses[0].name = "bus-a";
    return topo;
}

} // namespace

TEST_CASE("service_topology - loadServiceTopology handles missing, valid, and malformed files",
          "[service_topology]") {
    const auto missingPath = psb::test::tempPath("topo_unit_missing.toml");
    std::filesystem::remove(missingPath);
    const auto emptyLoaded = psb::svc::loadServiceTopology(missingPath);
    REQUIRE(emptyLoaded.has_value());
    CHECK(emptyLoaded->buses.empty());
    CHECK(emptyLoaded->groups.empty());

    const auto validPath = psb::test::tempPath("topo_unit_valid.toml");
    const auto orig = makeBaseTopology();
    REQUIRE(psb::svc::saveServiceTopology(orig, validPath));
    const auto validLoaded = psb::svc::loadServiceTopology(validPath);
    REQUIRE(validLoaded.has_value());
    REQUIRE(validLoaded->buses.size() == 1);
    CHECK(validLoaded->buses[0].boards[0].nickname == "hvb-1");

    const auto badPath = psb::test::tempPath("topo_unit_bad.toml");
    std::ofstream(badPath) << "[[bus]\n";
    CHECK_FALSE(psb::svc::loadServiceTopology(badPath).has_value());
}

TEST_CASE("service_topology - validateTopologyForService enforces all invariants and normalizes aliases",
          "[service_topology]") {
    SECTION("valid multi-bus topology normalizes empty channel alias") {
        auto topo = makeBaseTopology();
        psb::BusConfig bus2{"bus-b", "/dev/ttyTEST1", 115200, {{"lvb-1", 1, {}}}};
        topo.buses.push_back(bus2);
        topo.groups.push_back({"main", {{"hvb-1", 0, ""}, {"lvb-1", 0, "aux"}}});

        CHECK(psb::svc::validateTopologyForService(topo).empty());
        CHECK(topo.groups[0].channels[0].alias == "CH0");
        CHECK(topo.groups[0].channels[1].alias == "aux");
    }

    SECTION("bus port required and unique") {
        psb::TopologyConfig topo;
        topo.buses.push_back({"b1", "", 115200, {}});
        CHECK(psb::svc::validateTopologyForService(topo) == "port required");

        topo.buses[0].port = "/dev/ttyA";
        topo.buses.push_back({"b2", "/dev/ttyA", 115200, {}});
        CHECK(psb::svc::validateTopologyForService(topo) == "port already in use by bus");
    }

    SECTION("board nickname required and globally unique") {
        auto topo = makeBaseTopology();
        topo.buses[0].boards[0].nickname.clear();
        CHECK(psb::svc::validateTopologyForService(topo) == "nickname required");

        topo.buses[0].boards[0].nickname = "hvb-1";
        topo.buses.push_back({"bus-b", "/dev/ttyTEST1", 115200, {{"hvb-1", 2, {}}}});
        CHECK(psb::svc::validateTopologyForService(topo) == "nickname \"hvb-1\" already in use");
    }

    SECTION("slave ID bounds and per-bus uniqueness") {
        auto topo = makeBaseTopology();
        topo.buses[0].boards[0].slaveId = -1;
        CHECK(psb::svc::validateTopologyForService(topo) == "slave ID must be 0-247");

        topo.buses[0].boards[0].slaveId = 248;
        CHECK(psb::svc::validateTopologyForService(topo) == "slave ID must be 0-247");

        topo.buses[0].boards[0].slaveId = 5;
        topo.buses[0].boards.push_back({"hvb-2", 5, {}});
        CHECK(psb::svc::validateTopologyForService(topo) == "slave ID 5 already used on this bus");
    }

    SECTION("group names, board refs, channel indices, aliases, and cross-group channel uniqueness") {
        auto topo = makeBaseTopology();
        topo.groups.push_back({"", {}});
        CHECK(psb::svc::validateTopologyForService(topo) == "group name required");

        topo.groups[0].name = "g1";
        topo.groups.push_back({"g1", {}});
        CHECK(psb::svc::validateTopologyForService(topo) == "group name \"g1\" already in use");

        topo.groups.pop_back();
        topo.groups[0].channels.push_back({"", 0, "a"});
        CHECK(psb::svc::validateTopologyForService(topo) == "board required");

        topo.groups[0].channels[0].boardNickname = "unknown";
        CHECK(psb::svc::validateTopologyForService(topo) == "board \"unknown\" not found");

        topo.groups[0].channels[0].boardNickname = "hvb-1";
        topo.groups[0].channels[0].channelIndex = -1;
        CHECK(psb::svc::validateTopologyForService(topo) == "invalid channel index");

        topo.groups[0].channels[0].channelIndex = 0;
        topo.groups[0].channels.push_back({"hvb-1", 1, "a"});
        CHECK(psb::svc::validateTopologyForService(topo) == "alias \"a\" already in use in group g1");

        topo.groups[0].channels.pop_back();
        topo.groups.push_back({"g2", {{"hvb-1", 0, "b"}}});
        CHECK(psb::svc::validateTopologyForService(topo) == "hvb-1/CH0 already assigned to another group");
    }
}

TEST_CASE("service_topology - CRUD mutation helpers handle board and group operations",
          "[service_topology]") {
    psb::TopologyConfig topo;

    const auto add1 = psb::svc::mutateAddBoard(topo, "bus-a", "/dev/ttyA", 115200, 1, "hvb-1");
    REQUIRE(add1.ok());
    CHECK(add1.target == "hvb-1");

    const auto baudMismatch = psb::svc::mutateAddBoard(topo, "bus-a", "/dev/ttyA", 9600, 2, "hvb-2");
    CHECK_FALSE(baudMismatch.ok());
    CHECK(baudMismatch.error == "port already exists with a different baud rate");

    const auto add2 = psb::svc::mutateAddBoard(topo, "bus-a", "/dev/ttyA", 115200, 2, "hvb-2");
    REQUIRE(add2.ok());
    REQUIRE(topo.buses.size() == 1);
    REQUIRE(topo.buses[0].boards.size() == 2);

    REQUIRE(psb::svc::mutateAddGroup(topo, "beam").ok());
    const auto addCh = psb::svc::mutateAddGroupChannel(topo, "beam", "hvb-1", 0, "");
    REQUIRE(addCh.ok());
    CHECK(addCh.target == "beam/CH0");

    const auto renameCh = psb::svc::mutateRenameGroupChannel(topo, "beam", "CH0", "anode");
    REQUIRE(renameCh.ok());
    CHECK(renameCh.target == "beam/anode");
    CHECK(renameCh.eventKind == psb::svc::ServiceEventKind::GroupChannelRenamed);
    CHECK(renameCh.eventText == "beam/CH0 -> beam/anode");

    const auto renameBoard = psb::svc::mutateRenameBoard(topo, "hvb-1", "hvb-main");
    REQUIRE(renameBoard.ok());
    CHECK(renameBoard.target == "hvb-main");
    CHECK(renameBoard.eventKind == psb::svc::ServiceEventKind::BoardRenamed);
    CHECK(renameBoard.eventText == "hvb-1 -> hvb-main");
    CHECK(topo.groups[0].channels[0].boardNickname == "hvb-main");

    const auto renameGroup = psb::svc::mutateRenameGroup(topo, "beam", "hv-beam");
    REQUIRE(renameGroup.ok());
    CHECK(renameGroup.target == "hv-beam");
    CHECK(renameGroup.eventKind == psb::svc::ServiceEventKind::GroupRenamed);
    CHECK(renameGroup.eventText == "beam -> hv-beam");

    const auto removeBoard = psb::svc::mutateRemoveBoard(topo, "hvb-main");
    REQUIRE(removeBoard.ok());
    CHECK(topo.groups[0].channels.empty());

    REQUIRE(psb::svc::mutateAddGroupChannel(topo, "hv-beam", "hvb-2", 1, "aux").ok());
    REQUIRE(psb::svc::mutateRemoveGroupChannel(topo, "hv-beam", "aux").ok());
    CHECK(topo.groups[0].channels.empty());

    REQUIRE(psb::svc::mutateRemoveGroup(topo, "hv-beam").ok());
    CHECK(topo.groups.empty());
}

TEST_CASE("service_topology - createBoardRuntimes constructs runtimes for all boards",
          "[service_topology]") {
    auto topo = makeBaseTopology();
    topo.buses[0].boards.push_back({"hvb-2", 2, {}});
    topo.buses.push_back({"bus-b", "/dev/ttyTEST1", 57600, {{"lvb-1", 1, {}}}});

    const auto snap = psb::svc::makeTopologySnapshot(topo, 3);
    const auto runtimes = psb::svc::createBoardRuntimes(snap, 4);
    REQUIRE(runtimes.size() == 3);
    CHECK(runtimes[0]->boardId() == "hvb-1");
    CHECK(runtimes[1]->boardId() == "hvb-2");
    CHECK(runtimes[2]->boardId() == "lvb-1");
    CHECK(runtimes[0]->snapshot().state == psb::svc::BoardConnectionState::Offline);
}
