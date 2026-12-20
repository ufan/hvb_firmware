// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "headless_runner.h"

#include "batch_ledger.h"
#include "board_catalog.h"
#include "cal_report_exporter.h"
#include "cal_run_assembly.h"
#include "calibration_safety.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "register_map.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <sstream>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace psb::cal::app {

namespace {

std::atomic<bool> g_signalAbort{false};

extern "C" void handleHeadlessSignal(int /*signum*/) {
    g_signalAbort.store(true, std::memory_order_relaxed);
}

class ScopedSignalGuard {
public:
    ScopedSignalGuard() {
        g_signalAbort.store(false, std::memory_order_relaxed);
#if defined(_WIN32)
        m_prevInt = std::signal(SIGINT, handleHeadlessSignal);
        m_prevTerm = std::signal(SIGTERM, handleHeadlessSignal);
#else
        struct sigaction sa{};
        sa.sa_handler = handleHeadlessSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0; // No SA_RESTART so blocking reads wake up on Ctrl-C/SIGTERM
        sigaction(SIGINT, &sa, &m_prevInt);
        sigaction(SIGTERM, &sa, &m_prevTerm);
#endif
    }

    ~ScopedSignalGuard() {
#if defined(_WIN32)
        std::signal(SIGINT, m_prevInt);
        std::signal(SIGTERM, m_prevTerm);
#else
        sigaction(SIGINT, &m_prevInt, nullptr);
        sigaction(SIGTERM, &m_prevTerm, nullptr);
#endif
    }

    ScopedSignalGuard(const ScopedSignalGuard&) = delete;
    ScopedSignalGuard& operator=(const ScopedSignalGuard&) = delete;

private:
#if defined(_WIN32)
    void (*m_prevInt)(int) = SIG_DFL;
    void (*m_prevTerm)(int) = SIG_DFL;
#else
    struct sigaction m_prevInt{};
    struct sigaction m_prevTerm{};
#endif
};

std::string trimCopy(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parseStrictInt(const std::string& text, int& out) {
    const std::string t = trimCopy(text);
    if (t.empty()) return false;
    errno = 0;
    char* endPtr = nullptr;
    const long v = std::strtol(t.c_str(), &endPtr, 10);
    if (errno != 0 || endPtr == t.c_str() || *endPtr != '\0') return false;
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return false;
    out = static_cast<int>(v);
    return true;
}

bool parseStrictDouble(const std::string& text, double& out) {
    const std::string t = trimCopy(text);
    if (t.empty()) return false;
    errno = 0;
    char* endPtr = nullptr;
    const double v = std::strtod(t.c_str(), &endPtr);
    if (errno != 0 || endPtr == t.c_str() || *endPtr != '\0') return false;
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}

std::vector<std::string> splitCsv(const std::string& csv) {
    std::vector<std::string> parts;
    std::istringstream iss(csv);
    std::string tok;
    while (std::getline(iss, tok, ',')) {
        parts.push_back(trimCopy(tok));
    }
    return parts;
}

bool isStdinTty(const HeadlessCalOptions& opts) {
    if (opts.hasStdinTtyOverride) {
        return opts.stdinIsTtyOverride;
    }
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

void setEnvVar(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

bool runBarrier(const HeadlessCalOptions& opts,
                HeadlessBarrierKind kind,
                int ch,
                const std::string& boardSn,
                const std::string& prompt,
                std::istream& in,
                std::ostream& out,
                std::function<bool()> checkAbort,
                bool& abortedOut,
                std::string& errOut) {
    abortedOut = false;
    errOut.clear();
    if (checkAbort()) {
        abortedOut = true;
        errOut = "Aborted before barrier";
        return false;
    }

    out << "[BARRIER:" << headlessBarrierKindName(kind) << "] " << prompt << "\n";
    out.flush();

    if (opts.barrierCallback) {
        const bool ok = opts.barrierCallback(kind, ch, prompt);
        if (checkAbort()) {
            abortedOut = true;
            errOut = "Aborted during barrier callback";
            return false;
        }
        if (!ok) {
            abortedOut = true;
            errOut = "Barrier callback declined/aborted";
            return false;
        }
        return true;
    }

    if (!opts.barrierCmd.empty()) {
        setEnvVar("PSB_CALIB_BARRIER", headlessBarrierKindName(kind));
        setEnvVar("PSB_CALIB_CHANNEL", std::to_string(ch));
        setEnvVar("PSB_CALIB_BOARD_SN", boardSn);
        const int rc = std::system(opts.barrierCmd.c_str());
        if (checkAbort()) {
            abortedOut = true;
            errOut = "Aborted during barrier command";
            return false;
        }
        if (rc != 0) {
            abortedOut = true;
            errOut = "Barrier command exited non-zero (" + std::to_string(rc) + ")";
            return false;
        }
        return true;
    }

    if (opts.yes) {
        out << "  (--yes supplied: auto-continuing barrier)\n";
        out.flush();
        return true;
    }

    out << "  Press ENTER to continue (or 'q' + ENTER to abort): ";
    out.flush();
    std::string line;
    if (!std::getline(in, line)) {
        abortedOut = true;
        errOut = checkAbort() ? "Interrupted by signal" : "EOF at operator barrier prompt";
        return false;
    }
    if (checkAbort()) {
        abortedOut = true;
        errOut = "Interrupted by signal";
        return false;
    }
    const std::string ans = toLowerCopy(trimCopy(line));
    if (ans == "q" || ans == "quit" || ans == "abort" || ans == "no" || ans == "n") {
        abortedOut = true;
        errOut = "Aborted by operator at barrier";
        return false;
    }
    return true;
}

bool interruptibleCountdown(int seconds,
                            std::ostream& out,
                            std::function<bool()> checkAbort) {
    if (seconds <= 0) return true;
    out << "  Countdown " << seconds << " s before energizing HV...\a\n";
    out.flush();
    for (int s = seconds; s > 0; --s) {
        out << "  " << s << "...\n";
        out.flush();
        for (int slice = 0; slice < 10; ++slice) {
            if (checkAbort()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    return !checkAbort();
}

ClosedLoopSelfTestReport checkImmediateNvsAndZeroOutput(
    psb::PsbBoardSession& session,
    bool isHvb,
    const std::vector<int>& channels,
    const std::map<int, ChannelCalTriplet>& expectedCal,
    const psb::SystemInfo& liveSys,
    double safeDischargeMaxV) {
    ClosedLoopSelfTestReport report;
    report.rebootOk = true;
    report.preRebootUptimeSec = liveSys.uptimeSec;
    report.postRebootUptimeSec = liveSys.uptimeSec;
    report.rebootDetail = "Skipped (--skip-self-test)";
    report.functionalOk = true;
    report.checkItems.push_back({"Soft Reboot", true, report.rebootDetail});

    bool nvsOk = true;
    for (int ch : channels) {
        auto it = expectedCal.find(ch);
        if (it == expectedCal.end()) continue;
        ChannelInfo ci;
        if (!session.readChannelInfoChecked(ch, ci)) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": failed reading channel info");
            continue;
        }
        ChannelCalTriplet rb;
        if (!readChannelCalTriplet(session, ch, rb)) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": failed reading cal registers");
            continue;
        }
        auto checkAxis = [&](const char* axisName, bool enabled,
                             const AxisCoeffRegisters& got, const AxisCoeffRegisters& want) {
            if (!enabled || !want.valid) return;
            report.nvsFieldsChecked += 3;
            if (got.k == want.k) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".k mismatch");
            }
            if (got.kExp == want.kExp) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".kExp mismatch");
            }
            if (got.b == want.b) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".b mismatch");
            }
        };
        checkAxis("out", (ci.chCapFlags & CH_CAP_RAW_OUTPUT_DRIVE) != 0, rb.out, it->second.out);
        checkAxis("measV", (ci.chCapFlags & CH_CAP_VOLTAGE_MEASUREMENT) != 0, rb.measV, it->second.measV);
        checkAxis("measI", (ci.chCapFlags & CH_CAP_CURRENT_MEASUREMENT) != 0, rb.measI, it->second.measI);
    }
    report.nvsReadbackOk = nvsOk;
    report.checkItems.push_back({
        "NVS Readback",
        report.nvsReadbackOk,
        std::to_string(report.nvsFieldsMatched) + "/" +
            std::to_string(report.nvsFieldsChecked) + " NVS fields matched",
    });

    if (isHvb) {
        bool dischargeOk = true;
        std::string detail = "All selected HV channels disabled & discharged";
        for (int ch : channels) {
            ChannelInfo ci;
            if (!session.readChannelInfoChecked(ch, ci)) {
                dischargeOk = false;
                detail = "CH" + std::to_string(ch) + ": status read failed";
                break;
            }
            const double vNow = psb::reg::voltageToV(ci.voltageRaw, liveSys.voltageUnitExp);
            if ((ci.status & ChStatus::OUTPUT_ENABLE_ACTIVE) != 0) {
                dischargeOk = false;
                detail = "CH" + std::to_string(ch) + ": output still active";
                break;
            }
            if (std::abs(vNow) > safeDischargeMaxV) {
                dischargeOk = false;
                detail = "CH" + std::to_string(ch) + ": voltage " + formatDoubleFixed(vNow, 1) +
                         " V > " + formatDoubleFixed(safeDischargeMaxV, 1) + " V";
                break;
            }
        }
        report.safeDischargeOk = dischargeOk;
        report.safeDischargeDetail = detail;
    } else {
        report.safeDischargeOk = true;
        report.safeDischargeDetail = "jw_lvb fixed-voltage relays remain safely governed";
    }
    report.checkItems.push_back({"Safe Discharge", report.safeDischargeOk, report.safeDischargeDetail});
    report.checkItems.push_back({"Functional Verification", true, "Skipped (--skip-self-test)"});

    report.overallPass = report.nvsReadbackOk && report.safeDischargeOk;
    if (!report.overallPass) {
        report.error = !report.nvsReadbackOk ? "NVS calibration readback mismatch"
                                             : report.safeDischargeDetail;
    }
    return report;
}

} // namespace

const char* headlessBarrierKindName(HeadlessBarrierKind kind) noexcept {
    switch (kind) {
    case HeadlessBarrierKind::Step1Wiring:
        return "step1_wiring";
    case HeadlessBarrierKind::UnplugDmm:
        return "unplug_dmm";
    case HeadlessBarrierKind::SelfTestLoad:
        return "self_test_load";
    case HeadlessBarrierKind::SelfCalUnloaded:
        return "self_cal_unloaded";
    }
    return "unknown";
}

bool parseHeadlessMode(const std::string& text,
                       HeadlessCalMode& out,
                       std::string* errorOut) {
    const std::string k = toLowerCopy(trimCopy(text));
    if (k == "auto") {
        out = HeadlessCalMode::Auto;
        return true;
    }
    if (k == "instrumental" || k == "inst") {
        out = HeadlessCalMode::Instrumental;
        return true;
    }
    if (k == "self" || k == "selfcal" || k == "self-cal") {
        out = HeadlessCalMode::Self;
        return true;
    }
    if (errorOut) {
        *errorOut = "Invalid --mode '" + text + "' (expected auto, instrumental, or self)";
    }
    return false;
}

bool parseExpectBoard(const std::string& text,
                      HeadlessExpectBoard& out,
                      std::string* errorOut) {
    const std::string k = toLowerCopy(trimCopy(text));
    if (k == "any") {
        out = HeadlessExpectBoard::Any;
        return true;
    }
    if (k == "hvb" || k == "jw_hvb") {
        out = HeadlessExpectBoard::Hvb;
        return true;
    }
    if (k == "lvb" || k == "jw_lvb") {
        out = HeadlessExpectBoard::Lvb;
        return true;
    }
    if (errorOut) {
        *errorOut = "Invalid --expect-board '" + text + "' (expected any, hvb, or lvb)";
    }
    return false;
}

bool parseCsvInts(const std::string& csv,
                  std::vector<int>& out,
                  std::string* errorOut) {
    out.clear();
    const std::string trimmed = trimCopy(csv);
    if (trimmed.empty()) {
        if (errorOut) *errorOut = "Empty integer CSV list";
        return false;
    }
    for (const auto& tok : splitCsv(trimmed)) {
        int val = 0;
        if (!parseStrictInt(tok, val)) {
            if (errorOut) *errorOut = "Invalid integer token '" + tok + "' in '" + csv + "'";
            out.clear();
            return false;
        }
        out.push_back(val);
    }
    return true;
}

bool parseCsvDoubles(const std::string& csv,
                     std::vector<double>& out,
                     std::string* errorOut) {
    out.clear();
    const std::string trimmed = trimCopy(csv);
    if (trimmed.empty()) {
        if (errorOut) *errorOut = "Empty floating-point CSV list";
        return false;
    }
    for (const auto& tok : splitCsv(trimmed)) {
        double val = 0.0;
        if (!parseStrictDouble(tok, val)) {
            if (errorOut) *errorOut = "Invalid number token '" + tok + "' in '" + csv + "'";
            out.clear();
            return false;
        }
        out.push_back(val);
    }
    return true;
}

bool parseVerifyLoadsSpec(const std::string& spec,
                          bool& enabledOut,
                          std::map<int, double>& perChOut,
                          double& uniformOhmsOut,
                          std::string* errorOut) {
    perChOut.clear();
    uniformOhmsOut = 0.0;
    const std::string trimmed = trimCopy(spec);
    if (trimmed.empty()) {
        if (errorOut) *errorOut = "Empty --verify-loads specification";
        return false;
    }
    const std::string lower = toLowerCopy(trimmed);
    if (lower == "none" || lower == "off" || lower == "unloaded") {
        enabledOut = false;
        return true;
    }

    const auto tokens = splitCsv(trimmed);
    if (tokens.size() == 1 && tokens[0].find(':') == std::string::npos) {
        double ohms = 0.0;
        if (!parseStrictDouble(tokens[0], ohms) || ohms <= 0.0) {
            if (errorOut) *errorOut = "Invalid load resistance '" + tokens[0] + "' (must be > 0 ohms)";
            return false;
        }
        enabledOut = true;
        uniformOhmsOut = ohms;
        return true;
    }

    for (const auto& tok : tokens) {
        const size_t colon = tok.find(':');
        if (colon == std::string::npos || tok.find(':', colon + 1) != std::string::npos) {
            if (errorOut) {
                *errorOut = "Invalid --verify-loads entry '" + tok + "' (expected <ch>:<ohms>)";
            }
            perChOut.clear();
            return false;
        }
        int ch = -1;
        double ohms = 0.0;
        if (!parseStrictInt(tok.substr(0, colon), ch) || ch < 0) {
            if (errorOut) *errorOut = "Invalid channel index in --verify-loads entry '" + tok + "'";
            perChOut.clear();
            return false;
        }
        if (!parseStrictDouble(tok.substr(colon + 1), ohms) || ohms <= 0.0) {
            if (errorOut) *errorOut = "Invalid resistance in --verify-loads entry '" + tok + "' (must be > 0)";
            perChOut.clear();
            return false;
        }
        perChOut[ch] = ohms;
    }
    enabledOut = true;
    return true;
}

int runHeadlessCalibration(const HeadlessCalOptions& opts) {
    std::istream& in = opts.inStream ? *opts.inStream : std::cin;
    std::ostream& out = opts.outStream ? *opts.outStream : std::cout;
    std::ostream& err = opts.errStream ? *opts.errStream : std::cerr;

    // 1. Validate numeric sweep & safety options before touching hardware.
    if (!std::isfinite(opts.maxVoltageV) || opts.maxVoltageV <= 0.0) {
        err << "ERROR: --max-voltage must be a positive finite value\n";
        return 2;
    }
    if (!std::isfinite(opts.verifyTolPct) || opts.verifyTolPct <= 0.0) {
        err << "ERROR: --verify-tol-pct must be a positive finite value\n";
        return 2;
    }

    HvbCalibrationConfig hcfg = opts.hvbCfg;
    if (hcfg.fractions.size() < 2) {
        err << "ERROR: --fractions requires at least 2 points\n";
        return 2;
    }
    for (double f : hcfg.fractions) {
        if (!std::isfinite(f) || f <= 0.0 || f > 1.0) {
            err << "ERROR: --fractions values must be within (0, 1]\n";
            return 2;
        }
    }
    if (hcfg.samplesPerPoint.size() == 1) {
        hcfg.samplesPerPoint.assign(hcfg.fractions.size(), hcfg.samplesPerPoint.front());
    } else if (hcfg.samplesPerPoint.size() != hcfg.fractions.size()) {
        err << "ERROR: --fractions and --samples-per-point must have the same length\n";
        return 2;
    }
    for (int n : hcfg.samplesPerPoint) {
        if (n < 1) {
            err << "ERROR: --samples-per-point values must be >= 1\n";
            return 2;
        }
    }
    {
        std::vector<std::pair<double, int>> pairs;
        pairs.reserve(hcfg.fractions.size());
        for (size_t i = 0; i < hcfg.fractions.size(); ++i) {
            pairs.emplace_back(hcfg.fractions[i], hcfg.samplesPerPoint[i]);
        }
        std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (size_t i = 0; i < pairs.size(); ++i) {
            hcfg.fractions[i] = pairs[i].first;
            hcfg.samplesPerPoint[i] = pairs[i].second;
        }
    }

    // Non-TTY HV safety gate
    if (!opts.dryRun && !opts.yes && !opts.barrierCallback && opts.barrierCmd.empty() && !isStdinTty(opts)) {
        err << "ERROR: Refusing to energize outputs on non-TTY stdin without --yes or --barrier-cmd "
               "(use --dry-run to preview safely).\n";
        return 2;
    }

    ScopedSignalGuard sigGuard;
    std::atomic<bool> combinedAbort{false};
    auto syncAbort = [&]() -> bool {
        const bool sig = g_signalAbort.load(std::memory_order_relaxed);
        const bool ext = opts.externalAbortFlag && opts.externalAbortFlag->load(std::memory_order_relaxed);
        if (sig || ext) {
            combinedAbort.store(true, std::memory_order_relaxed);
            return true;
        }
        return combinedAbort.load(std::memory_order_relaxed);
    };
    const std::atomic<bool>* activeAbortPtr = opts.externalAbortFlag ? &combinedAbort : &g_signalAbort;

    // 2. Connect DUT transport (real serial or injected test mock)
    std::shared_ptr<psb::IModbusTransport> transport = opts.transportOverride;
    std::shared_ptr<psb::PsbSerialBus> ownedBus;
    if (!transport) {
        ownedBus = std::make_shared<psb::PsbSerialBus>();
        if (!ownedBus->connect(opts.station.port, opts.station.baud, 1200)) {
            err << "ERROR: Serial connect failed (" << opts.station.port << "): "
                << ownedBus->lastError() << "\n";
            return 1;
        }
        transport = ownedBus;
    }

    auto disconnectOwnedBus = [&]() {
        if (ownedBus) {
            ownedBus->disconnect();
        }
    };

    psb::PsbBoardSession session(transport, opts.station.slaveId);
    psb::SystemInfo sys{};
    if (!session.verifyProtocol(1200) || !session.readSystemInfoChecked(sys, 1200)) {
        err << "ERROR: DUT handshake failed: " << session.lastError() << "\n";
        disconnectOwnedBus();
        return 1;
    }

    const bool isHvb = (sys.variantId != 2);
    if (opts.expectBoard == HeadlessExpectBoard::Hvb && !isHvb) {
        err << "ERROR: Connected board is " << psb::catalog::variantName(sys.variantId)
            << ", expected jw_hvb\n";
        disconnectOwnedBus();
        return 2;
    }
    if (opts.expectBoard == HeadlessExpectBoard::Lvb && isHvb) {
        err << "ERROR: Connected board is " << psb::catalog::variantName(sys.variantId)
            << ", expected jw_lvb\n";
        disconnectOwnedBus();
        return 2;
    }

    bool useInstrumental = false;
    if (opts.mode == HeadlessCalMode::Auto) {
        useInstrumental = isHvb && opts.station.dmmUri != "none";
    } else if (opts.mode == HeadlessCalMode::Instrumental) {
        if (!isHvb) {
            err << "ERROR: Instrumental calibration mode is only valid for jw_hvb (use --mode self or auto for jw_lvb)\n";
            disconnectOwnedBus();
            return 2;
        }
        if (opts.station.dmmUri == "none" && !opts.verifyOnly && !opts.dmmOverride) {
            err << "ERROR: --mode instrumental requires a DMM URI (not 'none')\n";
            disconnectOwnedBus();
            return 2;
        }
        useInstrumental = true;
    } else {
        useInstrumental = false;
    }

    const int nAllCh = std::max(1, static_cast<int>(sys.supportedChannels));
    std::vector<int> effectiveChs;
    if (!opts.channels.empty()) {
        for (int ch : opts.channels) {
            if (ch < 0 || ch >= nAllCh) {
                err << "ERROR: Channel " << ch << " out of range [0, " << (nAllCh - 1) << "]\n";
                disconnectOwnedBus();
                return 2;
            }
            if (std::find(effectiveChs.begin(), effectiveChs.end(), ch) == effectiveChs.end()) {
                effectiveChs.push_back(ch);
            }
        }
    } else {
        const int limit = isHvb ? std::min(2, nAllCh) : nAllCh;
        for (int ch = 0; ch < limit; ++ch) {
            effectiveChs.push_back(ch);
        }
    }

    // Resolve per-channel load resistances
    std::map<int, double> loadOhmsPerCh;
    loadOhmsPerCh[0] = opts.station.loadOhmsCh0;
    loadOhmsPerCh[1] = opts.station.loadOhmsCh1;
    if (opts.uniformVerifyLoadOhms > 0.0) {
        for (int ch : effectiveChs) {
            loadOhmsPerCh[ch] = opts.uniformVerifyLoadOhms;
        }
    }
    for (const auto& [ch, ohms] : opts.verifyLoadsOhms) {
        loadOhmsPerCh[ch] = ohms;
    }

    if (opts.verifyOnly && isHvb && opts.verifyLoadsEnabled) {
        for (int ch : effectiveChs) {
            auto it = loadOhmsPerCh.find(ch);
            if (it == loadOhmsPerCh.end() || it->second <= 0.0) {
                err << "ERROR: --verify-only requires a positive load resistance for CH" << ch
                    << " (pass --verify-loads <ch>:<ohms> or 'none')\n";
                disconnectOwnedBus();
                return 2;
            }
        }
    }

    const double unitV = std::pow(10.0, static_cast<double>(sys.voltageUnitExp));
    hcfg.maxVoltageRaw = std::round(opts.maxVoltageV / unitV);

    CalStationConfig effectiveStation = opts.station;
    if (effectiveStation.reportDir.empty()) {
        effectiveStation.reportDir = defaultCalReportDir();
    }
    const std::string boardSn = opts.boardSn.empty() ? effectiveStation.formatCurrentSn() : opts.boardSn;

    // 3. Connect & configure DMM pre-flight when running instrumental mode (not verify-only)
    std::shared_ptr<IDmmClient> dmm = opts.dmmOverride;
    std::string dmmIdn;
    auto closeDmm = [&]() {
        if (dmm) {
            dmm->close();
        }
    };

    if (useInstrumental && !opts.verifyOnly) {
        std::string dmmErr;
        if (!dmm) {
            auto manualReadFn = [&in, &out, &syncAbort](double& voltsOut, std::string* errOut) -> bool {
                out << "  Enter DMM DCV reading (V) [or 'q' to abort]: ";
                out.flush();
                std::string line;
                if (!std::getline(in, line) || syncAbort()) {
                    if (errOut) *errOut = "Aborted during manual DMM reading";
                    return false;
                }
                const std::string trimmed = trimCopy(line);
                const std::string lower = toLowerCopy(trimmed);
                if (lower == "q" || lower == "quit" || lower == "abort") {
                    if (errOut) *errOut = "Aborted by operator during manual DMM reading";
                    return false;
                }
                if (!parseStrictDouble(trimmed, voltsOut)) {
                    if (errOut) *errOut = "Invalid manual DMM reading: '" + trimmed + "'";
                    return false;
                }
                return true;
            };
            DmmClientConfig dcfg;
            dcfg.rangeV = hcfg.dmmRangeV;
            dcfg.nplc = hcfg.dmmNplc;
            auto created = createDmmClient(opts.station.dmmUri, dcfg, manualReadFn, &dmmErr);
            if (!created) {
                err << "ERROR: Failed creating DMM client (" << opts.station.dmmUri << "): " << dmmErr << "\n";
                disconnectOwnedBus();
                return 1;
            }
            dmm = std::shared_ptr<IDmmClient>(std::move(created));
        }

        if (!dmm->connect(&dmmErr)) {
            err << "ERROR: DMM connect failed (" << dmm->uri() << "): " << dmmErr << "\n";
            disconnectOwnedBus();
            return 1;
        }
        if (!dmm->queryIdn(dmmIdn, &dmmErr)) {
            err << "ERROR: DMM *IDN? failed: " << dmmErr << "\n";
            closeDmm();
            disconnectOwnedBus();
            return 1;
        }
        if (dmm->transportKind() != DmmTransportKind::Manual) {
            if (!dmm->configureDcVolts(hcfg.dmmRangeV, hcfg.dmmNplc, &dmmErr)) {
                err << "ERROR: DMM configureDcVolts failed: " << dmmErr << "\n";
                closeDmm();
                disconnectOwnedBus();
                return 1;
            }
        }
    }

    // Snapshot existing calibration triplets across all channels
    std::map<int, ChannelCalTriplet> beforeCal;
    std::map<int, ChannelCalTriplet> afterCal;
    for (int ch = 0; ch < nAllCh; ++ch) {
        ChannelCalTriplet t;
        if (readChannelCalTriplet(session, ch, t)) {
            beforeCal[ch] = t;
            afterCal[ch] = t;
        }
    }

    // Print run banner
    const std::string modeLabel = opts.verifyOnly
                                      ? "verify-only"
                                      : (useInstrumental ? "instrumental" : "self");
    out << "=== psb-calib --headless (" << modeLabel << ") ===\n"
        << "  Board    : " << psb::catalog::variantName(sys.variantId)
        << " (" << psb::catalog::hwRevisionLabel(sys.boardHwRevision) << ")"
        << " | FW " << psb::reg::formatFwVersion(sys.fwVersion)
        << " (Proto " << sys.protoMajor << "." << sys.protoMinor << ")"
        << " | SN=" << boardSn << "\n"
        << "  Channels :";
    for (int ch : effectiveChs) out << " CH" << ch;
    out << "\n"
        << "  Ambient  : " << formatAmbientSummary(sys) << "\n";
    if (useInstrumental && !opts.verifyOnly) {
        out << "  DMM      : " << dmmIdn << " (" << dmm->uri() << ")\n";
    }
    if (isHvb && !opts.verifyOnly) {
        out << "  Setpoints:";
        for (size_t i = 0; i < hcfg.fractions.size(); ++i) {
            out << " " << formatDoubleFixed(hcfg.fractions[i] * opts.maxVoltageV, 0)
                << "V(" << hcfg.samplesPerPoint[i] << "x)";
        }
        out << "\n";
    }
    if (isHvb && !opts.skipSelfTest) {
        out << "  Verify   : " << (opts.verifyLoadsEnabled ? "loaded" : "unloaded");
        if (opts.verifyLoadsEnabled) {
            for (int ch : effectiveChs) {
                out << " CH" << ch << "=" << formatDoubleFixed(loadOhmsPerCh[ch] / 1e9, 3) << "GOhm";
            }
        }
        out << "\n";
    }
    out << "  Reports  : " << (opts.noReport ? "(disabled)" : effectiveStation.reportDir) << "\n";
    out.flush();

    // 4. --dry-run preview (zero writes, zero HV, zero files)
    if (opts.dryRun) {
        if (isHvb && !opts.verifyOnly) {
            for (int ch : effectiveChs) {
                auto it = beforeCal.find(ch);
                if (it == beforeCal.end()) continue;
                out << "  [dry-run] CH" << ch << " predicted DAC codes:";
                for (double f : hcfg.fractions) {
                    const double targetV = f * opts.maxVoltageV;
                    const double targetVRaw = std::round(targetV / unitV);
                    const uint16_t code = dacCodeForVoltageRaw(
                        targetVRaw, it->second.out.k, it->second.out.kExp, it->second.out.b);
                    out << " " << formatDoubleFixed(targetV, 0) << "V->DAC=" << code;
                }
                out << "\n";
            }
        }
        out << "Dry run complete — zero writes performed.\n";
        out.flush();
        closeDmm();
        disconnectOwnedBus();
        return 0;
    }

    // 5. Wire progress/abort forwarding callbacks into sweep configs
    auto origHvbProgress = hcfg.onProgress;
    auto origHvbBeforeSample = hcfg.onBeforeSample;
    hcfg.onProgress = [&out, &syncAbort, origHvbProgress](const HvbProgressEvent& ev) {
        (void)syncAbort();
        out << "  [CH" << ev.ch << " " << ev.phase << "] "
            << (ev.stepIndex + 1) << "/" << ev.totalSteps
            << " target=" << formatDoubleFixed(ev.nominalV, 0)
            << " V (DAC=" << ev.dacCode << ")\n";
        out.flush();
        if (origHvbProgress) origHvbProgress(ev);
    };
    hcfg.onBeforeSample = [&syncAbort, origHvbBeforeSample](int ch, int stepIdx, uint16_t dacCode) {
        if (origHvbBeforeSample) origHvbBeforeSample(ch, stepIdx, dacCode);
        (void)syncAbort();
    };

    LvbCalibrationConfig lcfg = opts.lvbCfg;
    lcfg.channels = effectiveChs;
    auto origLvbProgress = lcfg.onProgress;
    auto origLvbBeforeSample = lcfg.onBeforeSample;
    lcfg.onProgress = [&out, &syncAbort, origLvbProgress](int ch, int sIdx, int total) {
        (void)syncAbort();
        if (sIdx == 0 || sIdx + 1 == total) {
            out << "  [LVB CH" << ch << "] sample " << (sIdx + 1) << "/" << total << "\n";
            out.flush();
        }
        if (origLvbProgress) origLvbProgress(ch, sIdx, total);
    };
    lcfg.onBeforeSample = [&syncAbort, origLvbBeforeSample](int ch, int sIdx) {
        if (origLvbBeforeSample) origLvbBeforeSample(ch, sIdx);
        (void)syncAbort();
    };

    // 6. Execute calibration / verification workflow
    std::vector<std::string> failures;
    bool abortedRun = false;
    std::map<int, std::vector<HvbPointRecord>> pointsPerCh;
    std::map<int, double> maxResPerCh;
    std::vector<LvbZeroOffsetChannelResult> lvbResults;
    ClosedLoopSelfTestReport selfTestReport;

    {
        CalibrationSessionGuard hvbGuard(session, nAllCh, /*active=*/false);

        if (!opts.verifyOnly) {
            if (useInstrumental) {
                hvbGuard.arm();
                for (int ch : effectiveChs) {
                    const std::string jackHi = (ch == 0) ? effectiveStation.jackHi0 : effectiveStation.jackHi1;
                    const std::string jackGnd = (ch == 0) ? effectiveStation.jackGnd0 : effectiveStation.jackGnd1;
                    bool bAborted = false;
                    std::string bErr;
                    if (!runBarrier(
                            opts, HeadlessBarrierKind::Step1Wiring, ch, boardSn,
                            "CH" + std::to_string(ch) + " Step 1: verify " +
                                effectiveStation.swLoad0 + "/" + effectiveStation.swLoad1 +
                                " OPEN; connect DMM HI->" + jackHi + ", LO->" + jackGnd + " (NEVER TP6!).",
                            in, out, syncAbort, bAborted, bErr)) {
                        abortedRun = bAborted || syncAbort();
                        failures.push_back("CH" + std::to_string(ch) + " Step 1 barrier aborted: " + bErr);
                        break;
                    }

                    if (!interruptibleCountdown(opts.step1CountdownSec, out, syncAbort)) {
                        abortedRun = true;
                        failures.push_back("CH" + std::to_string(ch) + " aborted during pre-HV countdown");
                        break;
                    }

                    HvbStep1Outcome s1 = runHvbStep1MeasV(session, *dmm, ch, hcfg, activeAbortPtr);
                    if (opts.step1CountdownSec > 0) {
                        out << "  Step 1 returned to 0 V OFF.\a\n";
                        out.flush();
                    }
                    if (s1.aborted || syncAbort()) {
                        abortedRun = true;
                        failures.push_back("CH" + std::to_string(ch) + " Step 1 aborted (ramped down safely)");
                        break;
                    }
                    if (!s1.ok) {
                        failures.push_back("CH" + std::to_string(ch) + " Step 1 failed: " + s1.error);
                        break;
                    }
                    pointsPerCh[ch] = s1.points;
                    maxResPerCh[ch] = s1.fit.maxResidualV;
                    if (s1.beforeCal.valid) beforeCal[ch] = s1.beforeCal;
                    afterCal[ch].measV = s1.fit.coeffs;

                    // Disconnect barrier + < 5 V software guard
                    bool unplugVerified = false;
                    const bool autoOnlyYes = opts.yes && !opts.barrierCallback && opts.barrierCmd.empty();
                    const int maxUnplugAttempts = autoOnlyYes ? 1 : ((opts.barrierCallback || !opts.barrierCmd.empty()) ? 5 : 100);
                    for (int attempt = 0; attempt < maxUnplugAttempts && !unplugVerified; ++attempt) {
                        if (!autoOnlyYes) {
                            if (!runBarrier(
                                    opts, HeadlessBarrierKind::UnplugDmm, ch, boardSn,
                                    "CH" + std::to_string(ch) + " at 0 V OFF: unplug DMM leads from " +
                                        jackHi + "/" + jackGnd + " and keep " +
                                        effectiveStation.swLoad0 + "/" + effectiveStation.swLoad1 + " OPEN.",
                                    in, out, syncAbort, bAborted, bErr)) {
                                abortedRun = bAborted || syncAbort();
                                failures.push_back("CH" + std::to_string(ch) + " unplug barrier aborted: " + bErr);
                                break;
                            }
                        }
                        if (dmm->transportKind() == DmmTransportKind::Manual) {
                            unplugVerified = true;
                        } else {
                            double remV = 0.0;
                            std::string vErr;
                            if (verifyDmmDisconnected(*dmm, hcfg.dmmDisconnectMaxV, remV, &vErr)) {
                                unplugVerified = true;
                            } else {
                                err << "WARNING: DMM disconnect check failed (" << vErr << ")\n";
                                if (autoOnlyYes || attempt + 1 >= maxUnplugAttempts) {
                                    failures.push_back("CH" + std::to_string(ch) +
                                                       " DMM disconnect check failed: " + vErr);
                                    break;
                                }
                            }
                        }
                    }
                    if (!failures.empty()) break;

                    HvbStep2Outcome s2 = runHvbStep2UnloadedOutAndIOffset(
                        session, ch, hcfg, &s1.fit.coeffs, activeAbortPtr);
                    if (s2.aborted || syncAbort()) {
                        abortedRun = true;
                        failures.push_back("CH" + std::to_string(ch) + " Step 2 aborted (ramped down safely)");
                        break;
                    }
                    if (!s2.ok) {
                        failures.push_back("CH" + std::to_string(ch) + " Step 2 failed: " + s2.error);
                        break;
                    }
                    afterCal[ch] = s2.afterCal;
                    maxResPerCh[ch] = std::max(maxResPerCh[ch], s2.outFit.maxResidualV);
                }
            } else if (isHvb) {
                hvbGuard.arm();
                bool bAborted = false;
                std::string bErr;
                if (!runBarrier(
                        opts, HeadlessBarrierKind::SelfCalUnloaded, -1, boardSn,
                        "jw_hvb self-calibration: confirm DMM unplugged and " +
                            effectiveStation.swLoad0 + "/" + effectiveStation.swLoad1 + " OPEN (unloaded).",
                        in, out, syncAbort, bAborted, bErr)) {
                    abortedRun = bAborted || syncAbort();
                    failures.push_back("jw_hvb self-cal barrier aborted: " + bErr);
                } else {
                    for (int ch : effectiveChs) {
                        HvbSelfCalOutcome sc = runHvbSelfCalChannel(session, ch, hcfg, activeAbortPtr);
                        if (sc.aborted || syncAbort()) {
                            abortedRun = true;
                            failures.push_back("CH" + std::to_string(ch) + " self-cal aborted (ramped down safely)");
                            break;
                        }
                        if (!sc.ok) {
                            failures.push_back("CH" + std::to_string(ch) + " self-cal failed: " + sc.error);
                            break;
                        }
                        pointsPerCh[ch] = sc.points;
                        maxResPerCh[ch] = sc.vFit.maxResidualV;
                        if (sc.beforeCal.valid) beforeCal[ch] = sc.beforeCal;
                        afterCal[ch] = sc.afterCal;
                    }
                }
            } else {
                // jw_lvb official 10-channel relay-ON unloaded Hall zero-offset calibration
                bool bAborted = false;
                std::string bErr;
                if (!runBarrier(
                        opts, HeadlessBarrierKind::SelfCalUnloaded, -1, boardSn,
                        "jw_lvb self-calibration: confirm all selected outputs are unloaded.",
                        in, out, syncAbort, bAborted, bErr)) {
                    abortedRun = bAborted || syncAbort();
                    failures.push_back("jw_lvb self-cal barrier aborted: " + bErr);
                } else {
                    LvbSelfCalOutcome lvb = runLvbSelfCalWorkflow(session, lcfg, activeAbortPtr);
                    lvbResults = lvb.channels;
                    if (lvb.aborted || syncAbort()) {
                        abortedRun = true;
                        failures.push_back("jw_lvb self-cal aborted");
                    } else if (!lvb.ok) {
                        failures.push_back("jw_lvb self-cal failed: " + lvb.error);
                    } else {
                        for (int ch : effectiveChs) {
                            ChannelCalTriplet rb;
                            if (readChannelCalTriplet(session, ch, rb)) {
                                afterCal[ch] = rb;
                            }
                        }
                    }
                }
            }

            // Always exit Calibration Mode cleanly before reboot / verification
            if (hvbGuard.isArmed()) {
                if (!hvbGuard.exitNow() && failures.empty()) {
                    failures.push_back("Failed exiting Calibration Mode: " + session.lastError());
                }
            }
        }

        // Closed-loop self-test / verify-only / skip-self-test check
        if (failures.empty() && !abortedRun && !syncAbort()) {
            if (opts.skipSelfTest && !opts.verifyOnly) {
                std::map<int, ChannelCalTriplet> expectedSubset;
                for (int ch : effectiveChs) {
                    auto it = afterCal.find(ch);
                    if (it != afterCal.end()) expectedSubset[ch] = it->second;
                }
                selfTestReport = checkImmediateNvsAndZeroOutput(
                    session, isHvb, effectiveChs, expectedSubset, sys, 20.0);
            } else {
                bool proceedSelfTest = true;
                if (isHvb && opts.verifyLoadsEnabled && (opts.verifyOnly || useInstrumental)) {
                    bool bAborted = false;
                    std::string bErr;
                    if (!runBarrier(
                            opts, HeadlessBarrierKind::SelfTestLoad, -1, boardSn,
                            "Closed-loop verification: confirm DMM unplugged and load switches (" +
                                effectiveStation.swLoad0 + "/" + effectiveStation.swLoad1 + ") set ON.",
                            in, out, syncAbort, bAborted, bErr)) {
                        abortedRun = bAborted || syncAbort();
                        failures.push_back("Load-switch barrier aborted: " + bErr);
                        proceedSelfTest = false;
                    }
                }

                if (proceedSelfTest) {
                    ClosedLoopSelfTestConfig scfg;
                    scfg.isHvb = isHvb;
                    scfg.instrumentalMode = isHvb && opts.verifyLoadsEnabled && (opts.verifyOnly || useInstrumental);
                    scfg.channels = effectiveChs;
                    for (int ch : effectiveChs) {
                        auto it = afterCal.find(ch);
                        if (it != afterCal.end()) scfg.expectedCal[ch] = it->second;
                    }
                    scfg.loadOhmsPerChannel = loadOhmsPerCh;
                    scfg.verifyVoltagesV = opts.verifyVoltagesV;
                    scfg.maxCurrentRelError = opts.verifyTolPct / 100.0;
                    scfg.skipSoftReboot = opts.skipSoftReboot || opts.verifyOnly;
                    scfg.onTriggerReboot = opts.onTriggerReboot;
                    auto origOnNormalStep = opts.onNormalStep;
                    scfg.onNormalStep = [&syncAbort, origOnNormalStep](int ch, double targetV) {
                        if (origOnNormalStep) origOnNormalStep(ch, targetV);
                        (void)syncAbort();
                    };
                    scfg.onStage = [&out, &syncAbort](const std::string& stage, const std::string& detail) {
                        (void)syncAbort();
                        out << "  [" << stage << "] " << detail << "\n";
                        out.flush();
                    };
                    selfTestReport = runClosedLoopSelfTest(session, scfg, activeAbortPtr);
                    if (selfTestReport.aborted || syncAbort()) {
                        abortedRun = true;
                    }
                }
            }
        }
    }

    closeDmm();
    disconnectOwnedBus();

    // 7. Build certificate, export PDF/JSON/ledger
    const bool certSelfTestSkipped = opts.skipSelfTest && !opts.verifyOnly;
    const bool certVerifyLoads = isHvb && opts.verifyLoadsEnabled && (opts.verifyOnly || useInstrumental);
    const std::vector<int>* selChPtr =
        (isHvb && !opts.channels.empty()) ? &effectiveChs : nullptr;

    CalCertificateRecord cert = buildCertificateFromRun(
        effectiveStation, sys, boardSn, useInstrumental || (opts.verifyOnly && isHvb && opts.verifyLoadsEnabled),
        dmmIdn, beforeCal, afterCal, pointsPerCh, maxResPerCh,
        lvbResults, selfTestReport, failures,
        selChPtr, certSelfTestSkipped, certVerifyLoads, abortedRun);

    CalExportOutcome expOut;
    if (!opts.noReport) {
        PdfWriterReportExporter exporter;
        CalExportOptions eopts;
        eopts.outputDir = effectiveStation.reportDir;
        eopts.explicitPdfPath = opts.explicitPdfPath;
        eopts.fontRegularPath = effectiveStation.fontRegularPath;
        eopts.fontBoldPath = effectiveStation.fontBoldPath;
        eopts.fontRegularIndex = effectiveStation.fontRegularIndex;
        eopts.fontBoldIndex = effectiveStation.fontBoldIndex;
        expOut = exporter.exportReport(cert, eopts);
        if (expOut.pdfGenerated) {
            out << "Exported PDF  : " << expOut.pdfPath << "\n";
        } else if (expOut.usedFallbackMd) {
            out << "Fallback MD   : " << expOut.fallbackMdPath << "\n";
        } else {
            err << "WARNING: Report export failed: " << expOut.warningOrError << "\n";
        }
        if (!expOut.jsonPath.empty()) {
            out << "Companion JSON: " << expOut.jsonPath << "\n";
        }
    }

    if (!opts.noLedger) {
        const std::string ledgerFile = (fs::path(effectiveStation.reportDir) / "batch_ledger.csv").string();
        std::string ledgerErr;
        if (appendBatchLedgerCsv(ledgerFile, makeLedgerRowFromCert(cert, expOut, sys), &ledgerErr)) {
            out << "Ledger CSV    : " << ledgerFile << "\n";
        } else {
            err << "WARNING: Ledger CSV append failed: " << ledgerErr << "\n";
        }
    }

    if (cert.overallPass && opts.saveStationConfig && !opts.stationConfigPath.empty()) {
        CalStationConfig updated = effectiveStation;
        updated.syncSnFromInput(boardSn);
        (void)updated.advanceAndFormatNextSn();
        std::string saveErr;
        if (!saveCalStationConfig(opts.stationConfigPath, updated, &saveErr)) {
            err << "WARNING: Failed saving station config: " << saveErr << "\n";
        }
    }

    out << "Verdict       : " << (cert.overallPass ? "PASS" : (abortedRun ? "ABORTED" : "FAIL"))
        << " — " << cert.overallSummary << "\n";
    if (!cert.failureReasons.empty()) {
        for (const auto& r : cert.failureReasons) {
            err << "  Reason: " << r << "\n";
        }
    }
    out.flush();

    if (abortedRun) {
        return 130;
    }
    return cert.overallPass ? 0 : 1;
}

} // namespace psb::cal::app
