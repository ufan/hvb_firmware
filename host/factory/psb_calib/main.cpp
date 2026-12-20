// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "headless_runner.h"
#include "wizard_app.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    using namespace psb::cal::app;

    CLI::App app{"psb-calib — Jianwei PSB Production Calibration TUI, Headless CLI & Single-Page A4 PDF Exporter"};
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

    // Headless CLI mode flags
    bool headlessFlag = false;
    std::string modeOpt = "auto";
    std::string expectBoardOpt = "any";
    std::string channelsOpt;
    bool dryRunFlag = false;
    bool yesFlag = false;
    std::string barrierCmdOpt;
    std::string verifyLoadsOpt;
    bool verifyOnlyFlag = false;
    bool skipSelfTestFlag = false;
    bool skipRebootFlag = false;
    std::string pdfOutOpt;
    bool noReportFlag = false;
    bool noLedgerFlag = false;
    bool saveStationConfigFlag = false;
    int step1CountdownSec = 0;
    std::string fractionsOpt;
    std::string samplesPerPointOpt;
    double maxVoltageV = 2000.0;
    double dmmNplc = 10.0;
    double dmmRangeV = 2000.0;
    double dmmDisconnectMaxV = 5.0;
    int settleTimeoutMs = 15000;
    int rampDownStepMs = 500;
    double maxResidualV = 5.0;
    double loadSuspectFraction = 0.05;
    std::string verifyVoltagesOpt;
    double verifyTolPct = 7.0;
    int lvbSamples = 6;
    int lvbIntervalMs = 2000;
    bool forceLoadedFlag = false;

    app.add_option("--station-config", configPath, "Path to cal_station.toml");
    app.add_option("-p,--port", portOpt, "RS-485 serial port (e.g. /dev/ttyACM2 or COM3)");
    app.add_option("-b,--baud", baudOpt, "RS-485 baud rate (default 115200)");
    app.add_option("-s,--slave", slaveOpt, "Modbus slave ID (default 1)");
    app.add_option("--dmm", dmmOpt,
                   "DMM URI (scpi://<ip>:5025, usb, usbtmc://auto, serial://<port>, manual, none)");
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

    // Headless group
    app.add_flag("--headless", headlessFlag,
                 "Run non-interactive CLI calibration workflow without FTXUI");
    app.add_option("--mode", modeOpt,
                   "Headless calibration mode: auto|instrumental|self (default auto)");
    app.add_option("--expect-board", expectBoardOpt,
                   "Fail safely if connected board mismatches: any|hvb|lvb");
    app.add_option("--channels", channelsOpt,
                   "Comma-separated channel indices to calibrate/verify (default: all)");
    app.add_flag("--dry-run", dryRunFlag,
                 "Verify board & DMM and print calibration plan without energizing HV (implies --headless)");
    app.add_flag("-y,--yes", yesFlag,
                 "Auto-confirm interactive fixture barriers (required on non-TTY without --barrier-cmd)");
    app.add_option("--barrier-cmd", barrierCmdOpt,
                   "External command invoked at fixture barriers (receives PSB_CALIB_BARRIER/CHANNEL/BOARD_SN)");
    app.add_option("--verify-loads", verifyLoadsOpt,
                   "Load verification spec: none|off|unloaded, <ohms>, or <ch>:<ohms>[,...]");
    app.add_flag("--verify-only", verifyOnlyFlag,
                 "Run only Normal-mode verification without calibrating (implies --headless)");
    app.add_flag("--skip-self-test", skipSelfTestFlag,
                 "Skip soft-reboot and output verification; run immediate NVS & <20V check");
    app.add_flag("--skip-reboot", skipRebootFlag,
                 "Skip soft reboot inside closed-loop self-test");
    app.add_option("--pdf-out", pdfOutOpt,
                   "Explicit output path for single-page A4 PDF (companion JSON shares stem)");
    app.add_flag("--no-report", noReportFlag, "Do not emit PDF/JSON/MD calibration report");
    app.add_flag("--no-ledger", noLedgerFlag, "Do not append to batch_ledger.csv");
    app.add_flag("--save-station-config", saveStationConfigFlag,
                 "Advance SN counter and persist cal_station.toml after a PASS run");
    app.add_option("--step1-countdown-s", step1CountdownSec,
                   "Countdown seconds with bell beep before Step 1 energizes HV");
    app.add_option("--fractions", fractionsOpt,
                   "Comma-separated voltage sweep fractions (default 0.10,0.30,0.50,0.70,0.90)");
    app.add_option("--samples-per-point", samplesPerPointOpt,
                   "Comma-separated sample counts per fraction (default 20,15,10,8,5)");
    app.add_option("--max-voltage", maxVoltageV,
                   "Rated max output voltage in V for jw_hvb sweeps (default 2000)");
    app.add_option("--dmm-nplc", dmmNplc,
                   "DMM DCV integration NPLC (default 10)");
    app.add_option("--dmm-range-v", dmmRangeV,
                   "DMM DCV range in volts (default 2000)");
    app.add_option("--dmm-disconnect-max-v", dmmDisconnectMaxV,
                   "Max residual DMM voltage allowed during Step 1->2 disconnect barrier (default 5)");
    app.add_option("--settle-timeout-ms", settleTimeoutMs,
                   "Voltage settle timeout per sweep point in ms (default 15000)");
    app.add_option("--ramp-down-step-ms", rampDownStepMs,
                   "Reverse ramp-down delay per DAC step in ms (default 500)");
    app.add_option("--max-residual-v", maxResidualV,
                   "Max allowed linear-fit residual in V (default 5.0)");
    app.add_option("--load-suspect-fraction", loadSuspectFraction,
                   "Unloaded current-guard threshold fraction (default 0.05)");
    app.add_option("--verify-voltages", verifyVoltagesOpt,
                   "Comma-separated Normal-mode verification voltages in V (default 600,1200,1800)");
    app.add_option("--verify-tol-pct", verifyTolPct,
                   "Current-verification tolerance percent (default 7.0)");
    app.add_option("--lvb-samples", lvbSamples,
                   "Samples per channel for jw_lvb zero-offset cal (default 6)");
    app.add_option("--lvb-interval-ms", lvbIntervalMs,
                   "Inter-sample delay in ms for jw_lvb zero-offset cal (default 2000)");
    app.add_flag("--force-loaded", forceLoadedFlag,
                 "Override real-load skip guard on jw_lvb channels");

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

    if (headlessFlag || dryRunFlag || verifyOnlyFlag) {
        HeadlessCalOptions hopts;
        hopts.station = cfg;
        hopts.stationConfigPath = configPath;
        hopts.saveStationConfig = saveStationConfigFlag;
        hopts.boardSn = snOpt;
        hopts.dryRun = dryRunFlag;
        hopts.verifyOnly = verifyOnlyFlag;
        hopts.skipSelfTest = skipSelfTestFlag;
        hopts.skipSoftReboot = skipRebootFlag;
        hopts.yes = yesFlag;
        hopts.barrierCmd = barrierCmdOpt;
        hopts.step1CountdownSec = step1CountdownSec;
        hopts.maxVoltageV = maxVoltageV;
        hopts.verifyTolPct = verifyTolPct;
        hopts.explicitPdfPath = pdfOutOpt;
        hopts.noReport = noReportFlag;
        hopts.noLedger = noLedgerFlag;

        std::string parseErr;
        if (!parseHeadlessMode(modeOpt, hopts.mode, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!parseExpectBoard(expectBoardOpt, hopts.expectBoard, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!channelsOpt.empty() && !parseCsvInts(channelsOpt, hopts.channels, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!verifyLoadsOpt.empty() &&
            !parseVerifyLoadsSpec(verifyLoadsOpt, hopts.verifyLoadsEnabled,
                                  hopts.verifyLoadsOhms, hopts.uniformVerifyLoadOhms, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!fractionsOpt.empty() &&
            !parseCsvDoubles(fractionsOpt, hopts.hvbCfg.fractions, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!samplesPerPointOpt.empty() &&
            !parseCsvInts(samplesPerPointOpt, hopts.hvbCfg.samplesPerPoint, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }
        if (!verifyVoltagesOpt.empty() &&
            !parseCsvDoubles(verifyVoltagesOpt, hopts.verifyVoltagesV, &parseErr)) {
            std::cerr << "ERROR: " << parseErr << "\n";
            return 2;
        }

        hopts.hvbCfg.dmmNplc = dmmNplc;
        hopts.hvbCfg.dmmRangeV = dmmRangeV;
        hopts.hvbCfg.dmmDisconnectMaxV = dmmDisconnectMaxV;
        hopts.hvbCfg.settleTimeoutMs = settleTimeoutMs;
        hopts.hvbCfg.rampDownStepMs = rampDownStepMs;
        hopts.hvbCfg.maxResidualV = maxResidualV;
        hopts.hvbCfg.loadSuspectFraction = loadSuspectFraction;

        hopts.lvbCfg.samplesPerChannel = lvbSamples;
        hopts.lvbCfg.interSampleMs = lvbIntervalMs;
        hopts.lvbCfg.forceLoaded = forceLoadedFlag;

        return runHeadlessCalibration(hopts);
    }

    WizardLaunchOptions launch;
    launch.stationConfigPath = configPath;
    launch.config = cfg;
    launch.initialBoardSn = snOpt;
    launch.toolVersion = TOOL_VERSION_STRING;
    return runCalWizard(launch);
}
