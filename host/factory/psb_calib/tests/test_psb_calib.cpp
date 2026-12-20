// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "batch_ledger.h"
#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "headless_runner.h"
#include "register_map.h"
#include "test_temp_dir.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string readFileBytes(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

psb::cal::app::CalExportOptions makeBaseExportOpts(const std::string& dir) {
    psb::cal::app::CalExportOptions opts;
    opts.outputDir = dir;
#ifdef PSB_TEST_FONTS_DIR
    opts.additionalFontDirs.emplace_back(PSB_TEST_FONTS_DIR);
#endif
    return opts;
}

} // namespace

TEST_CASE("CalStationConfig TOML persistence round-trip and SN auto-increment", "[psb_calib][config]") {
    const fs::path tmpDir = psb::test::processTempDir() / "cfg_test";
    const std::string cfgPath = (tmpDir / "nested" / "cal_station.toml").string();

    psb::cal::app::CalStationConfig in = psb::cal::app::makeDefaultCalStationConfig();
    in.port = "/dev/ttyACM2";
    in.baud = 115200;
    in.slaveId = 7;
    in.dmmUri = "usbtmc://auto";
    in.operatorId = "op_zhang";
    in.reviewerId = "qc_li";
    in.fixtureId = "FIX-HVB-02";
    in.jackHi0 = "J_HI0";
    in.jackGnd0 = "J_GND0";
    in.swLoad0 = "SW_LOAD0";
    in.loadOhmsCh0 = 1.0e9;
    in.jackHi1 = "J_HI1";
    in.jackGnd1 = "J_GND1";
    in.swLoad1 = "SW_LOAD1";
    in.loadOhmsCh1 = 2.0e9;
    in.reportDir = (tmpDir / "reports").string();
    in.fontRegularPath = "/opt/fonts/custom.otf";
    in.fontBoldPath = "/opt/fonts/custom-bold.otf";
    in.snPrefix = "JW-HVB-";
    in.snCounter = 1;
    in.snDigits = 4;

    CHECK(in.formatCurrentSn() == "JW-HVB-0001");
    in.syncSnFromInput("jw_hvb_revB_09");
    CHECK(in.advanceAndFormatNextSn() == "jw_hvb_revB_10");

    std::string err;
    REQUIRE(psb::cal::app::saveCalStationConfig(cfgPath, in, &err));

    psb::cal::app::CalStationConfig out;
    REQUIRE(psb::cal::app::loadCalStationConfig(cfgPath, out, &err));
    CHECK(out.port == "/dev/ttyACM2");
    CHECK(out.baud == 115200);
    CHECK(out.slaveId == 7);
    CHECK(out.dmmUri == "usbtmc://auto");
    CHECK(out.operatorId == "op_zhang");
    CHECK(out.reviewerId == "qc_li");
    CHECK(out.fixtureId == "FIX-HVB-02");
    CHECK(out.jackHi0 == "J_HI0");
    CHECK(out.jackGnd1 == "J_GND1");
    CHECK(out.loadOhmsCh0 == 1.0e9);
    CHECK(out.loadOhmsCh1 == 2.0e9);
    CHECK(out.reportDir == in.reportDir);
    CHECK(out.fontRegularPath == "/opt/fonts/custom.otf");
    CHECK(out.formatCurrentSn() == "jw_hvb_revB_10");

    // Non-existent config returns clean defaults
    psb::cal::app::CalStationConfig def;
    REQUIRE(psb::cal::app::loadCalStationConfig((tmpDir / "missing.toml").string(), def, &err));
    CHECK(def.baud == 115200);
    CHECK(def.swLoad0 == "SW_LOAD0");
}

TEST_CASE("BatchLedger CSV creates header once and escapes commas and quotes", "[psb_calib][ledger]") {
    const std::string csvPath = (psb::test::processTempDir() / "ledger" / "batch_ledger.csv").string();

    psb::cal::app::BatchLedgerRow r1;
    r1.timestampIso = "2026-12-17T18:30:00";
    r1.boardSn = "jw_hvb_revB_01";
    r1.boardVariant = "jw_hvb";
    r1.hwRevision = "rev B";
    r1.fwVersion = "v0.92.0";
    r1.protocolVersion = "3.4";
    r1.calMode = "仪器校准";
    r1.operatorId = "yong";
    r1.fixtureId = "FIX-HVB-01";
    r1.dmmUri = "scpi://192.168.101.9:5025";
    r1.dmmIdn = "Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6";
    r1.ambientSummary = "18.5 °C / 33.2 %RH";
    r1.nvsCheckPass = true;
    r1.functionalCheckPass = true;
    r1.safeDischargePass = true;
    r1.maxResidualOrOffset = "±0.166 V";
    r1.loadErrorSummary = "CH0:+1.92% | CH1:+4.13%";
    r1.overallVerdict = "PASS";
    r1.pdfPath = "/tmp/r1.pdf";
    r1.jsonPath = "/tmp/r1.json";

    psb::cal::app::BatchLedgerRow r2 = r1;
    r2.boardSn = "jw_hvb_revB_02";
    r2.overallVerdict = "FAIL";
    r2.functionalCheckPass = false;
    r2.failureReason = "CH0 load \"outlier\", check SW_LOAD0";

    std::string err;
    REQUIRE(psb::cal::app::appendBatchLedgerCsv(csvPath, r1, &err));
    REQUIRE(psb::cal::app::appendBatchLedgerCsv(csvPath, r2, &err));

    const std::string csv = readFileBytes(csvPath);
    std::vector<std::string> lines;
    std::istringstream iss(csv);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty()) lines.push_back(line);
    }
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].rfind("timestamp_iso,board_sn,", 0) == 0);
    CHECK(lines[1].find("\"Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6\"") != std::string::npos);
    CHECK(lines[2].find("\"CH0 load \"\"outlier\"\", check SW_LOAD0\"") != std::string::npos);
}

TEST_CASE("PdfWriterReportExporter emits valid single-page A4 certificates across HVB/LVB PASS/FAIL", "[psb_calib][pdf]") {
    const std::string outDir = (psb::test::processTempDir() / "pdfs").string();
    psb::cal::app::PdfWriterReportExporter exporter;

    struct MatrixCase {
        std::string name;
        psb::cal::app::CalCertificateRecord cert;
    };
    std::vector<MatrixCase> cases = {
        {"hvb_inst_pass", psb::cal::app::makeSampleHvbCertificate(true, true)},
        {"hvb_inst_fail", psb::cal::app::makeSampleHvbCertificate(false, true)},
        {"hvb_self_pass", psb::cal::app::makeSampleHvbCertificate(true, false)},
        {"lvb_self_pass", psb::cal::app::makeSampleLvbCertificate(true)},
    };

    for (const auto& tc : cases) {
        DYNAMIC_SECTION(tc.name) {
            psb::cal::app::CalExportOptions opts = makeBaseExportOpts(outDir);
            opts.explicitPdfPath = (fs::path(outDir) / (tc.name + ".pdf")).string();
            psb::cal::app::CalExportOutcome out = exporter.exportReport(tc.cert, opts);
            INFO("warningOrError=" << out.warningOrError << " fontUsed=" << out.fontUsed);
            REQUIRE(out.ok);
            REQUIRE(out.pdfGenerated);
            CHECK_FALSE(out.usedFallbackMd);
            REQUIRE(fs::exists(out.pdfPath));
            REQUIRE(fs::exists(out.jsonPath));
            CHECK(fs::file_size(out.pdfPath) > 10000);
            CHECK(fs::file_size(out.jsonPath) > 200);

            const std::string pdfBytes = readFileBytes(out.pdfPath);
            CHECK(pdfBytes.rfind("%PDF-1.4", 0) == 0);
            // Verify PDF Pages tree declares single-page output (/Count 1)
            CHECK(pdfBytes.find("/Count 1") != std::string::npos);
        }
    }
}

TEST_CASE("PdfWriterReportExporter degrades cleanly to P3 JSON+MD when no valid CJK font exists", "[psb_calib][pdf][fallback]") {
    const std::string outDir = (psb::test::processTempDir() / "pdf_fallback").string();
    psb::cal::app::PdfWriterReportExporter exporter;
    const auto cert = psb::cal::app::makeSampleHvbCertificate(true, true);

    psb::cal::app::CalExportOptions opts;
    opts.outputDir = outDir;
    opts.fontRegularPath = "/nonexistent/missing_cjk_font.otf";
    opts.allowBundledFontSearch = false;
    opts.allowOsFontFallback = false;

    const auto out = exporter.exportReport(cert, opts);
    REQUIRE(out.ok);
    CHECK_FALSE(out.pdfGenerated);
    REQUIRE(out.usedFallbackMd);
    CHECK(out.pdfPath.empty());
    REQUIRE(fs::exists(out.jsonPath));
    REQUIRE(fs::exists(out.fallbackMdPath));

    const std::string md = readFileBytes(out.fallbackMdPath);
    CHECK(md.find(cert.boardSn) != std::string::npos);
    CHECK(md.find("合格") != std::string::npos);
    // Verify Protocol v4.0 9-digit calibration triples are never truncated
    CHECK(md.find("239869926") != std::string::npos);
    CHECK(md.find("149086155") != std::string::npos);
    CHECK(md.find("...") == std::string::npos);
    const std::string js = readFileBytes(out.jsonPath);
    CHECK(js.find("HDM3065_2000V_50A") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Headless runner mock hardware & tests
// ---------------------------------------------------------------------------
namespace {

constexpr int kMockMaxRegs = EXT_BLOCK_BASE + EXT_BLOCK_SIZE;

class MockCalBoardTransport final : public psb::IModbusTransport {
public:
    bool isHvb = true;
    int numChannels = 2;
    bool dmmAttached = true;
    bool loadsAttached = false;
    bool staleCh1 = false;
    bool calMode = false;
    bool calUnlockStep1 = false;
    uint32_t uptimeSec = 120;
    int rebootCount = 0;
    int totalWrites = 0;
    int calUnlockCount = 0;
    std::vector<uint16_t> calDacHistory[2];
    double loadOhms[2] = {1.0e9, 2.0e9};
    int32_t lvbRawBiasUa[10] = {12000, -8500, 3200, 15000, -4000, 9100, -11200, 6400, -2500, 7700};

    // Plant physics for jw_hvb
    double dacGainVPerCode = (2000.0 / 65536.0) * 1.024;
    double dacOffsetV = 3.5;
    double adcCountsPerV = (1.0 / 0.0002387) * 0.985;
    double adcVOffsetCounts = -1200.0;
    double adcICountsPerNa = 1.0 / 0.0014901;
    double unloadedLeakageNa = -4.2;
    double rSeriesOhm = 400e3;
    double dmmRInOhm = 25.12e6;

    std::vector<uint16_t> input;
    std::vector<uint16_t> holding;
    std::vector<uint16_t> nvsHolding;
    psb::OpMode prevMode = psb::OpMode::Normal;
    bool normalEnabled[16]{};
    bool calEnabled[16]{};
    uint16_t calDac[16]{};

    explicit MockCalBoardTransport(bool hvbMode)
        : isHvb(hvbMode),
          numChannels(hvbMode ? 2 : 10),
          input(kMockMaxRegs, 0),
          holding(kMockMaxRegs, 0),
          nvsHolding(kMockMaxRegs, 0) {
        input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
        input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
        input[SYS_VARIANT_ID] = isHvb ? 1 : 2;
        input[SYS_BOARD_HW_REVISION] = isHvb ? 1 : 0;
        input[SYS_CAPABILITY_FLAGS] = SYS_CAP_AUTOMATIC_MODE | SYS_CAP_CALIBRATION_MODE |
                                      (isHvb ? SYS_CAP_ENV_SENSOR : 0);
        input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(numChannels);
        input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << numChannels) - 1u);
        input[SYS_BOARD_TEMPERATURE] = 245;
        input[SYS_BOARD_HUMIDITY] = 380;
        setInputU32(SYS_UPTIME_HI, uptimeSec);
        setInputU32(SYS_FW_VERSION_HI, (0u << 24) | (94u << 16) | 0u);
        input[SYS_ACTIVE_OPERATING_MODE] = isHvb ? 0 : 1;
        prevMode = isHvb ? psb::OpMode::Normal : psb::OpMode::Automatic;
        input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));
        input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(isHvb ? -12 : -6));

        for (int ch = 0; ch < numChannels; ++ch) {
            const uint16_t b = psb::reg::chAddr(ch, 0);
            if (isHvb) {
                input[b + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                                 CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
                writeAxisHolding(b + CH_OUTPUT_CAL_K_HI, 327680000U, -10, 0);
                writeAxisHolding(b + CH_MEASURED_V_CAL_K_HI, 238700000U, -9, 0);
                writeAxisHolding(b + CH_MEASURED_I_CAL_K_HI, 149010000U, -8, 0);
            } else {
                input[b + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_CURRENT_MEASUREMENT;
                input[b + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
                normalEnabled[ch] = true;
                writeAxisHolding(b + CH_MEASURED_I_CAL_K_HI, 100000000U, -8, -500);
            }
        }
        nvsHolding = holding;
        refreshLiveTelemetry();
    }

    bool isConnected() const override { return true; }
    std::string lastError() const override { return {}; }

    double trueUnloadedV(uint16_t code) const {
        if (code == 0) return 0.0;
        return static_cast<double>(code) * dacGainVPerCode + dacOffsetV;
    }

    double trueTp4V(int ch, uint16_t code) const {
        const double v = trueUnloadedV(code);
        if (v == 0.0) return 0.0;
        if (dmmAttached) {
            return v * (dmmRInOhm / (dmmRInOhm + rSeriesOhm));
        }
        if (loadsAttached && loadOhms[ch] > 0.0) {
            return v * (loadOhms[ch] / (loadOhms[ch] + rSeriesOhm));
        }
        return v;
    }

    void readAxisHolding(uint16_t kHiAddr, uint32_t& k, int16_t& kExp, int32_t& b) const {
        k = (static_cast<uint32_t>(holding[kHiAddr]) << 16) |
            static_cast<uint32_t>(holding[kHiAddr + 1]);
        b = static_cast<int32_t>((static_cast<uint32_t>(holding[kHiAddr + 2]) << 16) |
                                 static_cast<uint32_t>(holding[kHiAddr + 3]));
        kExp = static_cast<int16_t>(holding[kHiAddr + 4]);
    }

    void writeAxisHolding(uint16_t kHiAddr, uint32_t k, int16_t kExp, int32_t b) {
        psb::reg::uint32ToRegs(k, holding[kHiAddr], holding[kHiAddr + 1]);
        psb::reg::int32ToRegs(b, holding[kHiAddr + 2], holding[kHiAddr + 3]);
        holding[kHiAddr + 4] = static_cast<uint16_t>(kExp);
    }

    void setInputU32(uint16_t hiAddr, uint32_t v) {
        psb::reg::uint32ToRegs(v, input[hiAddr], input[hiAddr + 1]);
    }

    void setInputI32(uint16_t hiAddr, int32_t v) {
        psb::reg::int32ToRegs(v, input[hiAddr], input[hiAddr + 1]);
    }

    double evalLinear(double raw, uint32_t k, int16_t kExp, int32_t b) const {
        return raw * static_cast<double>(k) * std::pow(10.0, static_cast<double>(kExp)) +
               static_cast<double>(b);
    }

    void refreshLiveTelemetry() {
        setInputU32(SYS_UPTIME_HI, uptimeSec);
        input[SYS_ACTIVE_OPERATING_MODE] = calMode ? 2 : static_cast<uint16_t>(prevMode);
        for (int ch = 0; ch < numChannels; ++ch) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            if (isHvb) {
                if (staleCh1 && ch == 1) {
                    input[base + CH_STATUS_BITS] = psb::ChStatus::MEASUREMENT_STALE;
                    continue;
                }
                uint32_t outK = 0, vK = 0, iK = 0;
                int16_t outExp = 0, vExp = 0, iExp = 0;
                int32_t outB = 0, vB = 0, iB = 0;
                readAxisHolding(base + CH_OUTPUT_CAL_K_HI, outK, outExp, outB);
                readAxisHolding(base + CH_MEASURED_V_CAL_K_HI, vK, vExp, vB);
                readAxisHolding(base + CH_MEASURED_I_CAL_K_HI, iK, iExp, iB);

                if (!calMode && normalEnabled[ch]) {
                    const int32_t targetRaw = static_cast<int32_t>(
                        (static_cast<uint32_t>(holding[base + CH_CFG_TARGET_VOLTAGE_HI]) << 16) |
                        static_cast<uint32_t>(holding[base + CH_CFG_TARGET_VOLTAGE_LO]));
                    const double dacD = std::max(0.0, std::min(65535.0, evalLinear(targetRaw, outK, outExp, outB)));
                    const uint16_t dac = static_cast<uint16_t>(std::llround(dacD));
                    const double vTrue = trueTp4V(ch, dac);
                    const double rawV = vTrue * adcCountsPerV + adcVOffsetCounts;
                    const double iNa = (vTrue == 0.0 ? 0.0 : unloadedLeakageNa) +
                                       ((loadsAttached && loadOhms[ch] > 0.0) ? (vTrue / loadOhms[ch]) * 1e9 : 0.0);
                    const double rawI = iNa * adcICountsPerNa;
                    setInputI32(base + CH_RAW_ADC_VOLTAGE_HI, static_cast<int32_t>(std::llround(rawV)));
                    setInputI32(base + CH_RAW_ADC_CURRENT_HI, static_cast<int32_t>(std::llround(rawI)));
                    setInputI32(base + CH_MEASURED_VOLTAGE_HI, static_cast<int32_t>(std::llround(evalLinear(rawV, vK, vExp, vB))));
                    setInputI32(base + CH_MEASURED_CURRENT_HI, static_cast<int32_t>(std::llround(evalLinear(rawI, iK, iExp, iB))));
                    input[base + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE |
                                                   (dac > 0 ? psb::ChStatus::OUTPUT_DRIVE_NONZERO : 0);
                } else if (!calMode) {
                    setInputI32(base + CH_MEASURED_VOLTAGE_HI, 0);
                    setInputI32(base + CH_MEASURED_CURRENT_HI, 0);
                    input[base + CH_STATUS_BITS] = 0;
                }
            } else {
                uint32_t iK = 0;
                int16_t iExp = 0;
                int32_t iB = 0;
                readAxisHolding(base + CH_MEASURED_I_CAL_K_HI, iK, iExp, iB);
                setInputI32(base + CH_MEASURED_CURRENT_HI, lvbRawBiasUa[ch] + iB);
                input[base + CH_STATUS_BITS] = calMode ? 0 : (normalEnabled[ch] ? psb::ChStatus::OUTPUT_ENABLE_ACTIVE : 0);
            }
        }
    }

    bool readInputRegs(int, uint16_t addr, uint16_t count, uint16_t* out, int) override {
        if (addr + count > kMockMaxRegs) return false;
        refreshLiveTelemetry();
        std::memcpy(out, &input[addr], count * sizeof(uint16_t));
        return true;
    }

    bool readHoldingRegs(int, uint16_t addr, uint16_t count, uint16_t* out, int) override {
        if (addr + count > kMockMaxRegs) return false;
        std::memcpy(out, &holding[addr], count * sizeof(uint16_t));
        return true;
    }

    bool writeRegs(int, uint16_t addr, uint16_t count, const uint16_t* values, int) override {
        if (addr + count > kMockMaxRegs) return false;
        totalWrites += 1;
        for (uint16_t i = 0; i < count; ++i) {
            const uint16_t a = static_cast<uint16_t>(addr + i);
            const uint16_t v = values[i];
            holding[a] = v;

            if (a == EXT_CAL_UNLOCK_ABS) {
                if (v == CAL_UNLOCK_STEP1) {
                    calUnlockStep1 = true;
                } else if (v == CAL_UNLOCK_STEP2 && calUnlockStep1) {
                    calUnlockStep1 = false;
                    calMode = true;
                    ++calUnlockCount;
                    for (int ch = 0; ch < numChannels; ++ch) {
                        calEnabled[ch] = false;
                        calDac[ch] = 0;
                    }
                } else {
                    calUnlockStep1 = false;
                }
            } else if (a == EXT_CAL_EXIT_ABS && v == CAL_COMMAND_EXECUTE) {
                calMode = false;
                for (int ch = 0; ch < numChannels; ++ch) {
                    calEnabled[ch] = false;
                    calDac[ch] = 0;
                }
            } else if (a == SYS_PARAM_ACTION && v == SYS_PARAM_ACTION_SOFTWARE_RESET) {
                ++rebootCount;
                calMode = false;
                uptimeSec = 2;
                holding = nvsHolding;
                for (int ch = 0; ch < numChannels; ++ch) {
                    calEnabled[ch] = false;
                    calDac[ch] = 0;
                    normalEnabled[ch] = !isHvb;
                }
            } else if (a >= 40 && a < EXT_BLOCK_BASE) {
                const int ch = (a - 40) / CH_BLOCK_SIZE;
                const int off = (a - 40) % CH_BLOCK_SIZE;
                const uint16_t base = psb::reg::chAddr(ch, 0);
                if (off == CH_OUTPUT_ACTION) {
                    if (v == static_cast<uint16_t>(psb::OutputAction::Enable)) {
                        normalEnabled[ch] = true;
                    } else if (v == static_cast<uint16_t>(psb::OutputAction::DisableGraceful) ||
                               v == static_cast<uint16_t>(psb::OutputAction::DisableImmediate)) {
                        normalEnabled[ch] = false;
                    }
                } else if (off == CH_CAL_OUTPUT_ENABLE) {
                    calEnabled[ch] = (v != 0);
                } else if (off == CH_CAL_DAC_CODE) {
                    calDac[ch] = v;
                    if (isHvb && ch < 2) {
                        calDacHistory[ch].push_back(v);
                    }
                } else if (off == CH_CAL_SAMPLE_CMD && v == CAL_COMMAND_EXECUTE && isHvb && ch < 2) {
                    const uint16_t code = calEnabled[ch] ? calDac[ch] : 0;
                    const double vTp4 = trueTp4V(ch, code);
                    const double rawV = code == 0 ? adcVOffsetCounts : (vTp4 * adcCountsPerV + adcVOffsetCounts);
                    const double iNa = (code == 0 ? 0.0 : unloadedLeakageNa) +
                                       ((loadsAttached && loadOhms[ch] > 0.0) ? (vTp4 / loadOhms[ch]) * 1e9 : 0.0);
                    const double rawI = iNa * adcICountsPerNa;
                    setInputI32(base + CH_RAW_ADC_VOLTAGE_HI, static_cast<int32_t>(std::llround(rawV)));
                    setInputI32(base + CH_RAW_ADC_CURRENT_HI, static_cast<int32_t>(std::llround(rawI)));
                } else if (off == CH_CAL_COMMIT_CMD && v == CAL_COMMAND_EXECUTE) {
                    for (uint16_t w = CH_OUTPUT_CAL_K_HI; w <= CH_MEASURED_I_CAL_K_EXP; ++w) {
                        nvsHolding[base + w] = holding[base + w];
                    }
                }
            }
        }
        refreshLiveTelemetry();
        return true;
    }
};

class MockHeadlessDmm final : public psb::cal::IDmmClient {
public:
    explicit MockHeadlessDmm(std::shared_ptr<MockCalBoardTransport> b) : m_board(std::move(b)) {}

    psb::cal::DmmTransportKind transportKind() const override { return psb::cal::DmmTransportKind::TcpScpi; }
    std::string uri() const override { return "scpi://mock:5025"; }
    bool connect(std::string*) override { m_connected = true; return true; }
    void close() override { m_connected = false; }
    bool isConnected() const override { return m_connected; }
    bool queryIdn(std::string& idnOut, std::string*) override {
        idnOut = "Hantek, HDM3065_2000V_50A, MOCKHEADLESS, 2.0.0.6";
        return true;
    }
    bool configureDcVolts(double rangeV, double nplc, std::string*) override {
        configuredRangeV = rangeV;
        configuredNplc = nplc;
        return true;
    }
    bool readDcVolts(double& voltsOut, std::string*) override {
        if (forceDisconnectVolts) {
            voltsOut = forcedVolts;
            return true;
        }
        if (!m_board->dmmAttached) {
            voltsOut = 0.05;
            return true;
        }
        const int ch = m_board->calEnabled[1] ? 1 : 0;
        const uint16_t code = m_board->calEnabled[ch] ? m_board->calDac[ch] : 0;
        voltsOut = m_board->trueTp4V(ch, code);
        return true;
    }

    double configuredRangeV = 0.0;
    double configuredNplc = 0.0;
    bool forceDisconnectVolts = false;
    double forcedVolts = 0.0;

private:
    std::shared_ptr<MockCalBoardTransport> m_board;
    bool m_connected = false;
};

psb::cal::app::HeadlessCalOptions makeFastHeadlessOpts(
    const fs::path& reportDir,
    std::shared_ptr<MockCalBoardTransport> board,
    std::shared_ptr<MockHeadlessDmm> dmm,
    std::ostringstream& outBuf,
    std::ostringstream& errBuf) {
    psb::cal::app::HeadlessCalOptions opts;
    opts.station = psb::cal::app::makeDefaultCalStationConfig();
    opts.station.reportDir = reportDir.string();
    opts.station.dmmUri = "scpi://mock:5025";
    opts.station.operatorId = "op_headless";
    opts.station.fixtureId = "FIX-TEST-01";
#ifdef PSB_TEST_FONTS_DIR
    opts.station.fontRegularPath = (fs::path(PSB_TEST_FONTS_DIR) / "NotoSansSC-Regular.otf").string();
    opts.station.fontBoldPath = (fs::path(PSB_TEST_FONTS_DIR) / "NotoSansSC-Bold.otf").string();
#endif
    opts.boardSn = "JW-HVB-HL-0001";
    opts.hvbCfg.settlePollMs = 1;
    opts.hvbCfg.interSampleMs = 1;
    opts.hvbCfg.rampDownStepMs = 0;
    opts.hvbCfg.samplesPerPoint = {3, 3, 2, 2, 2};
    opts.lvbCfg.interSampleMs = 1;
    opts.lvbCfg.samplesPerChannel = 4;
    opts.verifyVoltagesV = {1200.0};
    opts.transportOverride = std::move(board);
    opts.dmmOverride = std::move(dmm);
    opts.outStream = &outBuf;
    opts.errStream = &errBuf;
    opts.hasStdinTtyOverride = true;
    opts.stdinIsTtyOverride = true;
    return opts;
}

} // namespace

TEST_CASE("Headless CLI parsers validate modes, boards, CSV lists, and load specs", "[psb_calib][headless][parse]") {
    using namespace psb::cal::app;
    HeadlessCalMode mode{};
    CHECK(parseHeadlessMode("auto", mode));
    CHECK(mode == HeadlessCalMode::Auto);
    CHECK(parseHeadlessMode("instrumental", mode));
    CHECK(mode == HeadlessCalMode::Instrumental);
    CHECK(parseHeadlessMode("self", mode));
    CHECK(mode == HeadlessCalMode::Self);
    CHECK_FALSE(parseHeadlessMode("magic", mode));

    HeadlessExpectBoard exp{};
    CHECK(parseExpectBoard("any", exp));
    CHECK(exp == HeadlessExpectBoard::Any);
    CHECK(parseExpectBoard("jw_hvb", exp));
    CHECK(exp == HeadlessExpectBoard::Hvb);
    CHECK(parseExpectBoard("lvb", exp));
    CHECK(exp == HeadlessExpectBoard::Lvb);
    CHECK_FALSE(parseExpectBoard("other", exp));

    std::vector<int> ints;
    CHECK(parseCsvInts("0, 1", ints));
    REQUIRE(ints.size() == 2);
    CHECK(ints[0] == 0);
    CHECK(ints[1] == 1);
    CHECK_FALSE(parseCsvInts("0,abc", ints));

    std::vector<double> dbls;
    CHECK(parseCsvDoubles("0.1, 0.5, 0.9", dbls));
    REQUIRE(dbls.size() == 3);
    CHECK_FALSE(parseCsvDoubles("0.1,nan", dbls));

    bool en = true;
    std::map<int, double> perCh;
    double unif = 0.0;
    CHECK(parseVerifyLoadsSpec("none", en, perCh, unif));
    CHECK_FALSE(en);
    CHECK(parseVerifyLoadsSpec("1e9", en, perCh, unif));
    CHECK(en);
    CHECK(unif == 1e9);
    CHECK(parseVerifyLoadsSpec("0:1e9, 1:2e9", en, perCh, unif));
    CHECK(en);
    CHECK(perCh[0] == 1e9);
    CHECK(perCh[1] == 2e9);
    CHECK_FALSE(parseVerifyLoadsSpec("0:-1e9", en, perCh, unif));
    CHECK_FALSE(parseVerifyLoadsSpec("0:bad", en, perCh, unif));
}

TEST_CASE("Headless mode enforces non-TTY safety gate and --dry-run performs zero writes", "[psb_calib][headless][safety]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_safety";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    auto dmm = std::make_shared<MockHeadlessDmm>(board);
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, dmm, out, err);
    opts.stdinIsTtyOverride = false;
    opts.yes = false;
    opts.dryRun = false;
    CHECK(psb::cal::app::runHeadlessCalibration(opts) == 2);
    CHECK(board->totalWrites == 0);
    CHECK(err.str().find("non-TTY") != std::string::npos);

    opts.dryRun = true;
    err.str("");
    out.str("");
    CHECK(psb::cal::app::runHeadlessCalibration(opts) == 0);
    CHECK(dmm->configuredRangeV == 2000.0);
    CHECK(board->totalWrites == 0);
    CHECK(board->calUnlockCount == 0);
    CHECK_FALSE(fs::exists(rdir / "batch_ledger.csv"));
}

TEST_CASE("Headless jw_hvb full 2-step instrumental cal emits PASS PDF, JSON, ledger, and advances SN", "[psb_calib][headless][hvb]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_hvb_inst";
    const fs::path cfgPath = rdir / "cal_station.toml";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    auto dmm = std::make_shared<MockHeadlessDmm>(board);
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, dmm, out, err);
    opts.stationConfigPath = cfgPath.string();
    opts.saveStationConfig = true;
    opts.explicitPdfPath = (rdir / "hvb_full_pass.pdf").string();
    opts.barrierCallback = [&](psb::cal::app::HeadlessBarrierKind kind, int, const std::string&) {
        if (kind == psb::cal::app::HeadlessBarrierKind::Step1Wiring) {
            board->dmmAttached = true;
            board->loadsAttached = false;
        } else if (kind == psb::cal::app::HeadlessBarrierKind::UnplugDmm) {
            board->dmmAttached = false;
            board->loadsAttached = false;
        } else if (kind == psb::cal::app::HeadlessBarrierKind::SelfTestLoad) {
            board->dmmAttached = false;
            board->loadsAttached = true;
        }
        return true;
    };

    const int rc = psb::cal::app::runHeadlessCalibration(opts);
    INFO("stdout=" << out.str() << "\nstderr=" << err.str());
    REQUIRE(rc == 0);
    CHECK(board->rebootCount == 1);
    CHECK_FALSE(board->calMode);
    REQUIRE(fs::exists(opts.explicitPdfPath));
    REQUIRE(fs::exists(rdir / "hvb_full_pass.json"));
    REQUIRE(fs::exists(rdir / "batch_ledger.csv"));

    const std::string pdfBytes = readFileBytes(opts.explicitPdfPath);
    CHECK(pdfBytes.rfind("%PDF-1.4", 0) == 0);
    CHECK(pdfBytes.find("/Count 1") != std::string::npos);

    const std::string ledger = readFileBytes(rdir / "batch_ledger.csv");
    CHECK(ledger.find("PASS") != std::string::npos);

    psb::cal::app::CalStationConfig reloaded;
    REQUIRE(psb::cal::app::loadCalStationConfig(cfgPath.string(), reloaded));
    CHECK(reloaded.formatCurrentSn() == "JW-HVB-HL-0002");
}

TEST_CASE("Headless single-channel jw_hvb cal skips faulted CH1 and passes cleanly", "[psb_calib][headless][single_ch]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_hvb_ch0";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    board->staleCh1 = true;
    auto dmm = std::make_shared<MockHeadlessDmm>(board);
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, dmm, out, err);
    opts.channels = {0};
    opts.explicitPdfPath = (rdir / "hvb_ch0.pdf").string();
    opts.barrierCallback = [&](psb::cal::app::HeadlessBarrierKind kind, int ch, const std::string&) {
        CHECK(ch <= 0);
        if (kind == psb::cal::app::HeadlessBarrierKind::Step1Wiring) {
            board->dmmAttached = true;
            board->loadsAttached = false;
        } else if (kind == psb::cal::app::HeadlessBarrierKind::UnplugDmm) {
            board->dmmAttached = false;
        } else if (kind == psb::cal::app::HeadlessBarrierKind::SelfTestLoad) {
            board->loadsAttached = true;
        }
        return true;
    };

    const int rc = psb::cal::app::runHeadlessCalibration(opts);
    INFO("stdout=" << out.str() << "\nstderr=" << err.str());
    REQUIRE(rc == 0);
    // CH1 may receive a safety zero (DAC=0) from CalibrationSessionGuard::exitNow(), never non-zero excitation.
    for (uint16_t code : board->calDacHistory[1]) {
        CHECK(code == 0);
    }
    CHECK(fs::exists(opts.explicitPdfPath));
    const std::string js = readFileBytes((rdir / "hvb_ch0.json").string());
    CHECK(js.find("\"overall_pass\" : true") != std::string::npos);
}

TEST_CASE("Headless --yes fails immediately if DMM disconnect guard reads >= 5 V", "[psb_calib][headless][unplug]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_unplug_fail";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    auto dmm = std::make_shared<MockHeadlessDmm>(board);
    dmm->forceDisconnectVolts = true;
    dmm->forcedVolts = 120.0;
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, dmm, out, err);
    opts.channels = {0};
    opts.yes = true;
    opts.explicitPdfPath = (rdir / "unplug_fail.pdf").string();

    const int rc = psb::cal::app::runHeadlessCalibration(opts);
    CHECK(rc == 1);
    CHECK_FALSE(board->calMode);
    CHECK(fs::exists(opts.explicitPdfPath));
    const std::string ledger = readFileBytes(rdir / "batch_ledger.csv");
    CHECK(ledger.find("FAIL") != std::string::npos);
}

TEST_CASE("Headless jw_hvb self-cal and --verify-only pass without touching unintended state", "[psb_calib][headless][self_verify]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_hvb_modes";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    board->dmmAttached = false;
    board->loadsAttached = false;
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, nullptr, out, err);
    opts.mode = psb::cal::app::HeadlessCalMode::Self;
    opts.station.dmmUri = "none";
    opts.channels = {0};
    opts.yes = true;
    opts.verifyLoadsEnabled = false;
    opts.explicitPdfPath = (rdir / "self.pdf").string();

    // Capture factory out_cal before self-cal
    uint32_t outKBefore = 0;
    int16_t outExpBefore = 0;
    int32_t outBBefore = 0;
    board->readAxisHolding(psb::reg::chAddr(0, 0) + CH_OUTPUT_CAL_K_HI, outKBefore, outExpBefore, outBBefore);

    REQUIRE(psb::cal::app::runHeadlessCalibration(opts) == 0);
    uint32_t outKAfter = 0;
    int16_t outExpAfter = 0;
    int32_t outBAfter = 0;
    board->readAxisHolding(psb::reg::chAddr(0, 0) + CH_OUTPUT_CAL_K_HI, outKAfter, outExpAfter, outBAfter);
    CHECK(outKAfter == outKBefore);
    CHECK(outExpAfter == outExpBefore);
    CHECK(outBAfter == outBBefore);

    // Run --verify-only against 1 GOhm load after setting ideal plant matching cal
    board->adcCountsPerV = 1.0 / 0.0002387;
    board->adcVOffsetCounts = 0.0;
    board->dacGainVPerCode = 1.0 / (327680000.0 * 1e-10 * 1000.0);
    board->dacOffsetV = 0.0;
    board->unloadedLeakageNa = 0.0;
    board->loadsAttached = true;
    board->dmmAttached = false;
    board->writeAxisHolding(psb::reg::chAddr(0, 0) + CH_OUTPUT_CAL_K_HI, 327680000U, -10, 0);
    board->writeAxisHolding(psb::reg::chAddr(0, 0) + CH_MEASURED_V_CAL_K_HI, 238700000U, -9, 0);
    board->writeAxisHolding(psb::reg::chAddr(0, 0) + CH_MEASURED_I_CAL_K_HI, 149010000U, -8, 0);
    board->nvsHolding = board->holding;
    const int unlocksBefore = board->calUnlockCount;

    opts.verifyOnly = true;
    opts.verifyLoadsEnabled = true;
    opts.verifyLoadsOhms[0] = 1.0e9;
    opts.explicitPdfPath = (rdir / "verify_only.pdf").string();
    REQUIRE(psb::cal::app::runHeadlessCalibration(opts) == 0);
    CHECK(board->calUnlockCount == unlocksBefore);
}

TEST_CASE("Headless jw_lvb 10-CH self-cal commits offsets and rejects instrumental mode", "[psb_calib][headless][lvb]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_lvb";
    auto board = std::make_shared<MockCalBoardTransport>(false);
    std::ostringstream out, err;

    auto opts = makeFastHeadlessOpts(rdir, board, nullptr, out, err);
    opts.boardSn = "JW-LVB-0001";
    opts.yes = true;
    opts.mode = psb::cal::app::HeadlessCalMode::Instrumental;
    CHECK(psb::cal::app::runHeadlessCalibration(opts) == 2);
    CHECK(board->calUnlockCount == 0);

    opts.mode = psb::cal::app::HeadlessCalMode::Auto;
    opts.explicitPdfPath = (rdir / "lvb_pass.pdf").string();
    const int rc = psb::cal::app::runHeadlessCalibration(opts);
    INFO("stdout=" << out.str() << "\nstderr=" << err.str());
    REQUIRE(rc == 0);
    CHECK(board->rebootCount == 1);
    CHECK_FALSE(board->calMode);
    for (int ch = 0; ch < 10; ++ch) {
        uint32_t k = 0;
        int16_t exp = 0;
        int32_t b = 0;
        board->readAxisHolding(psb::reg::chAddr(ch, 0) + CH_MEASURED_I_CAL_K_HI, k, exp, b);
        CHECK(b == -board->lvbRawBiasUa[ch]);
    }
    CHECK(fs::exists(opts.explicitPdfPath));
}

TEST_CASE("Headless mid-sweep abort ramps DAC down, exits Cal Mode, and returns 130", "[psb_calib][headless][abort]") {
    const fs::path rdir = psb::test::processTempDir() / "hl_abort";
    auto board = std::make_shared<MockCalBoardTransport>(true);
    auto dmm = std::make_shared<MockHeadlessDmm>(board);
    std::ostringstream out, err;
    std::atomic<bool> abortFlag{false};

    auto opts = makeFastHeadlessOpts(rdir, board, dmm, out, err);
    opts.channels = {0};
    opts.yes = true;
    opts.externalAbortFlag = &abortFlag;
    opts.explicitPdfPath = (rdir / "aborted.pdf").string();
    opts.hvbCfg.onBeforeSample = [&](int, int stepIdx, uint16_t) {
        if (stepIdx == 1) {
            abortFlag.store(true);
        }
    };

    const int rc = psb::cal::app::runHeadlessCalibration(opts);
    CHECK(rc == 130);
    CHECK_FALSE(board->calMode);
    CHECK_FALSE(board->calEnabled[0]);
    CHECK(board->calDac[0] == 0);
    CHECK(fs::exists(opts.explicitPdfPath));
    const std::string ledger = readFileBytes(rdir / "batch_ledger.csv");
    CHECK(ledger.find("FAIL") != std::string::npos);
}
