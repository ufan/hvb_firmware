#include "bus_scanner.h"
#include "psb_serial_bus.h"
#include "register_map.h"

#include <catch2/catch_test_macros.hpp>

#include <mutex>

#if !defined(_WIN32)
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#endif

TEST_CASE("PsbSerialBus — discoverable Linux serial ports include USB, ACM, and onboard ttyS", "[serial_bus]") {
    CHECK(psb::PsbSerialBus::isDiscoverablePort("/dev/ttyUSB0"));
    CHECK(psb::PsbSerialBus::isDiscoverablePort("/dev/ttyACM0"));
    CHECK(psb::PsbSerialBus::isDiscoverablePort("/dev/ttyS4"));

    CHECK_FALSE(psb::PsbSerialBus::isDiscoverablePort("/dev/tty"));
    CHECK_FALSE(psb::PsbSerialBus::isDiscoverablePort("/dev/ttyFIQ0"));
    CHECK_FALSE(psb::PsbSerialBus::isDiscoverablePort("/dev/pts/0"));
}

TEST_CASE("PsbSerialBus — scanPorts returns discoverable serial ports", "[serial_bus]") {
    auto ports = psb::PsbSerialBus::scanPorts();
    for (const auto& p : ports) {
        INFO("Port: " << p);
        CHECK(psb::PsbSerialBus::isDiscoverablePort(p));
    }
}

#if !defined(_WIN32)
TEST_CASE("PsbSerialBus — one active owner per physical serial port", "[serial_bus]") {
    const int masterFd = ::posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(masterFd >= 0);
    REQUIRE(::grantpt(masterFd) == 0);
    REQUIRE(::unlockpt(masterFd) == 0);
    const char* slaveName = ::ptsname(masterFd);
    REQUIRE(slaveName != nullptr);
    const std::string port = slaveName;

    psb::PsbSerialBus first;
    REQUIRE(first.connect(port, 115200, 50));

    psb::PsbSerialBus second;
    CHECK_FALSE(second.connect(port, 115200, 50));
    CHECK(second.lastError().find("already owned") != std::string::npos);

    first.disconnect();
    CHECK(second.connect(port, 115200, 50));
    second.disconnect();
    ::close(masterFd);
}
#endif

TEST_CASE("PsbSerialBus — read fails when not connected and no test arrays", "[serial_bus]") {
    psb::PsbSerialBus bus;
    uint16_t out[2] = {};
    CHECK_FALSE(bus.readInputRegs(1, 0, 2, out));
    CHECK(bus.lastError() == "not connected");
    CHECK_FALSE(bus.isConnected());
}

TEST_CASE("PsbSerialBus — two slave IDs on one bus read/write independently, no cross-contamination", "[serial_bus]") {
    psb::PsbSerialBus bus;
    uint16_t inputA[8] = {}, holdingA[8] = {};
    uint16_t inputB[8] = {}, holdingB[8] = {};
    inputA[0] = 111;
    inputB[0] = 222;

    bus.attachTestArrays(1, inputA, holdingA, 8);
    bus.attachTestArrays(2, inputB, holdingB, 8);
    REQUIRE(bus.isConnected());

    uint16_t outA = 0, outB = 0;
    REQUIRE(bus.readInputRegs(1, 0, 1, &outA));
    REQUIRE(bus.readInputRegs(2, 0, 1, &outB));
    CHECK(outA == 111);
    CHECK(outB == 222);

    uint16_t writeVal = 42;
    REQUIRE(bus.writeRegs(1, 0, 1, &writeVal));
    CHECK(holdingA[0] == 42);
    CHECK(holdingB[0] == 0);  // slave 2's holding regs untouched by slave 1's write

    bus.detachTestArrays(1);
    uint16_t outAfterDetach = 0;
    CHECK_FALSE(bus.readInputRegs(1, 0, 1, &outAfterDetach));  // no port connected, no test arrays for slave 1 anymore
    REQUIRE(bus.readInputRegs(2, 0, 1, &outB));  // slave 2 still works
}

TEST_CASE("PsbSerialBus — out-of-range test address fails clearly", "[serial_bus]") {
    psb::PsbSerialBus bus;
    uint16_t inputRegs[8] = {}, holdingRegs[8] = {};
    bus.attachTestArrays(1, inputRegs, holdingRegs, 8);

    uint16_t out[1] = {};
    REQUIRE_FALSE(bus.readInputRegs(1, 100, 1, out));
    CHECK(bus.lastError().find("out of range") != std::string::npos);
}

TEST_CASE("psb::scanBus — discovers responder slave IDs #1 and #4 across 1..6 with metadata and per-probe mutex",
          "[serial_bus][bus_scanner]") {
    auto bus = std::make_shared<psb::PsbSerialBus>();

    uint16_t input1[280] = {}, holding1[280] = {};
    input1[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input1[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input1[SYS_VARIANT_ID] = 1; // jw_hvb
    input1[SYS_SUPPORTED_CHANNELS] = 2;
    input1[SYS_FW_VERSION_HI] = 0x0102;
    input1[SYS_FW_VERSION_LO] = 0x0003;
    input1[SYS_BOARD_HW_REVISION] = 1; // rev B
    bus->attachTestArrays(1, input1, holding1, 280);

    uint16_t input4[280] = {}, holding4[280] = {};
    input4[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input4[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input4[SYS_VARIANT_ID] = 2; // jw_lvb
    input4[SYS_SUPPORTED_CHANNELS] = 4;
    input4[SYS_FW_VERSION_HI] = 0x0200;
    input4[SYS_FW_VERSION_LO] = 0x0001;
    input4[SYS_BOARD_HW_REVISION] = 0; // rev A
    bus->attachTestArrays(4, input4, holding4, 280);

    std::mutex busMutex;
    std::vector<int> progressIds;
    const auto found = psb::scanBus(
        bus,
        1,
        6,
        [&](int candidateId) {
            // Verify busMutex is NOT held during the progress callback (try_lock succeeds).
            CHECK(busMutex.try_lock());
            busMutex.unlock();
            progressIds.push_back(candidateId);
        },
        &busMutex);

    CHECK(progressIds == std::vector<int>{1, 2, 3, 4, 5, 6});
    REQUIRE(found.size() == 2);

    CHECK(found[0].slaveId == 1);
    CHECK(found[0].variantId == 1);
    CHECK(found[0].variantName == "jw_hvb");
    CHECK(found[0].hwRevision == 1);
    CHECK(found[0].hwRevisionLabel == "rev B");
    CHECK(found[0].fwVersion == 0x01020003u);
    CHECK(found[0].supportedChannels == 2);

    CHECK(found[1].slaveId == 4);
    CHECK(found[1].variantId == 2);
    CHECK(found[1].variantName == "jw_lvb");
    CHECK(found[1].hwRevision == 0);
    CHECK(found[1].hwRevisionLabel == "rev A");
    CHECK(found[1].fwVersion == 0x02000001u);
    CHECK(found[1].supportedChannels == 4);
}
