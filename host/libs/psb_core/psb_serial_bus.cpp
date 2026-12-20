#include "psb_serial_bus.h"

#include <ModbusClientPort.h>
#include <ModbusPort.h>
#include <Modbus.h>

#include <chrono>
#include <cstring>
#include <functional>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace psb {

// See PsbModbusClient's historical version of this comment
// (git history / client-architecture-and-pitfalls.md §1.3) for the full
// story: ModbusClientPort::process() is a non-blocking state machine meant
// to be pumped from an external loop: a zero-delay spin pegs a CPU core at
// ~100% for the duration of every transaction. This sleep is required, not
// cosmetic.
static constexpr auto kNonBlockingPollInterval = std::chrono::milliseconds(1);

namespace {

std::string serialLockName(const std::string& portName) {
    std::ostringstream out;
    out << "psb-serial-" << std::hex << std::hash<std::string>{}(portName);
    return out.str();
}

class SerialPortLock {
public:
    SerialPortLock() = default;
    ~SerialPortLock() { release(); }

    SerialPortLock(const SerialPortLock&) = delete;
    SerialPortLock& operator=(const SerialPortLock&) = delete;

    bool acquire(const std::string& portName, std::string& errorText) {
        release();
#if defined(_WIN32)
        const auto name = std::string("Local\\") + serialLockName(portName);
        m_handle = CreateMutexA(nullptr, TRUE, name.c_str());
        if (!m_handle) {
            errorText = "failed to create serial port lock";
            return false;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(m_handle);
            m_handle = nullptr;
            errorText = "serial port already owned: " + portName;
            return false;
        }
        m_portName = portName;
        return true;
#else
        std::string dir = "/tmp/psb-serial-locks";
        if (::mkdir(dir.c_str(), 01777) == 0) {
            // Best-effort chmod so process umask does not strip write/sticky bits.
            (void)::chmod(dir.c_str(), 01777);
        } else if (errno == EEXIST) {
            struct stat st{};
            if (::stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                if (st.st_uid == ::geteuid() && (st.st_mode & 01777) != 01777) {
                    (void)::chmod(dir.c_str(), 01777);
                }
            }
        } else {
            errorText = "failed to create serial port lock directory";
            return false;
        }
        if (::access(dir.c_str(), W_OK | X_OK) != 0) {
            dir = "/tmp/psb-serial-locks-" + std::to_string(static_cast<unsigned long>(::geteuid()));
            if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
                errorText = "failed to create user serial port lock directory";
                return false;
            }
        }
        const auto path = dir + "/" + serialLockName(portName) + ".lock";
        // Avoid Linux fs.protected_regular=2 EACCES when opening an existing lock
        // owned by another UID inside a sticky directory: try without O_CREAT first.
        m_fd = -1;
        for (int attempt = 0; attempt < 3; ++attempt) {
            m_fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
            if (m_fd >= 0) {
                break;
            }
            if (errno == ENOENT) {
                m_fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0666);
                if (m_fd >= 0) {
                    (void)::fchmod(m_fd, 0666);
                    break;
                }
                if (errno == EEXIST) {
                    continue;
                }
            }
            break;
        }
        if (m_fd < 0) {
            errorText = "failed to open serial port lock";
            return false;
        }
        if (::flock(m_fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(m_fd);
            m_fd = -1;
            errorText = "serial port already owned: " + portName;
            return false;
        }
        if (::ftruncate(m_fd, 0) == 0) {
            const auto owner = portName + "\n";
            if (::write(m_fd, owner.data(), owner.size()) < 0) {
                // Best-effort diagnostic metadata in lock file.
            }
        }
        m_portName = portName;
        return true;
#endif
    }

    void release() {
#if defined(_WIN32)
        if (m_handle) {
            ReleaseMutex(m_handle);
            CloseHandle(m_handle);
            m_handle = nullptr;
        }
#else
        if (m_fd >= 0) {
            (void)::flock(m_fd, LOCK_UN);
            ::close(m_fd);
            m_fd = -1;
        }
#endif
        m_portName.clear();
    }

private:
    std::string m_portName;
#if defined(_WIN32)
    HANDLE m_handle = nullptr;
#else
    int m_fd = -1;
#endif
};

} // namespace

struct PsbSerialBus::Impl {
    ModbusClientPort* port = nullptr;
    bool connected = false;
    std::string portName;
    std::string errorText;
    FrameCallback frameCb;
    int lastSlaveId = 0;
    SerialPortLock portLock;

    struct TestBoard {
        uint16_t* inputRegs;
        uint16_t* holdingRegs;
        int maxAddr;
    };
    std::map<int, TestBoard> testBoards;

    ~Impl() { disconnect(); }
    void disconnect() {
        if (port) { delete port; port = nullptr; }
        portLock.release();
        portName.clear();
        connected = false;
    }

    void onTx(const Modbus::Char*, const uint8_t* buff, uint16_t size) {
        if (frameCb) frameCb(lastSlaveId, true, std::vector<uint8_t>(buff, buff + size));
    }
    void onRx(const Modbus::Char*, const uint8_t* buff, uint16_t size) {
        if (frameCb) frameCb(lastSlaveId, false, std::vector<uint8_t>(buff, buff + size));
    }
};

PsbSerialBus::PsbSerialBus() : m_impl(std::make_unique<Impl>()) {}
PsbSerialBus::~PsbSerialBus() = default;

bool PsbSerialBus::connect(const std::string& portName, int baud, int timeoutMs) {
    m_impl->disconnect();

    if (!m_impl->portLock.acquire(portName, m_impl->errorText)) {
        return false;
    }

    Modbus::SerialSettings settings;
    settings.portName = portName.c_str();
    settings.baudRate = baud;
    settings.dataBits = 8;
    settings.parity = Modbus::NoParity;
    settings.stopBits = Modbus::OneStop;
    settings.flowControl = Modbus::NoFlowControl;
    settings.timeoutFirstByte = static_cast<uint32_t>(timeoutMs);
    // timeoutInterByte governs how long ModbusLib waits for each subsequent
    // byte within an already-started response before concluding the frame
    // is complete — a property of the serial link and adapter, unrelated to
    // timeoutFirstByte (how long to wait for a response to even begin) and
    // must NOT be derived from it. See
    // docs/guide/client-architecture-and-pitfalls.md §1.2 — a
    // timeoutMs/10-style formula here was a real, previously-fixed bug that
    // made every transaction (not just failures) ~6x slower than necessary.
    // 50ms has generous margin over both the Modbus RTU spec's
    // frame-silence threshold (~0.3ms at 115200 baud) and real USB-serial
    // adapter buffering behavior (e.g. CH340).
    settings.timeoutInterByte = 50;

    // Non-blocking mode: engages ModbusLib's inter-byte accumulation loop.
    // The blocking path's single ::read() treats a partial frame as
    // complete, truncating responses >~31 bytes over USB-serial. Our
    // read/write wrappers poll until the request stops returning
    // Status_Processing (see kNonBlockingPollInterval above).
    m_impl->port = Modbus::createClientPort(Modbus::RTU, &settings, false);
    if (!m_impl->port) {
        m_impl->errorText = "failed to create RTU client port";
        m_impl->portLock.release();
        return false;
    }
    m_impl->port->connect(&ModbusClientPort::signalTx, m_impl.get(), &Impl::onTx);
    m_impl->port->connect(&ModbusClientPort::signalRx, m_impl.get(), &Impl::onRx);
    m_impl->portName = portName;
    m_impl->connected = true;
    return true;
}

void PsbSerialBus::disconnect() { m_impl->disconnect(); }
bool PsbSerialBus::isConnected() const { return m_impl->connected || !m_impl->testBoards.empty(); }
std::string PsbSerialBus::lastError() const { return m_impl->errorText; }
std::string PsbSerialBus::endpointDescription() const { return m_impl->portName; }

bool PsbSerialBus::attachTestArrays(int slaveId, uint16_t* inputRegs, uint16_t* holdingRegs, int maxAddr) {
    m_impl->testBoards[slaveId] = Impl::TestBoard{inputRegs, holdingRegs, maxAddr};
    return true;
}
void PsbSerialBus::detachTestArrays(int slaveId) {
    m_impl->testBoards.erase(slaveId);
}

namespace {
// RAII helper: temporarily overrides a ModbusPort's response timeout for
// the duration of a single request, restoring the previous value on scope
// exit (including early returns). No-op if port is null or override is
// negative.
class ScopedPortTimeout {
public:
    ScopedPortTimeout(ModbusPort* port, int overrideMs) : m_port(nullptr) {
        if (port && overrideMs >= 0) {
            m_port = port;
            m_saved = m_port->timeout();
            m_port->setTimeout(static_cast<uint32_t>(overrideMs));
        }
    }
    ~ScopedPortTimeout() {
        if (m_port) m_port->setTimeout(m_saved);
    }
    ScopedPortTimeout(const ScopedPortTimeout&) = delete;
    ScopedPortTimeout& operator=(const ScopedPortTimeout&) = delete;

private:
    ModbusPort* m_port;
    uint32_t m_saved = 0;
};
} // namespace

bool PsbSerialBus::readRegsInternal(bool holding, int slaveId, uint16_t addr, uint16_t count,
                                    uint16_t* out, int timeoutOverrideMs) {
    auto it = m_impl->testBoards.find(slaveId);
    if (it != m_impl->testBoards.end()) {
        auto& tb = it->second;
        uint16_t* src = holding ? tb.holdingRegs : tb.inputRegs;
        if (!src || addr + count > static_cast<uint16_t>(tb.maxAddr)) {
            m_impl->errorText = "test: address out of range";
            return false;
        }
        memcpy(out, src + addr, count * sizeof(uint16_t));
        return true;
    }
    if (!m_impl->connected || !m_impl->port) {
        m_impl->errorText = "not connected";
        return false;
    }
    m_impl->lastSlaveId = slaveId;
    ScopedPortTimeout timeoutGuard(m_impl->port->port(), timeoutOverrideMs);
    Modbus::StatusCode s;
    auto unit = static_cast<uint8_t>(slaveId);
    do {
        if (holding)
            s = m_impl->port->readHoldingRegisters(unit, addr, count, out);
        else
            s = m_impl->port->readInputRegisters(unit, addr, count, out);
        if (Modbus::StatusIsProcessing(s)) std::this_thread::sleep_for(kNonBlockingPollInterval);
    } while (Modbus::StatusIsProcessing(s));
    if (!Modbus::StatusIsGood(s)) {
        m_impl->errorText = std::string("Modbus error: ") + m_impl->port->lastErrorText();
        return false;
    }
    return true;
}

bool PsbSerialBus::readInputRegs(int slaveId, uint16_t addr, uint16_t count, uint16_t* out,
                                 int timeoutOverrideMs) {
    return readRegsInternal(false, slaveId, addr, count, out, timeoutOverrideMs);
}
bool PsbSerialBus::readHoldingRegs(int slaveId, uint16_t addr, uint16_t count, uint16_t* out,
                                   int timeoutOverrideMs) {
    return readRegsInternal(true, slaveId, addr, count, out, timeoutOverrideMs);
}

bool PsbSerialBus::writeRegs(int slaveId, uint16_t addr, uint16_t count, const uint16_t* values,
                             int timeoutOverrideMs) {
    if (count == 0) {
        return true;
    }
    if (!values) {
        m_impl->errorText = "null write buffer";
        return false;
    }
    auto it = m_impl->testBoards.find(slaveId);
    if (it != m_impl->testBoards.end()) {
        auto& tb = it->second;
        if (!tb.holdingRegs || addr + count > static_cast<uint16_t>(tb.maxAddr)) {
            m_impl->errorText = "test: address out of range";
            return false;
        }
        memcpy(tb.holdingRegs + addr, values, count * sizeof(uint16_t));
        return true;
    }
    if (!m_impl->connected || !m_impl->port) {
        m_impl->errorText = "not connected";
        return false;
    }
    m_impl->lastSlaveId = slaveId;
    ScopedPortTimeout timeoutGuard(m_impl->port->port(), timeoutOverrideMs);
    auto unit = static_cast<uint8_t>(slaveId);
    if (count == 1) {
        Modbus::StatusCode s;
        do {
            s = m_impl->port->writeSingleRegister(unit, addr, values[0]);
            if (Modbus::StatusIsProcessing(s)) std::this_thread::sleep_for(kNonBlockingPollInterval);
        } while (Modbus::StatusIsProcessing(s));
        if (!Modbus::StatusIsGood(s)) {
            m_impl->errorText = std::string("Modbus error: ") + m_impl->port->lastErrorText();
            return false;
        }
        return true;
    }
    constexpr uint16_t kMaxFc16Regs = 123;
    uint16_t offset = 0;
    while (offset < count) {
        const uint16_t remaining = static_cast<uint16_t>(count - offset);
        const uint16_t chunk = remaining > kMaxFc16Regs ? kMaxFc16Regs : remaining;
        Modbus::StatusCode s;
        do {
            s = m_impl->port->writeMultipleRegisters(
                unit, static_cast<uint16_t>(addr + offset), chunk, values + offset);
            if (Modbus::StatusIsProcessing(s)) std::this_thread::sleep_for(kNonBlockingPollInterval);
        } while (Modbus::StatusIsProcessing(s));
        if (!Modbus::StatusIsGood(s)) {
            m_impl->errorText = std::string("Modbus error: ") + m_impl->port->lastErrorText();
            return false;
        }
        offset = static_cast<uint16_t>(offset + chunk);
    }
    return true;
}

void PsbSerialBus::setFrameCallback(FrameCallback cb) {
    m_impl->frameCb = std::move(cb);
}

bool PsbSerialBus::isDiscoverablePort(const std::string& path) {
#if defined(_WIN32)
    return path.rfind("COM", 0) == 0;
#else
    // ttyUSB: USB-to-serial adapters (FTDI, CH340, etc.). ttyACM: USB
    // CDC-ACM devices and some multi-port adapters. ttyS: onboard UARTs;
    // on industrial Linux SBCs these can be wired through RS-232/RS-485
    // transceivers, e.g. Firefly ROC-RK3568-PC-SE exposes RJ45 RS485 as
    // /dev/ttyS4.
    return path.rfind("/dev/ttyUSB", 0) == 0 ||
           path.rfind("/dev/ttyACM", 0) == 0 ||
           path.rfind("/dev/ttyS", 0) == 0;
#endif
}

std::vector<std::string> PsbSerialBus::scanPorts() {
    std::vector<std::string> result;
    for (const auto& p : Modbus::availableSerialPorts()) {
        std::string path(p);
        if (isDiscoverablePort(path))
            result.push_back(path);
    }
    return result;
}

std::vector<int> PsbSerialBus::availableBaudRates() {
    std::vector<int> result;
    for (auto r : Modbus::availableBaudRate())
        result.push_back(static_cast<int>(r));
    return result;
}

} // namespace psb
