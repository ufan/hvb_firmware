// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "batch_ledger.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace psb::cal::app {

std::string escapeCsvField(const std::string& field) {
    bool needsQuotes = false;
    for (char c : field) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes) {
        return field;
    }
    std::string out;
    out.reserve(field.size() + 4);
    out.push_back('"');
    for (char c : field) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('"');
    return out;
}

bool appendBatchLedgerCsv(const std::string& csvPath,
                          const BatchLedgerRow& row,
                          std::string* errorOut) {
    try {
        const fs::path p(csvPath);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
            if (ec) {
                if (errorOut) {
                    *errorOut = "Failed creating ledger directory '" + p.parent_path().string() +
                                "': " + ec.message();
                }
                return false;
            }
        }

        std::error_code existEc;
        bool writeHeader = !fs::exists(p, existEc) || fs::file_size(p, existEc) == 0;

        std::ofstream ofs(csvPath, std::ios::out | std::ios::app);
        if (!ofs) {
            if (errorOut) {
                *errorOut = "Failed opening batch ledger CSV for append: " + csvPath;
            }
            return false;
        }

        if (writeHeader) {
            ofs << "timestamp_iso,board_sn,board_variant,hw_revision,fw_version,protocol_version,"
                   "cal_mode,operator_id,fixture_id,dmm_uri,dmm_idn,ambient,nvs_check,"
                   "functional_check,safe_discharge,max_residual_or_offset,load_error,"
                   "overall_verdict,pdf_path,json_path,failure_reason\n";
        }

        ofs << escapeCsvField(row.timestampIso) << ','
            << escapeCsvField(row.boardSn) << ','
            << escapeCsvField(row.boardVariant) << ','
            << escapeCsvField(row.hwRevision) << ','
            << escapeCsvField(row.fwVersion) << ','
            << escapeCsvField(row.protocolVersion) << ','
            << escapeCsvField(row.calMode) << ','
            << escapeCsvField(row.operatorId) << ','
            << escapeCsvField(row.fixtureId) << ','
            << escapeCsvField(row.dmmUri) << ','
            << escapeCsvField(row.dmmIdn) << ','
            << escapeCsvField(row.ambientSummary) << ','
            << (row.nvsCheckPass ? "PASS" : "FAIL") << ','
            << (row.functionalCheckPass ? "PASS" : "FAIL") << ','
            << (row.safeDischargePass ? "PASS" : "FAIL") << ','
            << escapeCsvField(row.maxResidualOrOffset) << ','
            << escapeCsvField(row.loadErrorSummary) << ','
            << escapeCsvField(row.overallVerdict) << ','
            << escapeCsvField(row.pdfPath) << ','
            << escapeCsvField(row.jsonPath) << ','
            << escapeCsvField(row.failureReason) << '\n';

        ofs.flush();
        if (!ofs) {
            if (errorOut) {
                *errorOut = "Failed writing batch ledger CSV row: " + csvPath;
            }
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        if (errorOut) {
            *errorOut = std::string("Exception writing batch ledger CSV: ") + ex.what();
        }
        return false;
    }
}

} // namespace psb::cal::app
