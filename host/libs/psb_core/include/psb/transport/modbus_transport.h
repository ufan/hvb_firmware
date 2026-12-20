// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace psb {

// Minimal wire seam for Modbus RTU / TCP / custom bus transports.
// Implementations do not need to be thread-safe; wrap shared buses in
// LockingModbusTransport or synchronize externally.
class IModbusTransport {
public:
    virtual ~IModbusTransport() = default;

    virtual bool isConnected() const = 0;
    virtual std::string lastError() const = 0;

    virtual bool readInputRegs(int slaveId, uint16_t addr, uint16_t count,
                               uint16_t* out, int timeoutOverrideMs = -1) = 0;
    virtual bool readHoldingRegs(int slaveId, uint16_t addr, uint16_t count,
                                 uint16_t* out, int timeoutOverrideMs = -1) = 0;
    virtual bool writeRegs(int slaveId, uint16_t addr, uint16_t count,
                           const uint16_t* values, int timeoutOverrideMs = -1) = 0;

    virtual std::string endpointDescription() const { return {}; }

    // Optional test-array hook used by PsbBoardSession::attachTestArrays().
    // Returns true if the transport accepted the injected backing arrays.
    virtual bool attachTestArrays(int /*slaveId*/,
                                  uint16_t* /*inputRegs*/,
                                  uint16_t* /*holdingRegs*/,
                                  int /*maxAddr*/) {
        return false;
    }
    virtual void detachTestArrays(int /*slaveId*/) {}
};

// Zero-subclass universal adapter for bridging any Modbus stack (QtSerialBus,
// Boost.Asio, liblightmodbus, Rust/C FFI, custom UART framing) in ~8 lines.
class CallbackModbusTransport final : public IModbusTransport {
public:
    using ReadFn = std::function<bool(int slaveId, uint16_t addr, uint16_t count,
                                      uint16_t* out, int timeoutOverrideMs,
                                      std::string& errorOut)>;
    using WriteFn = std::function<bool(int slaveId, uint16_t addr, uint16_t count,
                                       const uint16_t* values, int timeoutOverrideMs,
                                       std::string& errorOut)>;
    using ConnectedFn = std::function<bool()>;

    CallbackModbusTransport(ReadFn readInput,
                            ReadFn readHolding,
                            WriteFn writeRegs,
                            ConnectedFn isConnected = {},
                            std::string endpoint = "callback")
        : m_readInput(std::move(readInput)),
          m_readHolding(std::move(readHolding)),
          m_writeRegs(std::move(writeRegs)),
          m_isConnected(std::move(isConnected)),
          m_endpoint(std::move(endpoint)) {}

    bool isConnected() const override {
        return m_isConnected ? m_isConnected() : true;
    }

    std::string lastError() const override { return m_lastError; }

    std::string endpointDescription() const override { return m_endpoint; }

    bool readInputRegs(int slaveId, uint16_t addr, uint16_t count,
                       uint16_t* out, int timeoutOverrideMs = -1) override {
        if (!m_readInput) {
            m_lastError = "readInput callback not configured";
            return false;
        }
        std::string err;
        const bool ok = m_readInput(slaveId, addr, count, out, timeoutOverrideMs, err);
        m_lastError = ok ? std::string{} : (err.empty() ? "readInput callback failed" : std::move(err));
        return ok;
    }

    bool readHoldingRegs(int slaveId, uint16_t addr, uint16_t count,
                         uint16_t* out, int timeoutOverrideMs = -1) override {
        if (!m_readHolding) {
            m_lastError = "readHolding callback not configured";
            return false;
        }
        std::string err;
        const bool ok = m_readHolding(slaveId, addr, count, out, timeoutOverrideMs, err);
        m_lastError = ok ? std::string{} : (err.empty() ? "readHolding callback failed" : std::move(err));
        return ok;
    }

    bool writeRegs(int slaveId, uint16_t addr, uint16_t count,
                   const uint16_t* values, int timeoutOverrideMs = -1) override {
        if (!m_writeRegs) {
            m_lastError = "writeRegs callback not configured";
            return false;
        }
        std::string err;
        const bool ok = m_writeRegs(slaveId, addr, count, values, timeoutOverrideMs, err);
        m_lastError = ok ? std::string{} : (err.empty() ? "writeRegs callback failed" : std::move(err));
        return ok;
    }

private:
    ReadFn m_readInput;
    ReadFn m_readHolding;
    WriteFn m_writeRegs;
    ConnectedFn m_isConnected;
    std::string m_endpoint;
    std::string m_lastError;
};

// Thread-safe mutex wrapper for sharing any IModbusTransport across threads.
class LockingModbusTransport final : public IModbusTransport {
public:
    LockingModbusTransport(std::shared_ptr<IModbusTransport> inner,
                           std::shared_ptr<std::mutex> mutex = nullptr)
        : m_inner(std::move(inner)),
          m_mutex(mutex ? std::move(mutex) : std::make_shared<std::mutex>()) {}

    bool isConnected() const override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner && m_inner->isConnected();
    }

    std::string lastError() const override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner ? m_inner->lastError() : "null transport";
    }

    std::string endpointDescription() const override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner ? m_inner->endpointDescription() : std::string{};
    }

    bool readInputRegs(int slaveId, uint16_t addr, uint16_t count,
                       uint16_t* out, int timeoutOverrideMs = -1) override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner && m_inner->readInputRegs(slaveId, addr, count, out, timeoutOverrideMs);
    }

    bool readHoldingRegs(int slaveId, uint16_t addr, uint16_t count,
                         uint16_t* out, int timeoutOverrideMs = -1) override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner && m_inner->readHoldingRegs(slaveId, addr, count, out, timeoutOverrideMs);
    }

    bool writeRegs(int slaveId, uint16_t addr, uint16_t count,
                   const uint16_t* values, int timeoutOverrideMs = -1) override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner && m_inner->writeRegs(slaveId, addr, count, values, timeoutOverrideMs);
    }

    bool attachTestArrays(int slaveId, uint16_t* inputRegs,
                          uint16_t* holdingRegs, int maxAddr) override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        return m_inner && m_inner->attachTestArrays(slaveId, inputRegs, holdingRegs, maxAddr);
    }

    void detachTestArrays(int slaveId) override {
        std::lock_guard<std::mutex> lock(*m_mutex);
        if (m_inner) {
            m_inner->detachTestArrays(slaveId);
        }
    }

    std::shared_ptr<IModbusTransport> inner() const { return m_inner; }
    std::shared_ptr<std::mutex> mutex() const { return m_mutex; }

private:
    std::shared_ptr<IModbusTransport> m_inner;
    std::shared_ptr<std::mutex> m_mutex;
};

// Pure in-memory multi-slave register store for deterministic unit testing.
class MemoryModbusTransport final : public IModbusTransport {
public:
    MemoryModbusTransport() = default;

    void setConnected(bool connected) { m_connected = connected; }

    void addSlave(int slaveId, size_t regCount = 1200) {
        SlaveRegs& s = m_slaves[slaveId];
        s.inputRegs.assign(regCount, 0);
        s.holdingRegs.assign(regCount, 0);
    }

    void removeSlave(int slaveId) {
        m_slaves.erase(slaveId);
    }

    bool hasSlave(int slaveId) const {
        return m_slaves.find(slaveId) != m_slaves.end();
    }

    void setInputReg(int slaveId, uint16_t addr, uint16_t val) {
        auto& s = ensureSlave(slaveId, addr + 1u);
        s.inputRegs[addr] = val;
    }

    uint16_t getInputReg(int slaveId, uint16_t addr) const {
        auto it = m_slaves.find(slaveId);
        if (it == m_slaves.end() || addr >= it->second.inputRegs.size()) {
            return 0;
        }
        return it->second.inputRegs[addr];
    }

    void setHoldingReg(int slaveId, uint16_t addr, uint16_t val) {
        auto& s = ensureSlave(slaveId, addr + 1u);
        s.holdingRegs[addr] = val;
    }

    uint16_t getHoldingReg(int slaveId, uint16_t addr) const {
        auto it = m_slaves.find(slaveId);
        if (it == m_slaves.end() || addr >= it->second.holdingRegs.size()) {
            return 0;
        }
        return it->second.holdingRegs[addr];
    }

    void setInputReg32(int slaveId, uint16_t addr, uint32_t val) {
        auto& s = ensureSlave(slaveId, addr + 2u);
        s.inputRegs[addr] = static_cast<uint16_t>((val >> 16) & 0xFFFFu);
        s.inputRegs[addr + 1] = static_cast<uint16_t>(val & 0xFFFFu);
    }

    void setInputReg32Signed(int slaveId, uint16_t addr, int32_t val) {
        setInputReg32(slaveId, addr, static_cast<uint32_t>(val));
    }

    void setHoldingReg32(int slaveId, uint16_t addr, uint32_t val) {
        auto& s = ensureSlave(slaveId, addr + 2u);
        s.holdingRegs[addr] = static_cast<uint16_t>((val >> 16) & 0xFFFFu);
        s.holdingRegs[addr + 1] = static_cast<uint16_t>(val & 0xFFFFu);
    }

    void setHoldingReg32Signed(int slaveId, uint16_t addr, int32_t val) {
        setHoldingReg32(slaveId, addr, static_cast<uint32_t>(val));
    }

    uint32_t getHoldingReg32(int slaveId, uint16_t addr) const {
        auto it = m_slaves.find(slaveId);
        if (it == m_slaves.end() || static_cast<size_t>(addr) + 1u >= it->second.holdingRegs.size()) {
            return 0;
        }
        return (static_cast<uint32_t>(it->second.holdingRegs[addr]) << 16) |
               static_cast<uint32_t>(it->second.holdingRegs[addr + 1]);
    }

    int32_t getHoldingReg32Signed(int slaveId, uint16_t addr) const {
        return static_cast<int32_t>(getHoldingReg32(slaveId, addr));
    }

    bool isConnected() const override {
        return m_connected || !m_rawArrays.empty();
    }

    std::string lastError() const override { return m_lastError; }

    std::string endpointDescription() const override { return "memory"; }

    bool attachTestArrays(int slaveId, uint16_t* inputRegs,
                          uint16_t* holdingRegs, int maxAddr) override {
        m_rawArrays[slaveId] = RawArray{inputRegs, holdingRegs, maxAddr};
        return true;
    }

    void detachTestArrays(int slaveId) override {
        m_rawArrays.erase(slaveId);
    }

    bool readInputRegs(int slaveId, uint16_t addr, uint16_t count,
                       uint16_t* out, int /*timeoutOverrideMs*/ = -1) override {
        return readInternal(false, slaveId, addr, count, out);
    }

    bool readHoldingRegs(int slaveId, uint16_t addr, uint16_t count,
                         uint16_t* out, int /*timeoutOverrideMs*/ = -1) override {
        return readInternal(true, slaveId, addr, count, out);
    }

    bool writeRegs(int slaveId, uint16_t addr, uint16_t count,
                   const uint16_t* values, int /*timeoutOverrideMs*/ = -1) override {
        if (count == 0) {
            return true;
        }
        if (!values) {
            m_lastError = "memory: null write buffer";
            return false;
        }
        auto rawIt = m_rawArrays.find(slaveId);
        if (rawIt != m_rawArrays.end()) {
            const auto& r = rawIt->second;
            if (!r.holdingRegs || static_cast<size_t>(addr) + count > static_cast<size_t>(r.maxAddr)) {
                m_lastError = "memory: address out of range";
                return false;
            }
            std::memcpy(r.holdingRegs + addr, values, count * sizeof(uint16_t));
            return true;
        }
        if (!m_connected) {
            m_lastError = "memory: not connected";
            return false;
        }
        auto it = m_slaves.find(slaveId);
        if (it == m_slaves.end()) {
            m_lastError = "memory: slave not responding";
            return false;
        }
        if (static_cast<size_t>(addr) + count > it->second.holdingRegs.size()) {
            m_lastError = "memory: holding write out of range";
            return false;
        }
        std::copy_n(values, count, it->second.holdingRegs.begin() + addr);
        return true;
    }

private:
    struct SlaveRegs {
        std::vector<uint16_t> inputRegs;
        std::vector<uint16_t> holdingRegs;
    };
    struct RawArray {
        uint16_t* inputRegs = nullptr;
        uint16_t* holdingRegs = nullptr;
        int maxAddr = 0;
    };

    SlaveRegs& ensureSlave(int slaveId, size_t minSize) {
        auto& s = m_slaves[slaveId];
        if (s.inputRegs.size() < std::max<size_t>(minSize, 1200)) {
            s.inputRegs.resize(std::max<size_t>(minSize, 1200), 0);
        }
        if (s.holdingRegs.size() < std::max<size_t>(minSize, 1200)) {
            s.holdingRegs.resize(std::max<size_t>(minSize, 1200), 0);
        }
        return s;
    }

    bool readInternal(bool holding, int slaveId, uint16_t addr, uint16_t count, uint16_t* out) {
        if (count == 0) {
            return true;
        }
        if (!out) {
            m_lastError = "memory: null read buffer";
            return false;
        }
        auto rawIt = m_rawArrays.find(slaveId);
        if (rawIt != m_rawArrays.end()) {
            const auto& r = rawIt->second;
            const uint16_t* src = holding ? r.holdingRegs : r.inputRegs;
            if (!src || static_cast<size_t>(addr) + count > static_cast<size_t>(r.maxAddr)) {
                m_lastError = "memory: address out of range";
                return false;
            }
            std::memcpy(out, src + addr, count * sizeof(uint16_t));
            return true;
        }
        if (!m_connected) {
            m_lastError = "memory: not connected";
            return false;
        }
        auto it = m_slaves.find(slaveId);
        if (it == m_slaves.end()) {
            m_lastError = "memory: slave not responding";
            return false;
        }
        const auto& src = holding ? it->second.holdingRegs : it->second.inputRegs;
        if (static_cast<size_t>(addr) + count > src.size()) {
            m_lastError = "memory: read out of range";
            return false;
        }
        std::copy_n(src.begin() + addr, count, out);
        return true;
    }

    bool m_connected = true;
    std::string m_lastError;
    std::map<int, SlaveRegs> m_slaves;
    std::map<int, RawArray> m_rawArrays;
};

} // namespace psb
