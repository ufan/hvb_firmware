// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "FactoryCommands.h"

#include "board_catalog.h"
#include "calibration_math.h"
#include "calibration_safety.h"
#include "register_map.h"
#include "tool_version.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

namespace psb::factory {

namespace {

void requireConnected(FactorySession& s, std::ostream& out, const std::function<void()>& fn) {
    if (!s.isConnected()) { out << "Error: not connected\n"; return; }
    std::lock_guard<std::mutex> lk(s.clientMutex());
    fn();
}

void requireCalChannel(FactorySession& s, std::ostream& out, const std::function<void()>& fn) {
    if (!s.isConnected()) { out << "Error: not connected\n"; return; }
    if (s.activeChannel() < 0) { out << "Error: no active channel (use 'cal ch <n>')\n"; return; }
    std::lock_guard<std::mutex> lk(s.clientMutex());
    fn();
}

// Returns the parsed interval in ms, or -1 if str isn't a valid interval.
int parseIntervalMs(const std::string& str) {
    if (str.empty()) return 1000;
    try {
        if (str.size() > 2 && str.substr(str.size() - 2) == "ms") {
            return std::stoi(str.substr(0, str.size() - 2));
        }
        if (str.back() == 's') {
            return static_cast<int>(std::stod(str.substr(0, str.size() - 1)) * 1000);
        }
        return static_cast<int>(std::stod(str) * 1000);
    } catch (const std::exception&) {
        return -1;
    }
}

void runSweepCommand(FactorySession& session,
                     std::ostream& out,
                     int dacMin,
                     int dacMax,
                     int step,
                     int settleMs) {
    requireCalChannel(session, out, [&] {
        const int ch = session.activeChannel();
        const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
        if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
            out << "Error: CH" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent)\n";
            return;
        }

        psb::cal::CalibrationSweepConfig cfg;
        cfg.dacMin = dacMin;
        cfg.dacMax = dacMax;
        cfg.stepSize = step;
        cfg.settlementMs = settleMs;
        cfg.cooldownMs = session.sweepCooldownMs();
        cfg.safeRampDownStepDac = session.safeRampStepDac();
        cfg.safeRampDownIntervalMs = session.safeRampIntervalMs();

        const auto outcome = psb::cal::runCalibrationSweep(
            session.session(),
            ch,
            cfg,
            nullptr,
            [&](const psb::cal::SweepProgress& p) {
                out << "  [" << (p.stepIndex + 1) << "/" << p.totalSteps << "]"
                    << " DAC=" << p.dacCode
                    << " adc_v=" << p.adcV
                    << " adc_i=" << p.adcI << "\n";
            });

        session.setTrackedDacCode(ch, 0);

        if (!outcome.ok) {
            out << "Error: " << (outcome.error.empty() ? "calibration sweep failed" : outcome.error) << "\n";
            return;
        }

        session.setSweepPoints(ch, outcome.points);
        out << "CH" << ch << " sweep complete: " << outcome.points.size() << " point(s)\n";
    });
}

psb::cal::LinearFitResult computeSweepAxisFit(const std::vector<psb::cal::CalibrationPoint>& points,
                                              bool voltageAxis) {
    std::vector<double> xs;
    std::vector<double> ys;
    xs.reserve(points.size());
    ys.reserve(points.size());
    for (const auto& pt : points) {
        xs.push_back(static_cast<double>(pt.dacCode));
        ys.push_back(static_cast<double>(voltageAxis ? pt.adcV : pt.adcI));
    }
    return psb::cal::computeLinearFit(xs, ys);
}

double computeAxisSpan(const std::vector<psb::cal::CalibrationPoint>& points, bool voltageAxis) {
    if (points.empty()) {
        return 0.0;
    }
    double minVal = static_cast<double>(voltageAxis ? points[0].adcV : points[0].adcI);
    double maxVal = minVal;
    for (const auto& pt : points) {
        const double v = static_cast<double>(voltageAxis ? pt.adcV : pt.adcI);
        minVal = std::min(minVal, v);
        maxVal = std::max(maxVal, v);
    }
    return maxVal - minVal;
}

void printAxisFit(std::ostream& out,
                  int ch,
                  const char* axisLabel,
                  const char* coeffType,
                  const psb::cal::LinearFitResult& fit) {
    if (!fit.valid) {
        out << "CH" << ch << " " << axisLabel << " fit: INVALID\n";
        return;
    }
    out << std::fixed << std::setprecision(6)
        << "CH" << ch << " " << axisLabel << " fit:"
        << " slope=" << fit.slope
        << std::setprecision(3)
        << " intercept=" << fit.intercept
        << std::setprecision(6)
        << " R2=" << fit.r2
        << std::setprecision(3)
        << " maxResidual=" << fit.maxAbsResidual
        << " rmsResidual=" << fit.rmsResidual
        << " points=" << fit.pointCount << "\n";

    const auto regs = psb::cal::encodeAxisWithAutoExp(fit);
    if (regs.valid) {
        out << "  suggested coeff: cal coeff " << coeffType << " "
            << regs.k << " " << regs.b << " " << regs.kExp << "\n";
    }
}

void runFitCommand(FactorySession& session, std::ostream& out, const std::string& axisArg) {
    requireCalChannel(session, out, [&] {
        const int ch = session.activeChannel();
        const auto& points = session.sweepPoints(ch);
        if (points.size() < 2) {
            out << "Error: no sweep data for CH" << ch
                << " (run 'cal sweep <dacMin> <dacMax> <step>' first)\n";
            return;
        }

        const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
        bool wantV = false;
        bool wantI = false;
        if (axisArg.empty() || axisArg == "all") {
            wantV = (caps & CH_CAP_VOLTAGE_MEASUREMENT) != 0;
            wantI = (caps & CH_CAP_CURRENT_MEASUREMENT) != 0;
        } else if (axisArg == "v" || axisArg == "meas-v") {
            if (!(caps & CH_CAP_VOLTAGE_MEASUREMENT)) {
                out << "Error: CH" << ch << " has no voltage measurement\n";
                return;
            }
            wantV = true;
        } else if (axisArg == "i" || axisArg == "meas-i") {
            if (!(caps & CH_CAP_CURRENT_MEASUREMENT)) {
                out << "Error: CH" << ch << " has no current measurement\n";
                return;
            }
            wantI = true;
        } else {
            out << "Error: axis must be meas-v|meas-i|all\n";
            return;
        }

        if (!wantV && !wantI) {
            out << "CH" << ch << " has no ADC measurement capability to fit\n";
            return;
        }

        if (wantV) {
            const auto fitV = computeSweepAxisFit(points, true);
            session.setMeasVFit(ch, fitV);
            printAxisFit(out, ch, "meas-v", "meas-v", fitV);
        }
        if (wantI) {
            const auto fitI = computeSweepAxisFit(points, false);
            session.setMeasIFit(ch, fitI);
            printAxisFit(out, ch, "meas-i", "meas-i", fitI);
        }
    });
}

void runVerifyCommand(FactorySession& session,
                      std::ostream& out,
                      std::optional<double> maxResidualOpt,
                      double minR2) {
    requireCalChannel(session, out, [&] {
        const int ch = session.activeChannel();
        const auto& points = session.sweepPoints(ch);
        if (points.size() < 2) {
            out << "Error: no sweep data for CH" << ch
                << " (run 'cal sweep <dacMin> <dacMax> <step>' first)\n";
            return;
        }

        const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
        const bool hasV = (caps & CH_CAP_VOLTAGE_MEASUREMENT) != 0;
        const bool hasI = (caps & CH_CAP_CURRENT_MEASUREMENT) != 0;
        if (!hasV && !hasI) {
            out << "CH" << ch << " has no ADC measurement capability to verify\n";
            return;
        }

        bool allPass = true;
        auto checkAxis = [&](const char* label,
                             bool voltageAxis,
                             const std::optional<psb::cal::LinearFitResult>& cached) {
            psb::cal::LinearFitResult fit = cached.has_value()
                ? *cached
                : computeSweepAxisFit(points, voltageAxis);
            if (voltageAxis) {
                session.setMeasVFit(ch, fit);
            } else {
                session.setMeasIFit(ch, fit);
            }

            const double tol = maxResidualOpt.has_value()
                ? *maxResidualOpt
                : std::max(10.0, 0.01 * computeAxisSpan(points, voltageAxis));
            const bool pass = psb::cal::verifyFitResiduals(fit, tol, minR2);
            allPass = allPass && pass;

            out << std::fixed << std::setprecision(6)
                << "CH" << ch << " " << label << " verify: " << (pass ? "PASS" : "FAIL")
                << " (R2=" << fit.r2 << " min=" << minR2
                << std::setprecision(3)
                << ", maxResidual=" << fit.maxAbsResidual << " <= " << tol
                << ", points=" << fit.pointCount << ")\n";
        };

        if (hasV) {
            checkAxis("meas-v", true, session.measVFit(ch));
        }
        if (hasI) {
            checkAxis("meas-i", false, session.measIFit(ch));
        }

        out << "CH" << ch << " verification " << (allPass ? "PASS" : "FAIL") << "\n";
    });
}

} // namespace

std::unique_ptr<cli::Menu> buildRootMenu(FactorySession& session, const std::string& toolLabel) {
    auto root = std::make_unique<cli::Menu>("factory");

    root->Insert("info",
        [&session, toolLabel](std::ostream& out) {
            requireConnected(session, out, [&] {
                auto info = session.session().readSystemInfo();
                out << "Tool:     " << toolLabel << " " << TOOL_VERSION_STRING << "\n"
                    << "Protocol: " << info.protoMajor << "." << info.protoMinor << "\n"
                    << "Variant:  " << psb::catalog::variantName(info.variantId) << " ("
                        << psb::catalog::variantFamily(info.variantId) << ", "
                        << psb::catalog::hwRevisionLabel(info.boardHwRevision) << ")\n"
                    << "FW:       " << psb::reg::formatFwVersion(info.fwVersion) << "\n"
                    << "Channels: " << info.supportedChannels << "\n"
                    << "Mode:     " << opModeName(info.activeOpMode) << "\n"
                    << "Uptime:   " << info.uptimeSec << " s\n"
                    << "Temp:     " << (info.boardTempRaw * 0.1) << " C\n"
                    << "Cap:      0x" << std::hex << info.sysCapFlags << std::dec
                    << (info.sysCapFlags & SysCap::CALIBRATION_MODE ? " [Cal]" : " [No Cal]") << "\n";
            });
        },
        "Device info");

    // ---- Active-channel selection (shared by cal and verification commands) ----
    root->Insert("ch",
        [&session](std::ostream& out, int ch) {
            if (!session.isConnected()) { out << "Error: not connected\n"; return; }
            int nCh = 0;
            {
                std::lock_guard<std::mutex> lk(session.clientMutex());
                nCh = session.session().readSystemInfo().supportedChannels;
            }
            if (ch < 0 || ch >= nCh) {
                out << "Error: channel must be 0-" << (nCh - 1) << "\n"; return;
            }
            session.setActiveChannel(ch);
            out << "Active channel: " << ch << "\n";
        },
        "Select active channel", {"ch"});

    // ---- Post-calibration verification commands ----
    root->Insert("target",
        [&session](std::ostream& out, double v) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                    out << "Error: CH" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent) — "
                        << "use 'enable-cfg <0|1>' for a fixed-voltage channel instead\n";
                    return;
                }
                const auto raw = reg::voltageFromV(v, session.session().voltageUnitExp());
                if (session.session().writeConfiguredTargetVoltage(ch, raw))
                    out << "CH" << ch << " target = " << v << " V  (raw=" << raw << ")\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Set target voltage on active channel (V) — DAC channels only", {"V"});

    root->Insert("enable-cfg",
        [&session](std::ostream& out, int value) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                if (caps & CH_CAP_RAW_OUTPUT_DRIVE) {
                    out << "Error: CH" << ch << " has a DAC (CH_CAP_RAW_OUTPUT_DRIVE) — "
                        << "use 'target <V>' instead\n";
                    return;
                }
                if (!(caps & CH_CAP_OUTPUT_ENABLE)) {
                    out << "Error: CH" << ch << " is locked always-on "
                        << "(CH_CAP_OUTPUT_ENABLE absent) — startup state can't be changed\n";
                    return;
                }
                if (session.session().writeOutputEnabled(ch, value != 0))
                    out << "CH" << ch << " startup/AUTOMATIC-mode state = " << (value ? "on" : "off") << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Set startup/AUTOMATIC-mode desired on/off (0|1) on active channel — fixed-voltage channels only", {"0|1"});

    root->Insert("output",
        [&session](std::ostream& out, const std::string& action) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                OutputAction act;
                if      (action == "on"    || action == "enable")  act = OutputAction::Enable;
                else if (action == "off"   || action == "disable") act = OutputAction::DisableGraceful;
                else if (action == "immed")                        act = OutputAction::DisableImmediate;
                else if (action == "zero")                         act = OutputAction::ForceOutputZero;
                else { out << "Error: action must be on|off|immed|zero\n"; return; }
                if (act != OutputAction::Enable) {
                    const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                    if (!(caps & CH_CAP_OUTPUT_ENABLE))
                        out << "Warning: CH" << ch << " is locked always-on "
                            << "(CH_CAP_OUTPUT_ENABLE absent) — disable will likely be rejected\n";
                }
                if (session.session().sendOutputAction(ch, act))
                    out << "CH" << ch << " output " << action << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Output action on active channel", {"on|off|immed|zero"});

    root->Insert("fault",
        [&session](std::ostream& out, const std::string& action) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                ChannelFaultCommand cmd;
                if      (action == "clear")         cmd = ChannelFaultCommand::ClearActiveFaultBlock;
                else if (action == "clear-history") cmd = ChannelFaultCommand::ClearFaultHistory;
                else { out << "Error: action must be clear|clear-history\n"; return; }
                if (session.session().sendChannelFaultCommand(ch, cmd))
                    out << "CH" << ch << " fault " << action << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Clear fault on active channel", {"clear|clear-history"});

    root->Insert("measure",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const auto ci = session.session().readChannelInfo(ch);
                const int16_t vExp = session.session().voltageUnitExp();
                const int16_t iExp = session.session().currentUnitExp();
                const double vMeas = reg::voltageToV(ci.voltageRaw, vExp);
                const double iMeas = reg::currentToA(ci.currentRaw, iExp);
                const int vDec = (vExp <= -3) ? 3 : 1;
                out << "CH" << ch << ":\n"
                    << "  Vmeas:  " << std::fixed << std::setprecision(vDec)
                    << vMeas << " V  (raw=" << ci.voltageRaw;
                if (ci.hasRawAdcVoltage) {
                    out << ", 24-bit=" << ci.rawAdcVoltage;
                }
                out << ")\n"
                    << "  Imeas:  " << reg::formatAmpsAuto(iMeas)
                    << "  (raw=" << ci.currentRaw;
                if (ci.hasRawAdcCurrent) {
                    out << ", 24-bit=" << ci.rawAdcCurrent;
                }
                out << ")\n"
                    << "  Target: " << std::fixed << std::setprecision(vDec)
                    << reg::voltageToV(ci.operationalTargetVoltageRaw, vExp) << " V\n"
                    << "  Status: 0x" << std::hex << ci.status << std::dec
                    << ((ci.status & 0x0002) ? " [ON]" : " [OFF]")
                    << (ci.activeFault ? " FAULT" : "") << "\n";
            });
        },
        "Read measurements from active channel");

    // ---- System submenu ----
    auto sysMenu = std::make_unique<cli::Menu>("sys");

    sysMenu->Insert("status",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                const auto si = session.session().readSystemInfo();
                out << "Mode: " << opModeName(si.activeOpMode)
                    << "  Channels: " << si.supportedChannels
                    << "  Uptime: " << si.uptimeSec << " s\n";
                const int vDec = (si.voltageUnitExp <= -3) ? 3 : 1;
                for (int ch = 0; ch < si.supportedChannels; ++ch) {
                    const auto ci = session.session().readChannelInfo(ch);
                    const double vMeas = reg::voltageToV(ci.voltageRaw, si.voltageUnitExp);
                    const double iMeas = reg::currentToA(ci.currentRaw, si.currentUnitExp);
                    out << "  CH" << ch
                        << "  V=" << std::fixed << std::setprecision(vDec)
                        << vMeas << "V"
                        << "  I=" << reg::formatAmpsAuto(iMeas)
                        << "  tgt=" << std::fixed << std::setprecision(vDec)
                        << reg::voltageToV(ci.operationalTargetVoltageRaw, si.voltageUnitExp) << "V"
                        << "  status=0x" << std::hex << ci.status << std::dec
                        << (ci.activeFault ? " FAULT" : "") << "\n";
                }
            });
        },
        "System + per-channel status overview");

    sysMenu->Insert("mode",
        [&session](std::ostream& out, const std::string& m) {
            requireConnected(session, out, [&] {
                OpMode mode;
                if      (m == "normal") mode = OpMode::Normal;
                else if (m == "auto")   mode = OpMode::Automatic;
                else { out << "Error: mode must be normal|auto\n"; return; }
                if (session.session().writeOperatingMode(mode))
                    out << "Mode -> " << m << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Set operating mode", {"normal|auto"});

    sysMenu->Insert("save",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                if (session.session().sendParamAction(-1, ParamAction::Save))
                    out << "Configuration saved to NVS\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Save all configuration to NVS");

    sysMenu->Insert("load",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                if (session.session().sendParamAction(-1, ParamAction::Load))
                    out << "Configuration loaded from NVS\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Load configuration from NVS");

    sysMenu->Insert("factory-reset",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                if (session.session().sendParamAction(-1, ParamAction::FactoryReset))
                    out << "Factory reset applied\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Apply factory defaults");

    sysMenu->Insert("reset",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                out << "Sending software reset...\n";
                session.session().sendParamAction(-1, ParamAction::SoftwareReset);
                session.disconnect();
                out << "Disconnected. Restart the tool once the device has rebooted.\n";
            });
        },
        "Software reset and disconnect");

    root->Insert(std::move(sysMenu));

    // ---- Calibration submenu ----
    auto calMenu = std::make_unique<cli::Menu>("cal");

    calMenu->Insert("unlock",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                std::string err;
                if (!psb::cal::unlockAndEnterCalibration(session.session(), &err)) {
                    out << "Error: " << err << "\n";
                    return;
                }
                out << "Calibration session started\n"
                    << "  ch <n>          select active channel\n"
                    << "  enable          enable cal output\n"
                    << "  dac <code>      set raw DAC code\n"
                    << "  sample          sample ADC (reads + displays result)\n"
                    << "  sweep <min> <max> <step> [settleMs]  stepped DAC sweep\n"
                    << "  fit [axis]      linear OLS fit from last sweep\n"
                    << "  verify [maxRes] [minR2]              verify fit residuals\n"
                    << "  coeff out|meas-v|meas-i <k> <b>      set coefficients\n"
                    << "  commit          save coefficients to NVS\n"
                    << "  exit-cal        safe ramp-down and end session\n";
            });
        },
        "Unlock + enter calibration mode (atomic)");

    calMenu->Insert("exit-cal",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                const auto si = session.session().readSystemInfo();
                (void)psb::cal::safeAllCalibrationChannels(
                    session.session(),
                    si.supportedChannels,
                    session.safeRampStepDac(),
                    session.safeRampIntervalMs());
                session.clearAllTrackedDacCodes();
                if (session.session().exitCalibrationMode())
                    out << "Exited calibration mode\n";
                else
                    out << "Error: " << session.lastError() << "\n";
            });
        },
        "Safely ramp down all DAC channels and exit Calibration Mode");

    calMenu->Insert("status",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                const auto si = session.session().readSystemInfo();
                out << "Mode: " << opModeName(si.activeOpMode)
                    << "  Channels: " << si.supportedChannels << "\n";
                for (int ch = 0; ch < si.supportedChannels; ++ch) {
                    const auto snap = session.session().readCalibrationSnapshot(ch);
                    out << "  CH" << ch
                        << " out=" << (snap.outputEnabled ? "ON" : "OFF")
                        << " dac=" << snap.rawDacCode
                        << " adc_v=" << snap.rawAdcVoltage
                        << " adc_i=" << snap.rawAdcCurrent << "\n";
                }
            });
        },
        "Show calibration status");

    calMenu->Insert("safe",
        [&session](std::ostream& out) {
            requireConnected(session, out, [&] {
                const auto si = session.session().readSystemInfo();
                const int n = psb::cal::safeAllCalibrationChannels(
                    session.session(),
                    si.supportedChannels,
                    session.safeRampStepDac(),
                    session.safeRampIntervalMs());
                session.clearAllTrackedDacCodes();
                out << n << " DAC channel(s) disabled and zeroed\n";
            });
        },
        "Safely ramp down and disable all cal outputs (DAC channels only)");

    calMenu->Insert("ch",
        [&session](std::ostream& out, int ch) {
            if (!session.isConnected()) { out << "Error: not connected\n"; return; }
            int nCh = 0;
            {
                std::lock_guard<std::mutex> lk(session.clientMutex());
                nCh = session.session().readSystemInfo().supportedChannels;
            }
            if (ch < 0 || ch >= nCh) {
                out << "Error: channel must be 0-" << (nCh - 1) << "\n"; return;
            }
            session.setActiveChannel(ch);
            out << "Active channel: " << ch << "\n";
        },
        "Select active channel", {"ch"});

    calMenu->Insert("enable",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                    out << "Error: CH" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent) — nothing to calibrate here\n";
                    return;
                }
                if (session.session().writeCalibrationOutputEnable(ch, true))
                    out << "CH" << ch << " calibration output enabled\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Enable calibration output on active channel (DAC channels only)");

    calMenu->Insert("disable",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                    out << "Error: CH" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent) — nothing to disable here\n";
                    return;
                }
                const auto snap = session.session().readCalibrationSnapshot(ch);
                const uint16_t startDac = std::max(session.trackedDacCode(ch), snap.rawDacCode);
                std::string err;
                const bool ok = psb::cal::safeRampDownDac(
                    session.session(),
                    ch,
                    startDac,
                    session.safeRampStepDac(),
                    session.safeRampIntervalMs(),
                    &err);
                session.setTrackedDacCode(ch, 0);
                if (ok) {
                    out << "CH" << ch << " calibration output disabled, DAC zeroed\n";
                } else {
                    out << "Error: " << (err.empty() ? session.lastError() : err) << "\n";
                }
            });
        },
        "Safely ramp down DAC to zero and disable calibration output (DAC channels only)");

    calMenu->Insert("dac",
        [&session](std::ostream& out, int code) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                    out << "Error: CH" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent)\n";
                    return;
                }
                if (code < 0 || code > 65535) { out << "Error: DAC code must be 0-65535\n"; return; }
                const uint16_t dacCode = static_cast<uint16_t>(code);
                if (session.session().writeRawDacCode(ch, dacCode)) {
                    session.setTrackedDacCode(ch, dacCode);
                    out << "CH" << ch << " DAC = " << code << "\n";
                } else {
                    out << "Error: " << session.lastError() << "\n";
                }
            });
        },
        "Write raw DAC code (DAC channels only)", {"code"});

    calMenu->Insert("sample",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                if (!session.session().sendCalibrationSampleCommand(ch)) {
                    out << "Error: " << session.lastError() << "\n"; return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                const auto snap = session.session().readCalibrationSnapshot(ch);
                out << "CH" << ch << " sample:\n"
                    << "  dac=" << snap.rawDacCode << "\n"
                    << "  adc_v=" << snap.rawAdcVoltage << "\n"
                    << "  adc_i=" << snap.rawAdcCurrent << "\n";
            });
        },
        "Sample ADC and display raw result");

    calMenu->Insert("read",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const auto snap = session.session().readCalibrationSnapshot(ch);
                out << "CH" << ch << " snapshot:\n"
                    << "  Output:    " << (snap.outputEnabled ? "ON" : "OFF") << "\n"
                    << "  DAC code:  " << snap.rawDacCode << "\n"
                    << "  ADC V:     " << snap.rawAdcVoltage << "\n"
                    << "  ADC I:     " << snap.rawAdcCurrent << "\n";
            });
        },
        "Read calibration snapshot");

    calMenu->Insert("sweep",
        [&session](std::ostream& out, int dacMin, int dacMax, int step) {
            runSweepCommand(session, out, dacMin, dacMax, step, session.defaultSweepSettleMs());
        },
        "Run stepped DAC calibration sweep with safe ramp-down", {"dacMin", "dacMax", "step"});

    calMenu->Insert("sweep",
        [&session](std::ostream& out, int dacMin, int dacMax, int step, int settleMs) {
            runSweepCommand(session, out, dacMin, dacMax, step, settleMs);
        },
        "Run stepped DAC calibration sweep with explicit settle time (ms)",
        {"dacMin", "dacMax", "step", "settleMs"});

    calMenu->Insert("fit",
        [&session](std::ostream& out) {
            runFitCommand(session, out, {});
        },
        "Compute OLS linear fit from last sweep for active channel");

    calMenu->Insert("fit",
        [&session](std::ostream& out, const std::string& axis) {
            runFitCommand(session, out, axis);
        },
        "Compute OLS linear fit for a specific axis (meas-v|meas-i|all)", {"axis"});

    calMenu->Insert("verify",
        [&session](std::ostream& out) {
            runVerifyCommand(session, out, std::nullopt, 0.99);
        },
        "Verify fit residuals and R^2 from last sweep");

    calMenu->Insert("verify",
        [&session](std::ostream& out, double maxResidual) {
            runVerifyCommand(session, out, maxResidual, 0.99);
        },
        "Verify fit residuals against maxResidual (min R^2 0.99)", {"maxResidual"});

    calMenu->Insert("verify",
        [&session](std::ostream& out, double maxResidual, double minR2) {
            runVerifyCommand(session, out, maxResidual, minR2);
        },
        "Verify fit residuals against maxResidual and minR2", {"maxResidual", "minR2"});

    calMenu->Insert("commit",
        [&session](std::ostream& out) {
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                if (session.session().sendCalibrationCommitCommand(ch))
                    out << "CH" << ch << " coefficients committed\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Commit calibration coefficients for active channel");

    calMenu->Insert("coeff",
        [&session](std::ostream& out, const std::string& type, double k, double b) {
            requireCalChannel(session, out, [&] {
                if (k < 1 || k > 999999999.0) { out << "Error: k must be 1..999999999\n"; return; }
                if (b < static_cast<double>(INT32_MIN) || b > static_cast<double>(INT32_MAX)) {
                    out << "Error: b must fit int32\n"; return;
                }
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                const auto kRaw = static_cast<uint32_t>(std::llround(k));
                const auto bRaw = static_cast<int32_t>(std::llround(b));
                bool ok = false;
                if (type == "out") {
                    if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                        out << "Error: CH" << ch << " has no DAC — 'out' coefficients don't apply\n"; return;
                    }
                    ok = session.session().writeCalibrationOutput(ch, kRaw, bRaw);
                } else if (type == "meas-v") {
                    if (!(caps & CH_CAP_VOLTAGE_MEASUREMENT)) {
                        out << "Error: CH" << ch << " has no voltage measurement\n"; return;
                    }
                    ok = session.session().writeCalibrationMeasV(ch, kRaw, bRaw);
                } else if (type == "meas-i") {
                    if (!(caps & CH_CAP_CURRENT_MEASUREMENT)) {
                        out << "Error: CH" << ch << " has no current measurement\n"; return;
                    }
                    ok = session.session().writeCalibrationMeasI(ch, kRaw, bRaw);
                } else { out << "Error: type must be out|meas-v|meas-i\n"; return; }
                if (ok) out << "CH" << ch << " " << type << " K=" << kRaw << " B=" << bRaw << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Write calibration coefficients", {"out|meas-v|meas-i", "k", "b"});

    calMenu->Insert("coeff",
        [&session](std::ostream& out, const std::string& type, double k, double b, int exp) {
            requireCalChannel(session, out, [&] {
                if (k < 1 || k > 999999999.0) { out << "Error: k must be 1..999999999\n"; return; }
                if (b < static_cast<double>(INT32_MIN) || b > static_cast<double>(INT32_MAX)) {
                    out << "Error: b must fit int32\n"; return;
                }
                if (exp < -12 || exp > 4) { out << "Error: exp must be -12..4\n"; return; }
                const int ch = session.activeChannel();
                const uint16_t caps = session.session().readChannelInfo(ch).chCapFlags;
                const auto kRaw = static_cast<uint32_t>(std::llround(k));
                const auto bRaw = static_cast<int32_t>(std::llround(b));
                const auto expRaw = static_cast<int16_t>(exp);
                bool ok = false;
                if (type == "out") {
                    if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
                        out << "Error: CH" << ch << " has no DAC — 'out' coefficients don't apply\n"; return;
                    }
                    ok = session.session().writeCalibrationOutput(ch, kRaw, bRaw) &&
                         session.session().writeCalibrationOutputExp(ch, expRaw);
                } else if (type == "meas-v") {
                    if (!(caps & CH_CAP_VOLTAGE_MEASUREMENT)) {
                        out << "Error: CH" << ch << " has no voltage measurement\n"; return;
                    }
                    ok = session.session().writeCalibrationMeasV(ch, kRaw, bRaw) &&
                         session.session().writeCalibrationMeasVExp(ch, expRaw);
                } else if (type == "meas-i") {
                    if (!(caps & CH_CAP_CURRENT_MEASUREMENT)) {
                        out << "Error: CH" << ch << " has no current measurement\n"; return;
                    }
                    ok = session.session().writeCalibrationMeasI(ch, kRaw, bRaw) &&
                         session.session().writeCalibrationMeasIExp(ch, expRaw);
                } else { out << "Error: type must be out|meas-v|meas-i\n"; return; }
                if (ok) out << "CH" << ch << " " << type << " K=" << kRaw << " Exp=" << expRaw
                            << " B=" << bRaw << "\n";
                else out << "Error: " << session.lastError() << "\n";
            });
        },
        "Write calibration coefficients with decimal exponent (gain = k*10^exp)",
        {"out|meas-v|meas-i", "k", "b", "exp"});

    calMenu->Insert("coeff",
        [&session](std::ostream& out, const std::string& subcmd) {
            if (subcmd != "show") { out << "Usage: coeff show | coeff <type> <k> <b> [exp]\n"; return; }
            requireCalChannel(session, out, [&] {
                const int ch = session.activeChannel();
                const auto cal = session.session().readChannelCalConfig(ch);
                out << "CH" << ch << " coefficients:\n"
                    << "  Output:  K=" << cal.outCalK << " Exp=" << cal.outCalKExp
                    << " B=" << cal.outCalB << "\n"
                    << "  Meas V:  K=" << cal.measVCalK << " Exp=" << cal.measVCalKExp
                    << " B=" << cal.measVCalB << "\n"
                    << "  Meas I:  K=" << cal.measICalK << " Exp=" << cal.measICalKExp
                    << " B=" << cal.measICalB << "\n";
            });
        },
        "Show current coefficients", {"show"});

    calMenu->Insert("watch",
        [&session](std::ostream& out, const std::string& mode) {
            requireCalChannel(session, out, [&] {
                WatchMode wm = WatchMode::Off;
                if (mode == "adc") wm = WatchMode::Adc;
                else if (mode == "measure") wm = WatchMode::Measure;
                else if (mode == "status") wm = WatchMode::Status;
                else if (mode == "all") wm = WatchMode::All;
                else { out << "Error: mode must be adc|measure|status|all\n"; return; }
                out << "Watch " << mode << " (1s)\n";
                session.runWatch(wm, 1000, out);
            });
        },
        "Run periodic watch until any key is pressed", {"adc|measure|status|all"});

    calMenu->Insert("watch",
        [&session](std::ostream& out, const std::string& mode, const std::string& interval) {
            requireCalChannel(session, out, [&] {
                WatchMode wm = WatchMode::Off;
                if (mode == "adc") wm = WatchMode::Adc;
                else if (mode == "measure") wm = WatchMode::Measure;
                else if (mode == "status") wm = WatchMode::Status;
                else if (mode == "all") wm = WatchMode::All;
                else { out << "Error: mode must be adc|measure|status|all\n"; return; }
                const int ms = parseIntervalMs(interval);
                if (ms <= 0) { out << "Error: invalid interval\n"; return; }
                out << "Watch " << mode << " (" << interval << ")\n";
                session.runWatch(wm, ms, out);
            });
        },
        "Run periodic watch with interval until any key is pressed", {"adc|measure|status|all", "interval"});

    root->Insert(std::move(calMenu));
    return root;
}

} // namespace psb::factory
