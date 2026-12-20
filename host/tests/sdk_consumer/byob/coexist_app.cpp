// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <psb/psb_serial_bus.h>
#include <psb/psb.h>

#include <cstdint>
#include <iostream>
#include <memory>

extern "C" int psb_byob_plugin_smoke();

int main() {
    const int pluginRc = psb_byob_plugin_smoke();
    if (pluginRc != 0) {
        std::cerr << "psb_byob_plugin_smoke failed: " << pluginRc << "\n";
        return pluginRc;
    }

    // Exercise Psb::Core's PsbSerialBus (backed by libpsb_bundled_modbuslib.a)
    // in the exact same process as system/mock -lmodbus.
    auto bus = std::make_shared<psb::PsbSerialBus>();
    uint16_t inRegs[64] = {};
    uint16_t holdRegs[64] = {};
    inRegs[0] = 4;
    inRegs[1] = 0;
    if (!bus->attachTestArrays(1, inRegs, holdRegs, 64)) {
        std::cerr << "PsbSerialBus::attachTestArrays returned false\n";
        return 10;
    }
    uint16_t probe[2] = {};
    if (!bus->readInputRegs(1, 0, 2, probe) || probe[0] != 4 || probe[1] != 0) {
        std::cerr << "PsbSerialBus::readInputRegs mismatch\n";
        return 11;
    }
    bus->detachTestArrays(1);
    return 0;
}
