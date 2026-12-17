// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>

namespace psb::cal::app {

struct BatchLedgerRow {
    std::string timestampIso;
    std::string boardSn;
    std::string boardVariant;
    std::string hwRevision;
    std::string fwVersion;
    std::string protocolVersion;
    std::string calMode; // "仪器校准" or "自校准"
    std::string operatorId;
    std::string fixtureId;
    std::string dmmUri;
    std::string dmmIdn;
    std::string ambientSummary;
    bool nvsCheckPass = false;
    bool functionalCheckPass = false;
    bool safeDischargePass = false;
    std::string maxResidualOrOffset;
    std::string loadErrorSummary;
    std::string overallVerdict; // "PASS" or "FAIL"
    std::string pdfPath;
    std::string jsonPath;
    std::string failureReason;
};

std::string escapeCsvField(const std::string& field);

bool appendBatchLedgerCsv(const std::string& csvPath,
                          const BatchLedgerRow& row,
                          std::string* errorOut = nullptr);

} // namespace psb::cal::app
