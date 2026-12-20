// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cal_run_assembly.h"

#include "board_catalog.h"
#include "register_map.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace psb::cal::app {

std::string formatDoubleFixed(double v, int prec) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(prec) << v;
    return oss.str();
}

std::string formatTimestampNow(std::string& displayOut,
                               std::string& compactOut,
                               std::string& dateOnlyOut,
                               std::string& isoOut) {
    const std::time_t t = std::time(nullptr);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &t);
#else
    localtime_r(&t, &tmBuf);
#endif
    char disp[32], comp[32], dateBuf[16], isoBuf[32];
    std::strftime(disp, sizeof(disp), "%Y-%m-%d %H:%M:%S", &tmBuf);
    std::strftime(comp, sizeof(comp), "%Y%m%d_%H%M%S", &tmBuf);
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &tmBuf);
    std::strftime(isoBuf, sizeof(isoBuf), "%Y-%m-%dT%H:%M:%S", &tmBuf);
    displayOut = disp;
    compactOut = comp;
    dateOnlyOut = dateBuf;
    isoOut = isoBuf;
    return displayOut;
}

std::string formatAmbientSummary(const psb::SystemInfo& sys) {
    std::ostringstream oss;
    bool hasAny = false;
    if ((sys.sysCapFlags & psb::SysCap::ENV_SENSOR) != 0) {
        oss << formatDoubleFixed(static_cast<double>(sys.boardTempRaw) * 0.1, 1) << " °C / "
            << formatDoubleFixed(static_cast<double>(sys.boardHumidityRaw) * 0.1, 1) << " %RH";
        hasAny = true;
    }
    if (sys.hasExtEnvValidData()) {
        if (hasAny) oss << " | 外设 ";
        if (auto tc = sys.extEnvTempC()) oss << formatDoubleFixed(*tc, 1) << " °C / ";
        if (auto rh = sys.extEnvHumidityPct()) oss << formatDoubleFixed(*rh, 1) << " %RH / ";
        if (auto hp = sys.extEnvPressureHpa()) oss << formatDoubleFixed(*hp, 1) << " hPa";
        hasAny = true;
    }
    return hasAny ? oss.str() : "未装配温湿度传感器 (N/A)";
}

CalCertificateRecord buildCertificateFromRun(
    const CalStationConfig& cfg,
    const psb::SystemInfo& sys,
    const std::string& boardSn,
    bool instrumentalMode,
    const std::string& dmmIdn,
    const std::map<int, ChannelCalTriplet>& beforeCal,
    const std::map<int, ChannelCalTriplet>& afterCal,
    const std::map<int, std::vector<HvbPointRecord>>& pointsPerCh,
    const std::map<int, double>& maxResPerCh,
    const std::vector<LvbZeroOffsetChannelResult>& lvbResults,
    const ClosedLoopSelfTestReport& selfTest,
    const std::vector<std::string>& extraFailures,
    const std::vector<int>* selectedChannels,
    bool selfTestSkipped,
    bool verifyLoadsEnabled,
    bool abortedRun) {

    CalCertificateRecord rec;
    std::string disp, comp, dateOnly, iso;
    formatTimestampNow(disp, comp, dateOnly, iso);
    rec.boardSn = boardSn;
    rec.timestampDisplay = disp;
    rec.timestampCompact = comp;
    rec.dateOnly = dateOnly;
    rec.isHvb = (sys.variantId != 2);
    rec.instrumentalMode = rec.isHvb && instrumentalMode;
    rec.boardLabel = psb::catalog::variantName(sys.variantId) + " (" +
                     psb::catalog::hwRevisionLabel(sys.boardHwRevision) + ")";
    rec.fwProtoLabel = "FW " + psb::reg::formatFwVersion(sys.fwVersion) + " (Proto " +
                       std::to_string(sys.protoMajor) + "." + std::to_string(sys.protoMinor) + ")";
    rec.fixtureId = rec.instrumentalMode ? cfg.fixtureId : (rec.isHvb ? "UNLOADED" : "LVB-OPEN-BENCH");
    rec.operatorId = cfg.operatorId.empty() ? "operator" : cfg.operatorId;
    rec.reviewerId = cfg.reviewerId;
    rec.dmmIdn = rec.instrumentalMode ? dmmIdn : "";
    rec.dmmUri = rec.instrumentalMode ? cfg.dmmUri : "manual";
    rec.ambientLabel = formatAmbientSummary(sys);
    rec.selfTest = selfTest;

    if (rec.isHvb) {
        if (rec.instrumentalMode) {
            rec.specCriteriaLabel = verifyLoadsEnabled
                                        ? "残差 ≤ ±5.0 V | 负载 1 GΩ / 2 GΩ | ±7%"
                                        : "残差 ≤ ±5.0 V | 空载正常模式复检 + NVS 回读";
        } else {
            rec.specCriteriaLabel = "空载线性度 ≤ ±5.0 V | NVS 回读校验";
        }
    } else {
        rec.specCriteriaLabel = "10通道继电器吸合空载 | ≤ ±50 mA | NVS 校验";
    }

    rec.failureReasons = extraFailures;
    if (!selfTest.error.empty() && extraFailures.empty()) {
        rec.failureReasons.push_back(selfTest.error);
    }
    for (const auto& m : selfTest.nvsMismatches) {
        rec.failureReasons.push_back(m);
    }
    for (const auto& chRes : selfTest.channelResults) {
        if (!chRes.pass && !chRes.detail.empty()) {
            rec.failureReasons.push_back("CH" + std::to_string(chRes.ch) + ": " + chRes.detail);
        }
    }

    if (rec.isHvb) {
        std::vector<int> chList;
        if (selectedChannels != nullptr && !selectedChannels->empty()) {
            chList = *selectedChannels;
        } else {
            const int nCh = std::max(1, std::min(2, sys.supportedChannels > 0 ? sys.supportedChannels : 2));
            for (int ch = 0; ch < nCh; ++ch) {
                chList.push_back(ch);
            }
        }
        for (int ch : chList) {
            HvbChannelCertSummary cs;
            cs.ch = ch;
            auto itB = beforeCal.find(ch);
            if (itB != beforeCal.end()) cs.beforeCal = itB->second;
            auto itA = afterCal.find(ch);
            if (itA != afterCal.end()) cs.afterCal = itA->second;
            else cs.afterCal = cs.beforeCal;

            auto itP = pointsPerCh.find(ch);
            if (itP != pointsPerCh.end()) cs.points = itP->second;
            auto itR = maxResPerCh.find(ch);
            if (itR != maxResPerCh.end()) cs.maxResidualV = itR->second;

            bool stFound = false;
            for (const auto& fc : selfTest.channelResults) {
                if (fc.ch == ch) {
                    stFound = true;
                    cs.channelPass = fc.pass;
                    if (!fc.points.empty()) {
                        const auto& lastPt = fc.points.back();
                        if (rec.instrumentalMode && verifyLoadsEnabled) {
                            const double nA = lastPt.measuredCurrentA * 1e9;
                            const double pct = lastPt.currentRelErr * 100.0;
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.1f nA (%+.2f%%)", nA, pct);
                            cs.loadVerifySummary = buf;
                        } else {
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.1f V (空载%s)",
                                          lastPt.measuredV, fc.pass ? "OK" : "FAIL");
                            cs.loadVerifySummary = buf;
                        }
                    } else {
                        cs.loadVerifySummary = fc.detail;
                    }
                    break;
                }
            }
            if (!stFound) {
                if (selfTestSkipped && extraFailures.empty() && !abortedRun && selfTest.nvsReadbackOk) {
                    cs.channelPass = true;
                    cs.loadVerifySummary = "已跳过闭环输出自检 (NVS OK)";
                } else {
                    cs.channelPass = false;
                    cs.loadVerifySummary = "未完成自检";
                }
            }
            rec.hvbChannels.push_back(std::move(cs));
        }
    } else {
        rec.lvbChannels = lvbResults;
        for (const auto& chRes : rec.lvbChannels) {
            bool found = false;
            double postMa = 0.0;
            bool pass = false;
            for (const auto& fc : selfTest.channelResults) {
                if (fc.ch == chRes.ch) {
                    found = true;
                    pass = fc.pass;
                    if (!fc.points.empty()) {
                        postMa = fc.points.front().measuredCurrentA * 1000.0;
                    }
                    break;
                }
            }
            if (!found) pass = chRes.committed && !chRes.skipped;
            rec.lvbPostVerifyCurrentMa.push_back(postMa);
            rec.lvbPostVerifyPass.push_back(pass);
        }
    }

    const bool hasAbortMsg = abortedRun || selfTest.aborted ||
                             (!extraFailures.empty() &&
                              (extraFailures.front().find("中止") != std::string::npos ||
                               extraFailures.front().find("Aborted") != std::string::npos ||
                               extraFailures.front().find("aborted") != std::string::npos));

    rec.overallPass = extraFailures.empty() && !abortedRun && !selfTest.aborted && selfTest.overallPass;
    if (rec.overallPass) {
        if (selfTestSkipped) {
            rec.overallSummary = "校准写入与 NVS 回读通过 (已跳过闭环输出自检)";
        } else if (rec.isHvb) {
            if (!rec.instrumentalMode || !verifyLoadsEnabled) {
                rec.overallSummary = "全部通过 (NVS 重启 + 空载复检)";
            } else {
                rec.overallSummary = "全部通过 (NVS 重启 + 负载验证)";
            }
        } else {
            rec.overallSummary = "全部通过 (NVS 重启 + 10CH 复检)";
        }
    } else if (hasAbortMsg) {
        if (!selfTest.safeDischargeOk) {
            rec.overallSummary = "已人工中止 (Aborted — ⚠ 安全放电未确认，请先确认 0 V!)";
        } else {
            rec.overallSummary = "已人工中止 (Aborted — 已安全降压至 0 V OFF)";
        }
    } else {
        rec.overallSummary = "不合格 (存在超差或故障项，请复测/维修)";
    }
    return rec;
}

BatchLedgerRow makeLedgerRowFromCert(const CalCertificateRecord& rec,
                                     const CalExportOutcome& exp,
                                     const psb::SystemInfo& sys) {
    BatchLedgerRow row;
    std::string disp, comp, dateOnly, iso;
    formatTimestampNow(disp, comp, dateOnly, iso);
    row.timestampIso = iso;
    row.boardSn = rec.boardSn;
    row.boardVariant = psb::catalog::variantName(sys.variantId);
    row.hwRevision = psb::catalog::hwRevisionLabel(sys.boardHwRevision);
    row.fwVersion = psb::reg::formatFwVersion(sys.fwVersion);
    row.protocolVersion = std::to_string(sys.protoMajor) + "." + std::to_string(sys.protoMinor);
    row.calMode = rec.instrumentalMode ? "仪器校准" : "自校准";
    row.operatorId = rec.operatorId;
    row.fixtureId = rec.fixtureId;
    row.dmmUri = rec.dmmUri;
    row.dmmIdn = rec.dmmIdn;
    row.ambientSummary = rec.ambientLabel;
    row.nvsCheckPass = rec.selfTest.nvsReadbackOk;
    row.functionalCheckPass = rec.selfTest.functionalOk;
    row.safeDischargePass = rec.selfTest.safeDischargeOk;

    if (rec.isHvb) {
        double maxRes = 0.0;
        std::string loads;
        for (size_t i = 0; i < rec.hvbChannels.size(); ++i) {
            maxRes = std::max(maxRes, rec.hvbChannels[i].maxResidualV);
            if (i > 0) loads += " | ";
            loads += "CH" + std::to_string(rec.hvbChannels[i].ch) + ":" + rec.hvbChannels[i].loadVerifySummary;
        }
        row.maxResidualOrOffset = "±" + formatDoubleFixed(maxRes, 3) + " V";
        row.loadErrorSummary = loads;
    } else {
        double maxOff = 0.0;
        for (const auto& c : rec.lvbChannels) {
            maxOff = std::max(maxOff, std::fabs(c.meanMa));
        }
        row.maxResidualOrOffset = formatDoubleFixed(maxOff, 1) + " mA";
        row.loadErrorSummary = rec.overallPass ? "10CH <=50mA" : "See reasons";
    }

    row.overallVerdict = rec.overallPass ? "PASS" : "FAIL";
    row.pdfPath = exp.pdfPath;
    row.jsonPath = exp.jsonPath;
    for (size_t i = 0; i < rec.failureReasons.size(); ++i) {
        if (i > 0) row.failureReason += "; ";
        row.failureReason += rec.failureReasons[i];
    }
    return row;
}

} // namespace psb::cal::app
