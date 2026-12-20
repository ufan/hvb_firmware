// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "batch_ledger.h"
#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "test_temp_dir.h"

#include <filesystem>
#include <fstream>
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
