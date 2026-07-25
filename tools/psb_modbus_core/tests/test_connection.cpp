#include "psb_modbus_client.h"
#include "psb_serial_bus.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Connection — scanPorts returns discoverable serial ports", "[connection]") {
    auto ports = psb::PsbModbusClient::scanPorts();
    for (const auto& p : ports) {
        INFO("Port: " << p);
        CHECK(psb::PsbSerialBus::isDiscoverablePort(p));
    }
}

TEST_CASE("Connection — attach/detach test arrays", "[connection]") {
    psb::PsbModbusClient client;
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};

    client.attachTestArrays(inputRegs, holdingRegs, 280);
    REQUIRE(client.isConnected());

    client.detachTestArrays();
    REQUIRE_FALSE(client.isConnected());
}
