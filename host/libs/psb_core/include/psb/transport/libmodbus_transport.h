// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Strictly optional, header-only adapter for stephane/libmodbus (modbus_t*).
// Not included by <psb/psb.h> so consumers who do not use libmodbus never
// require libmodbus headers or libraries.

#include "psb/transport/modbus_transport.h"

#include <cerrno>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#if !defined(PSB_NO_AUTO_MODBUS_INCLUDE) && !defined(MODBUS_H)
// libmodbus <modbus/modbus.h> unconditionally defines FALSE, TRUE, OFF, ON.
// Save and restore any caller definitions so downstream C++ enums remain clean.
#  if defined(FALSE)
#    define PSB_RESTORE_MACRO_FALSE_ 1
#    pragma push_macro("FALSE")
#  endif
#  if defined(TRUE)
#    define PSB_RESTORE_MACRO_TRUE_ 1
#    pragma push_macro("TRUE")
#  endif
#  if defined(OFF)
#    define PSB_RESTORE_MACRO_OFF_ 1
#    pragma push_macro("OFF")
#  endif
#  if defined(ON)
#    define PSB_RESTORE_MACRO_ON_ 1
#    pragma push_macro("ON")
#  endif

#  if defined(__has_include)
#    if __has_include(<modbus/modbus.h>)
#      include <modbus/modbus.h>
#    elif __has_include(<modbus.h>)
#      include <modbus.h>
#    else
#      error "libmodbus header (<modbus/modbus.h> or <modbus.h>) not found"
#    endif
#  else
#    include <modbus/modbus.h>
#  endif

#  if defined(PSB_RESTORE_MACRO_ON_)
#    pragma pop_macro("ON")
#    undef PSB_RESTORE_MACRO_ON_
#  else
#    undef ON
#  endif
#  if defined(PSB_RESTORE_MACRO_OFF_)
#    pragma pop_macro("OFF")
#    undef PSB_RESTORE_MACRO_OFF_
#  else
#    undef OFF
#  endif
#  if defined(PSB_RESTORE_MACRO_TRUE_)
#    pragma pop_macro("TRUE")
#    undef PSB_RESTORE_MACRO_TRUE_
#  else
#    undef TRUE
#  endif
#  if defined(PSB_RESTORE_MACRO_FALSE_)
#    pragma pop_macro("FALSE")
#    undef PSB_RESTORE_MACRO_FALSE_
#  else
#    undef FALSE
#  endif
#endif

#if defined(PSB_LIBMODBUS_V31_TIMEOUT)
#  define PSB_LM_HAS_V31_TIMEOUT_ 1
#elif defined(LIBMODBUS_VERSION_CHECK)
#  if LIBMODBUS_VERSION_CHECK(3, 1, 0)
#    define PSB_LM_HAS_V31_TIMEOUT_ 1
#  else
#    define PSB_LM_HAS_V31_TIMEOUT_ 0
#  endif
#else
#  define PSB_LM_HAS_V31_TIMEOUT_ 0
#endif

#if defined(PSB_LIBMODBUS_HAS_GET_SLAVE)
#  define PSB_LM_HAS_GET_SLAVE_ 1
#elif defined(LIBMODBUS_VERSION_CHECK)
#  if LIBMODBUS_VERSION_CHECK(3, 1, 4)
#    define PSB_LM_HAS_GET_SLAVE_ 1
#  else
#    define PSB_LM_HAS_GET_SLAVE_ 0
#  endif
#else
#  define PSB_LM_HAS_GET_SLAVE_ 0
#endif

#if !PSB_LM_HAS_V31_TIMEOUT_
#  if !defined(_WIN32)
#    include <sys/time.h>
#  else
#    include <winsock2.h>
#  endif
#endif

namespace psb {

// Wraps a stephane/libmodbus modbus_t* context (non-owning by default so a
// shared RS-485 context can multiplex PSB boards and non-PSB sensors).
// Every transaction restores both the caller's previous slave ID (when
// modbus_get_slave is available, >= 3.1.4) and response timeout (when
// timeoutOverrideMs > 0) via RAII, even on I/O errors.
class LibmodbusTransport final : public IModbusTransport {
public:
    using Deleter = std::function<void(modbus_t*)>;

    explicit LibmodbusTransport(modbus_t* ctx,
                                 std::shared_ptr<std::mutex> busMutex = nullptr,
                                 std::string endpoint = "libmodbus")
        : m_ctx(ctx),
          m_mutex(std::move(busMutex)),
          m_endpoint(std::move(endpoint)) {}

    LibmodbusTransport(modbus_t* ctx,
                       Deleter deleter,
                       std::shared_ptr<std::mutex> busMutex = nullptr,
                       std::string endpoint = "libmodbus")
        : m_ctx(ctx),
          m_deleter(std::move(deleter)),
          m_mutex(std::move(busMutex)),
          m_endpoint(std::move(endpoint)) {}

    ~LibmodbusTransport() override {
        if (m_ctx && m_deleter) {
            m_deleter(m_ctx);
        }
        m_ctx = nullptr;
    }

    LibmodbusTransport(const LibmodbusTransport&) = delete;
    LibmodbusTransport& operator=(const LibmodbusTransport&) = delete;

    bool isConnected() const override {
        return m_ctx != nullptr;
    }

    std::string lastError() const override {
        if (m_mutex) {
            std::lock_guard<std::mutex> lock(*m_mutex);
            return m_lastError;
        }
        return m_lastError;
    }

    std::string endpointDescription() const override {
        return m_endpoint;
    }

    bool readInputRegs(int slaveId, uint16_t addr, uint16_t count,
                       uint16_t* out, int timeoutOverrideMs = -1) override {
        return readInternal(false, slaveId, addr, count, out, timeoutOverrideMs);
    }

    bool readHoldingRegs(int slaveId, uint16_t addr, uint16_t count,
                         uint16_t* out, int timeoutOverrideMs = -1) override {
        return readInternal(true, slaveId, addr, count, out, timeoutOverrideMs);
    }

    bool writeRegs(int slaveId, uint16_t addr, uint16_t count,
                   const uint16_t* values, int timeoutOverrideMs = -1) override {
        if (count == 0) {
            return true;
        }
        if (!values) {
            setError("libmodbus: null write buffer");
            return false;
        }
        if (!m_ctx) {
            setError("libmodbus: null context");
            return false;
        }

        std::unique_lock<std::mutex> lock;
        if (m_mutex) {
            lock = std::unique_lock<std::mutex>(*m_mutex);
        }
        ScopedTransactionState guard(m_ctx, slaveId, timeoutOverrideMs);
        if (!guard.ok()) {
            m_lastError = guard.error();
            return false;
        }

        if (count == 1) {
            if (modbus_write_register(m_ctx, static_cast<int>(addr), values[0]) < 0) {
                captureErrno();
                return false;
            }
            m_lastError.clear();
            return true;
        }

        constexpr uint16_t kMaxFc16Regs = 123;
        uint16_t offset = 0;
        while (offset < count) {
            const uint16_t remaining = static_cast<uint16_t>(count - offset);
            const uint16_t chunk = remaining > kMaxFc16Regs ? kMaxFc16Regs : remaining;
            if (modbus_write_registers(m_ctx,
                                       static_cast<int>(addr + offset),
                                       static_cast<int>(chunk),
                                       values + offset) < 0) {
                captureErrno();
                return false;
            }
            offset = static_cast<uint16_t>(offset + chunk);
        }
        m_lastError.clear();
        return true;
    }

    modbus_t* rawContext() const noexcept { return m_ctx; }

private:
    class ScopedTransactionState {
    public:
        ScopedTransactionState(modbus_t* ctx, int slaveId, int timeoutOverrideMs)
            : m_ctx(ctx) {
#if PSB_LM_HAS_GET_SLAVE_
            m_prevSlave = modbus_get_slave(m_ctx);
#endif
            if (modbus_set_slave(m_ctx, slaveId) < 0) {
                m_error = std::string("modbus_set_slave failed: ") + modbus_strerror(errno);
                m_ok = false;
                return;
            }
            m_slaveChanged = true;
            m_targetSlave = slaveId;

            if (timeoutOverrideMs > 0) {
                uint32_t sec = static_cast<uint32_t>(timeoutOverrideMs / 1000);
                uint32_t usec = static_cast<uint32_t>((timeoutOverrideMs % 1000) * 1000);
                if (sec == 0 && usec == 0) {
                    usec = 1000;
                }
#if PSB_LM_HAS_V31_TIMEOUT_
                if (modbus_get_response_timeout(m_ctx, &m_savedSec, &m_savedUsec) == 0) {
                    if (modbus_set_response_timeout(m_ctx, sec, usec) == 0) {
                        m_timeoutChanged = true;
                    }
                }
#else
                modbus_get_response_timeout(m_ctx, &m_savedTv);
                struct timeval tv{};
                tv.tv_sec = static_cast<decltype(tv.tv_sec)>(sec);
                tv.tv_usec = static_cast<decltype(tv.tv_usec)>(usec);
                modbus_set_response_timeout(m_ctx, &tv);
                m_timeoutChanged = true;
#endif
            }
        }

        ~ScopedTransactionState() {
            if (m_timeoutChanged) {
#if PSB_LM_HAS_V31_TIMEOUT_
                (void)modbus_set_response_timeout(m_ctx, m_savedSec, m_savedUsec);
#else
                modbus_set_response_timeout(m_ctx, &m_savedTv);
#endif
            }
#if PSB_LM_HAS_GET_SLAVE_
            if (m_slaveChanged && m_prevSlave >= 0 && m_prevSlave != m_targetSlave) {
                (void)modbus_set_slave(m_ctx, m_prevSlave);
            }
#endif
        }

        ScopedTransactionState(const ScopedTransactionState&) = delete;
        ScopedTransactionState& operator=(const ScopedTransactionState&) = delete;

        bool ok() const noexcept { return m_ok; }
        const std::string& error() const noexcept { return m_error; }

    private:
        modbus_t* m_ctx = nullptr;
        bool m_ok = true;
        std::string m_error;
        bool m_slaveChanged = false;
        int m_prevSlave = -1;
        int m_targetSlave = -1;
        bool m_timeoutChanged = false;
#if PSB_LM_HAS_V31_TIMEOUT_
        uint32_t m_savedSec = 0;
        uint32_t m_savedUsec = 0;
#else
        struct timeval m_savedTv{};
#endif
    };

    bool readInternal(bool holding, int slaveId, uint16_t addr, uint16_t count,
                      uint16_t* out, int timeoutOverrideMs) {
        if (count == 0) {
            return true;
        }
        if (!out) {
            setError("libmodbus: null read buffer");
            return false;
        }
        if (!m_ctx) {
            setError("libmodbus: null context");
            return false;
        }

        std::unique_lock<std::mutex> lock;
        if (m_mutex) {
            lock = std::unique_lock<std::mutex>(*m_mutex);
        }
        ScopedTransactionState guard(m_ctx, slaveId, timeoutOverrideMs);
        if (!guard.ok()) {
            m_lastError = guard.error();
            return false;
        }

        constexpr uint16_t kMaxReadRegs = 125;
        uint16_t offset = 0;
        while (offset < count) {
            const uint16_t remaining = static_cast<uint16_t>(count - offset);
            const uint16_t chunk = remaining > kMaxReadRegs ? kMaxReadRegs : remaining;
            const int rc = holding
                ? modbus_read_registers(m_ctx,
                                        static_cast<int>(addr + offset),
                                        static_cast<int>(chunk),
                                        out + offset)
                : modbus_read_input_registers(m_ctx,
                                              static_cast<int>(addr + offset),
                                              static_cast<int>(chunk),
                                              out + offset);
            if (rc < 0) {
                captureErrno();
                return false;
            }
            offset = static_cast<uint16_t>(offset + chunk);
        }
        m_lastError.clear();
        return true;
    }

    void captureErrno() {
        const char* msg = modbus_strerror(errno);
        m_lastError = msg ? std::string(msg) : "libmodbus I/O error";
    }

    void setError(std::string msg) {
        if (m_mutex) {
            std::lock_guard<std::mutex> lock(*m_mutex);
            m_lastError = std::move(msg);
            return;
        }
        m_lastError = std::move(msg);
    }

    modbus_t* m_ctx = nullptr;
    Deleter m_deleter;
    mutable std::shared_ptr<std::mutex> m_mutex;
    std::string m_endpoint;
    std::string m_lastError;
};

} // namespace psb

#undef PSB_LM_HAS_V31_TIMEOUT_
#undef PSB_LM_HAS_GET_SLAVE_
