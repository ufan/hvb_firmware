#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "types.h"

namespace psb::test {

// Full Modbus RTU server emulating HVB board register map (hvb_regs.h)
class VirtualBoard {
public:
    VirtualBoard();
    ~VirtualBoard();

    bool start(const std::string& port, int slaveId = 1);
    void stop();
    bool isRunning() const;

    // Register access helpers for tests
    uint16_t readInputReg(uint16_t addr);
    uint16_t readHoldingReg(uint16_t addr);
    void writeHoldingReg(uint16_t addr, uint16_t value);

    // Pre-populate for specific test scenarios
    void setVariantDefaults();
    void setChannelEnabled(int ch, bool enabled);
    void enableExtEnvSensor(int16_t tempRaw = 234,
                            uint16_t humidityRaw = 452,
                            uint16_t pressureRaw = 10132,
                            uint16_t status = EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID,
                            uint16_t pollIntervalSec = 5);
    void disableExtEnvSensor();
    void setExtEnvValues(int16_t tempRaw, uint16_t humidityRaw, uint16_t pressureRaw, uint16_t status);
    bool simulateWriteHolding(uint16_t offset, uint16_t value);

    friend class BoardDevice;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
};

} // namespace psb::test
