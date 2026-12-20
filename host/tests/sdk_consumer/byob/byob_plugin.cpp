// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "types.h"

#include <psb/psb.h>
#include <psb/transport/libmodbus_transport.h>

// Verify <psb/transport/libmodbus_transport.h> did not leak ON/OFF/TRUE/FALSE macros.
enum LocalState { OFF = 0, ON = 1, FALSE = 0, TRUE = 1 };

#include <memory>

extern "C" int psb_byob_plugin_smoke() {
    ConsumerLocalTypes local{};
    if (local.magic != 424242) {
        return 1;
    }
    if (static_cast<int>(LocalState::ON) != 1 || static_cast<int>(LocalState::OFF) != 0) {
        return 2;
    }

    modbus_t* ctx = modbus_new_rtu("/dev/null", 115200, 'N', 8, 1);
    if (!ctx) {
        return 3;
    }
    {
        psb::LibmodbusTransport tr(ctx, modbus_free);
        if (!tr.isConnected()) {
            return 4;
        }
        auto board = psb::PsbBoard::fromModbus(
            std::make_shared<psb::MemoryModbusTransport>(), 1);
        if (!board || board->slaveId() != 1) {
            return 5;
        }
    }
    return 0;
}
