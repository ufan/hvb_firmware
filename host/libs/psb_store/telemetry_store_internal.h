#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <sqlite3.h>

#include <cmath>
#include <string>

namespace psb::store::detail {

struct StmtGuard {
    sqlite3_stmt* stmt = nullptr;
    ~StmtGuard() {
        if (stmt) {
            sqlite3_finalize(stmt);
        }
    }
};

inline bool isInMemoryDbPath(const std::string& path) {
    return path == ":memory:" || path.rfind("file::memory:", 0) == 0;
}

inline double voltageScale(int exp) {
    return std::pow(10.0, static_cast<double>(exp));
}

inline double currentScale(int exp) {
    return std::pow(10.0, static_cast<double>(exp));
}

inline std::string colText(sqlite3_stmt* stmt, int col) {
    const auto* txt = sqlite3_column_text(stmt, col);
    if (!txt) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(txt),
                       static_cast<size_t>(sqlite3_column_bytes(stmt, col)));
}

} // namespace psb::store::detail
