// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>
#include <vector>

#include "calibration_workflow.h"

namespace psb::cal::app {

struct HvbChannelCertSummary {
    int ch = 0;
    ChannelCalTriplet beforeCal{};
    ChannelCalTriplet afterCal{};
    double maxResidualV = 0.0;
    std::vector<HvbPointRecord> points;
    std::string loadVerifySummary;
    bool channelPass = false;
};

struct CalCertificateRecord {
    std::string boardSn;
    std::string timestampDisplay; // "YYYY-MM-DD HH:MM:SS"
    std::string timestampCompact; // "YYYYMMDD_HHMMSS"
    std::string dateOnly;         // "YYYY-MM-DD"

    bool isHvb = true;
    bool instrumentalMode = true;
    std::string boardLabel;
    std::string fwProtoLabel;
    std::string fixtureId;
    std::string operatorId;
    std::string reviewerId;
    std::string dmmIdn;
    std::string dmmUri;
    std::string ambientLabel;
    std::string specCriteriaLabel;

    bool overallPass = false;
    std::string overallSummary;
    std::vector<std::string> failureReasons;

    std::vector<HvbChannelCertSummary> hvbChannels;
    std::vector<LvbZeroOffsetChannelResult> lvbChannels;
    std::vector<double> lvbPostVerifyCurrentMa;
    std::vector<bool> lvbPostVerifyPass;

    ClosedLoopSelfTestReport selfTest;
};

struct CalExportOptions {
    std::string outputDir;
    std::string explicitPdfPath; // Optional exact .pdf path (companion .json/.md share stem)
    std::string fontRegularPath;
    std::string fontBoldPath;
    long fontRegularIndex = 0;
    long fontBoldIndex = 0;
    std::vector<std::string> additionalFontDirs;
    bool allowBundledFontSearch = true;
    bool allowOsFontFallback = true;
};

struct CalExportOutcome {
    bool ok = false;
    bool pdfGenerated = false;
    bool usedFallbackMd = false;
    std::string pdfPath;
    std::string jsonPath;
    std::string fallbackMdPath;
    std::string fontUsed;
    std::string warningOrError;
};

class ICalReportExporter {
public:
    virtual ~ICalReportExporter() = default;
    virtual CalExportOutcome exportReport(const CalCertificateRecord& record,
                                          const CalExportOptions& opts) = 0;
};

class PdfWriterReportExporter final : public ICalReportExporter {
public:
    CalExportOutcome exportReport(const CalCertificateRecord& record,
                                  const CalExportOptions& opts) override;
};

// Deterministic sample builders used by CLI `--export-sample-pdf` and unit tests.
CalCertificateRecord makeSampleHvbCertificate(bool pass = true, bool instrumental = true);
CalCertificateRecord makeSampleLvbCertificate(bool pass = true);

} // namespace psb::cal::app
