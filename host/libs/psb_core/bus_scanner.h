#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "board_catalog.h"
#include "psb/transport/modbus_transport.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace psb {

struct DiscoveredBoard {
    int slaveId = 1;
    int variantId = 0;
    std::string variantName;
    int hwRevision = 0;
    std::string hwRevisionLabel;
    uint32_t fwVersion = 0;
    int supportedChannels = 0;
};

// Short per-candidate timeout for a scan sweep — a non-responding slave ID is
// the common case during an address sweep and must fail fast so scanning 1..32
// completes in seconds rather than minutes.
inline constexpr int kScanProbeTimeoutMs = 200;

// Sweeps [startId, endId] (inclusive) on an already-connected IModbusTransport —
// never opens or closes the underlying serial port. When `busMutex` is
// non-null, each individual slave probe acquires `*busMutex` only for that
// candidate address so live 1 Hz polling on active boards sharing the bus can
// interleave smoothly between probes without a multi-second stall.
inline std::vector<DiscoveredBoard> scanBus(std::shared_ptr<IModbusTransport> bus,
                                            int startId,
                                            int endId,
                                            const std::function<void(int)>& onProgress = {},
                                            std::mutex* busMutex = nullptr,
                                            const std::atomic<bool>* cancelFlag = nullptr) {
    std::vector<DiscoveredBoard> found;
    if (!bus) {
        return found;
    }
    for (int id = startId; id <= endId; ++id) {
        if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_acquire)) {
            break;
        }
        if (onProgress) {
            onProgress(id);
        }
        SystemInfo info;
        {
            std::unique_lock<std::mutex> lock;
            if (busMutex != nullptr) {
                lock = std::unique_lock<std::mutex>(*busMutex);
            }
            if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_acquire)) {
                break;
            }
            PsbBoardSession probe(bus, id);
            if (!probe.verifyProtocol(kScanProbeTimeoutMs)) {
                continue;
            }
            info = probe.readSystemInfo();
        }
        DiscoveredBoard entry;
        entry.slaveId = id;
        entry.variantId = info.variantId;
        entry.variantName = catalog::variantName(info.variantId);
        entry.hwRevision = info.boardHwRevision;
        entry.hwRevisionLabel = catalog::hwRevisionLabel(info.boardHwRevision);
        entry.fwVersion = info.fwVersion;
        entry.supportedChannels = info.supportedChannels;
        found.push_back(std::move(entry));
    }
    return found;
}

} // namespace psb
