// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "wizard_app.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    using namespace psb::cal::app;

    CLI::App app{"psb-calib — Jianwei PSB Production Calibration TUI & Single-Page A4 PDF Exporter"};
    app.set_version_flag("-v,--version", std::string("psb-calib ") + TOOL_VERSION_STRING);

    std::string configPath = defaultCalStationConfigPath();
    std::string portOpt;
    int baudOpt = 0;
    int slaveOpt = 0;
    std::string dmmOpt;
    std::string snOpt;
    std::string operatorOpt;
    std::string reviewerOpt;
    std::string fixtureOpt;
    std::string reportDirOpt;
    std::string fontPathOpt;
    std::string fontBoldPathOpt;

    bool probeFlag = false;
    bool noDmmProbeFlag = false;
    std::string exportSamplePdfPath;
    std::string sampleBoard = "hvb";
    bool sampleFail = false;

    app.add_option("--station-config", configPath, "Path to cal_station.toml");
    app.add_option("-p,--port", portOpt, "RS-485 serial port (e.g. /dev/ttyACM2 or COM3)");
    app.add_option("-b,--baud", baudOpt, "RS-485 baud rate (default 115200)");
    app.add_option("-s,--slave", slaveOpt, "Modbus slave ID (default 1)");
    app.add_option("--dmm", dmmOpt,
                   "DMM URI (scpi://<ip>:5025, usb, usbtmc://auto, serial://<port>, manual)");
    app.add_option("--sn", snOpt, "Board serial number");
    app.add_option("--operator", operatorOpt, "Operator ID");
    app.add_option("--reviewer", reviewerOpt, "Reviewer ID");
    app.add_option("--fixture", fixtureOpt, "Fixture ID (default FIX-HVB-01)");
    app.add_option("--report-dir", reportDirOpt, "Calibration PDF/JSON/ledger output directory");
    app.add_option("--font-path", fontPathOpt, "Explicit CJK+ASCII TTF/OTF/TTC font path");
    app.add_option("--font-bold-path", fontBoldPathOpt, "Explicit bold CJK font path");
    app.add_flag("--probe", probeFlag, "Non-destructive read-only DUT & DMM hardware probe");
    app.add_flag("--no-dmm-probe", noDmmProbeFlag, "Skip DMM check during --probe");
    app.add_option("--export-sample-pdf", exportSamplePdfPath,
                   "Export a single-page A4 sample certificate to <path> and exit");
    app.add_option("--sample-board", sampleBoard, "Sample board type (hvb|lvb)");
    app.add_flag("--sample-fail", sampleFail, "Generate FAIL sample certificate");

    CLI11_PARSE(app, argc, argv);

    CalStationConfig cfg;
    std::string cfgErr;
    if (!loadCalStationConfig(configPath, cfg, &cfgErr)) {
        std::cerr << "Warning: " << cfgErr << " (using defaults)\n";
    }

    if (!portOpt.empty()) cfg.port = portOpt;
    if (baudOpt > 0) cfg.baud = baudOpt;
    if (slaveOpt > 0) cfg.slaveId = slaveOpt;
    if (!dmmOpt.empty()) cfg.dmmUri = dmmOpt;
    if (!operatorOpt.empty()) cfg.operatorId = operatorOpt;
    if (!reviewerOpt.empty()) cfg.reviewerId = reviewerOpt;
    if (!fixtureOpt.empty()) cfg.fixtureId = fixtureOpt;
    if (!reportDirOpt.empty()) cfg.reportDir = reportDirOpt;
    if (!fontPathOpt.empty()) cfg.fontRegularPath = fontPathOpt;
    if (!fontBoldPathOpt.empty()) cfg.fontBoldPath = fontBoldPathOpt;

    if (!exportSamplePdfPath.empty()) {
        CalCertificateRecord rec = (sampleBoard == "lvb")
                                       ? makeSampleLvbCertificate(!sampleFail)
                                       : makeSampleHvbCertificate(!sampleFail, true);
        if (!snOpt.empty()) rec.boardSn = snOpt;
        if (!operatorOpt.empty()) rec.operatorId = operatorOpt;
        if (!reviewerOpt.empty()) rec.reviewerId = reviewerOpt;

        PdfWriterReportExporter exporter;
        CalExportOptions eopts;
        eopts.explicitPdfPath = exportSamplePdfPath;
        eopts.fontRegularPath = cfg.fontRegularPath;
        eopts.fontBoldPath = cfg.fontBoldPath;
        eopts.fontRegularIndex = cfg.fontRegularIndex;
        eopts.fontBoldIndex = cfg.fontBoldIndex;
        CalExportOutcome out = exporter.exportReport(rec, eopts);
        if (out.pdfGenerated) {
            std::cout << "Exported PDF  : " << out.pdfPath << "\n"
                      << "Companion JSON: " << out.jsonPath << "\n"
                      << "Font Used     : " << out.fontUsed << "\n";
            return 0;
        }
        if (out.usedFallbackMd) {
            std::cout << "Fallback MD   : " << out.fallbackMdPath << "\n"
                      << "Companion JSON: " << out.jsonPath << "\n"
                      << "Note          : " << out.warningOrError << "\n";
            return 0;
        }
        std::cerr << "Failed exporting sample report: " << out.warningOrError << "\n";
        return 1;
    }

    if (probeFlag) {
        return runNonInteractiveProbe(cfg, !noDmmProbeFlag);
    }

    WizardLaunchOptions launch;
    launch.stationConfigPath = configPath;
    launch.config = cfg;
    launch.initialBoardSn = snOpt;
    launch.toolVersion = TOOL_VERSION_STRING;
    return runCalWizard(launch);
}
