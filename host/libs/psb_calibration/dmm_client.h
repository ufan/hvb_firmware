// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace psb::cal {

enum class DmmTransportKind {
    TcpScpi,
    Usbtmc,
    SerialScpi,
    Manual,
};

struct UsbDmmDeviceInfo {
    std::string uri;
    std::string backend;      // "linux-usbtmc", "win-visa", or "win-winusb"
    std::string description;
    std::string idn;
    bool looksLikeHantek = false;
};

struct DmmClientConfig {
    double rangeV = 2000.0;
    double nplc = 10.0;
    int timeoutMs = 5000;
    int writeSettleMs = 30;
    int defaultSerialBaud = 115200;
};

using ManualDmmReadFn = std::function<bool(double& voltsOut, std::string* errorOut)>;

class IDmmClient {
public:
    virtual ~IDmmClient() = default;

    virtual DmmTransportKind transportKind() const = 0;
    virtual std::string uri() const = 0;

    virtual bool connect(std::string* errorOut = nullptr) = 0;
    virtual void close() = 0;
    virtual bool isConnected() const = 0;

    virtual bool queryIdn(std::string& idnOut, std::string* errorOut = nullptr) = 0;
    virtual bool configureDcVolts(double rangeV = 2000.0,
                                  double nplc = 10.0,
                                  std::string* errorOut = nullptr) = 0;
    virtual bool readDcVolts(double& voltsOut, std::string* errorOut = nullptr) = 0;
};

// Shared SCPI command sequence for HDM3065-2000V-50A (TCP / USBTMC / Serial).
// Works around the HDM3065_2000V_50A firmware quirk where `CONF?` reports
// `+1.000000E+03` even when 2000 V is active by authoritatively verifying
// `SENS:VOLT:DC:RANG?`.
class ScpiDmmClientBase : public IDmmClient {
public:
    bool queryIdn(std::string& idnOut, std::string* errorOut = nullptr) override;
    bool configureDcVolts(double rangeV = 2000.0,
                          double nplc = 10.0,
                          std::string* errorOut = nullptr) override;
    bool readDcVolts(double& voltsOut, std::string* errorOut = nullptr) override;

protected:
    explicit ScpiDmmClientBase(int writeSettleMs = 30);

    void clearCachedIdn() noexcept { m_cachedIdn.clear(); }

    virtual bool writeLine(const std::string& line, std::string* errorOut) = 0;
    virtual bool queryLine(const std::string& line,
                           std::string& replyOut,
                           std::string* errorOut) = 0;

private:
    bool checkScpiErr(const char* context, std::string* errorOut);

    int m_writeSettleMs = 30;
    std::string m_cachedIdn;
};

// IVI-6.2 USBTMC framing helpers exposed for direct unit testing across OSes.
std::vector<uint8_t> buildUsbtmcDevDepMsgOut(uint8_t bTag, const std::string& payload);
std::vector<uint8_t> buildUsbtmcReqDevDepMsgIn(uint8_t bTag,
                                                uint32_t maxTransferSize,
                                                char termChar = '\n',
                                                bool useTermChar = false);
bool parseUsbtmcDevDepMsgIn(const uint8_t* data,
                            size_t len,
                            uint8_t expectedBTag,
                            std::string& chunkOut,
                            bool& eomOut,
                            std::string* errorOut = nullptr);

// Parses `scpi://<host>[:5025]`, `tcp://<host>[:5025]`, `usb`, `usbtmc://auto`,
// `usbtmc:///dev/usbtmc0`, `usbtmc://049f:605e`, `usbtmc://USB0::...::INSTR`,
// `serial:///dev/ttyUSB1?baud=115200`, `serial://COM4?baud=115200`, or `manual`.
std::unique_ptr<IDmmClient> createDmmClient(const std::string& uriSpec,
                                            const DmmClientConfig& cfg = {},
                                            ManualDmmReadFn manualReadFn = {},
                                            std::string* errorOut = nullptr);

std::vector<UsbDmmDeviceInfo> discoverUsbDmmDevices(int timeoutMs = 1500);

const char* dmmTransportKindName(DmmTransportKind kind) noexcept;

} // namespace psb::cal
