#include "psb_serial_bus.h"

#include <catch2/catch_test_macros.hpp>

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
