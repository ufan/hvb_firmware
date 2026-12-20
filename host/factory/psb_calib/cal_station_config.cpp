// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cal_station_config.h"

#include "platform_paths.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace psb::cal::app {

namespace {

void readStringIfPresent(const toml::table& tbl, const char* key, std::string& dst) {
    if (auto v = tbl[key].value<std::string>()) {
        dst = *v;
    }
}

void readIntIfPresent(const toml::table& tbl, const char* key, int& dst) {
    if (auto v = tbl[key].value<int64_t>()) {
        dst = static_cast<int>(*v);
    }
}

void readLongIfPresent(const toml::table& tbl, const char* key, long& dst) {
    if (auto v = tbl[key].value<int64_t>()) {
        dst = static_cast<long>(*v);
    }
}

void readDoubleIfPresent(const toml::table& tbl, const char* key, double& dst) {
    if (auto v = tbl[key].value<double>()) {
        dst = *v;
    } else if (auto vi = tbl[key].value<int64_t>()) {
        dst = static_cast<double>(*vi);
    }
}

} // namespace

std::string defaultCalStationConfigPath() {
    return (fs::path(psb::defaultPsbConfigDir()) / "cal_station.toml").string();
}

std::string defaultCalReportDir() {
    return (fs::path(psb::defaultPsbDataDir()) / "cal_reports").string();
}

CalStationConfig makeDefaultCalStationConfig() {
    CalStationConfig cfg;
    cfg.reportDir = defaultCalReportDir();
    return cfg;
}

std::string CalStationConfig::formatCurrentSn() const {
    const int width = std::max(1, std::min(12, snDigits));
    const int count = std::max(0, snCounter);
    std::ostringstream oss;
    oss << snPrefix << std::setw(width) << std::setfill('0') << count;
    return oss.str();
}

std::string CalStationConfig::advanceAndFormatNextSn() {
    if (snCounter < 0) {
        snCounter = 0;
    }
    ++snCounter;
    return formatCurrentSn();
}

void CalStationConfig::syncSnFromInput(const std::string& enteredSn) {
    if (enteredSn.empty()) {
        return;
    }
    size_t pos = enteredSn.size();
    while (pos > 0 && std::isdigit(static_cast<unsigned char>(enteredSn[pos - 1]))) {
        --pos;
    }
    if (pos < enteredSn.size()) {
        snPrefix = enteredSn.substr(0, pos);
        const std::string digitsStr = enteredSn.substr(pos);
        snDigits = std::max(1, std::min(12, static_cast<int>(digitsStr.size())));
        try {
            snCounter = std::stoi(digitsStr);
        } catch (...) {
            snCounter = 1;
        }
    } else {
        snPrefix = enteredSn + "-";
        snDigits = 2;
        snCounter = 0;
    }
}

bool loadCalStationConfig(const std::string& path,
                          CalStationConfig& out,
                          std::string* errorOut) {
    out = makeDefaultCalStationConfig();
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return true; // First run: return clean defaults
    }

    try {
        const toml::table root = toml::parse_file(path);
        if (const auto* conn = root["connection"].as_table()) {
            readStringIfPresent(*conn, "port", out.port);
            readIntIfPresent(*conn, "baud", out.baud);
            readIntIfPresent(*conn, "slave_id", out.slaveId);
            readStringIfPresent(*conn, "dmm_uri", out.dmmUri);
        }
        if (const auto* station = root["station"].as_table()) {
            readStringIfPresent(*station, "operator_id", out.operatorId);
            readStringIfPresent(*station, "reviewer_id", out.reviewerId);
            readStringIfPresent(*station, "fixture_id", out.fixtureId);
        }
        if (const auto* fix = root["fixture"].as_table()) {
            readStringIfPresent(*fix, "jack_hi_0", out.jackHi0);
            readStringIfPresent(*fix, "jack_gnd_0", out.jackGnd0);
            readStringIfPresent(*fix, "sw_load_0", out.swLoad0);
            readDoubleIfPresent(*fix, "load_ohms_ch0", out.loadOhmsCh0);
            readStringIfPresent(*fix, "jack_hi_1", out.jackHi1);
            readStringIfPresent(*fix, "jack_gnd_1", out.jackGnd1);
            readStringIfPresent(*fix, "sw_load_1", out.swLoad1);
            readDoubleIfPresent(*fix, "load_ohms_ch1", out.loadOhmsCh1);
        }
        if (const auto* output = root["output"].as_table()) {
            readStringIfPresent(*output, "report_dir", out.reportDir);
            readStringIfPresent(*output, "font_regular_path", out.fontRegularPath);
            readStringIfPresent(*output, "font_bold_path", out.fontBoldPath);
            readLongIfPresent(*output, "font_regular_index", out.fontRegularIndex);
            readLongIfPresent(*output, "font_bold_index", out.fontBoldIndex);
        }
        if (const auto* batch = root["batch"].as_table()) {
            readStringIfPresent(*batch, "sn_prefix", out.snPrefix);
            readIntIfPresent(*batch, "sn_counter", out.snCounter);
            readIntIfPresent(*batch, "sn_digits", out.snDigits);
        }
        if (out.reportDir.empty()) {
            out.reportDir = defaultCalReportDir();
        }
        return true;
    } catch (const toml::parse_error& err) {
        if (errorOut) {
            *errorOut = std::string("Failed parsing station config '") + path + "': " + err.what();
        }
        return false;
    } catch (const std::exception& ex) {
        if (errorOut) {
            *errorOut = std::string("Error loading station config '") + path + "': " + ex.what();
        }
        return false;
    }
}

bool saveCalStationConfig(const std::string& path,
                          const CalStationConfig& cfg,
                          std::string* errorOut) {
    try {
        const fs::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
            if (ec) {
                if (errorOut) {
                    *errorOut = "Failed creating config directory '" + p.parent_path().string() +
                                "': " + ec.message();
                }
                return false;
            }
        }

        toml::table root;
        toml::table conn;
        conn.insert("port", cfg.port);
        conn.insert("baud", static_cast<int64_t>(cfg.baud));
        conn.insert("slave_id", static_cast<int64_t>(cfg.slaveId));
        conn.insert("dmm_uri", cfg.dmmUri);
        root.insert("connection", std::move(conn));

        toml::table station;
        station.insert("operator_id", cfg.operatorId);
        station.insert("reviewer_id", cfg.reviewerId);
        station.insert("fixture_id", cfg.fixtureId);
        root.insert("station", std::move(station));

        toml::table fix;
        fix.insert("jack_hi_0", cfg.jackHi0);
        fix.insert("jack_gnd_0", cfg.jackGnd0);
        fix.insert("sw_load_0", cfg.swLoad0);
        fix.insert("load_ohms_ch0", cfg.loadOhmsCh0);
        fix.insert("jack_hi_1", cfg.jackHi1);
        fix.insert("jack_gnd_1", cfg.jackGnd1);
        fix.insert("sw_load_1", cfg.swLoad1);
        fix.insert("load_ohms_ch1", cfg.loadOhmsCh1);
        root.insert("fixture", std::move(fix));

        toml::table output;
        output.insert("report_dir", cfg.reportDir.empty() ? defaultCalReportDir() : cfg.reportDir);
        output.insert("font_regular_path", cfg.fontRegularPath);
        output.insert("font_bold_path", cfg.fontBoldPath);
        output.insert("font_regular_index", static_cast<int64_t>(cfg.fontRegularIndex));
        output.insert("font_bold_index", static_cast<int64_t>(cfg.fontBoldIndex));
        root.insert("output", std::move(output));

        toml::table batch;
        batch.insert("sn_prefix", cfg.snPrefix);
        batch.insert("sn_counter", static_cast<int64_t>(cfg.snCounter));
        batch.insert("sn_digits", static_cast<int64_t>(cfg.snDigits));
        root.insert("batch", std::move(batch));

        std::ofstream ofs(path, std::ios::out | std::ios::trunc);
        if (!ofs) {
            if (errorOut) {
                *errorOut = "Failed opening station config for writing: " + path;
            }
            return false;
        }
        ofs << "# psb-calib Factory Calibration Station Configuration\n" << root << "\n";
        ofs.flush();
        if (!ofs) {
            if (errorOut) {
                *errorOut = "Failed writing station config: " + path;
            }
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        if (errorOut) {
            *errorOut = std::string("Exception saving station config: ") + ex.what();
        }
        return false;
    }
}

} // namespace psb::cal::app
