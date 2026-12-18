// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "openmetrics_format.h"

#include "register_map.h"
#include "store_detail.h"

#include <cmath>
#include <sstream>

namespace psb::store {

namespace {

std::string escapePromLabel(const std::string& val) {
    std::string out;
    out.reserve(val.size());
    for (char c : val) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace

std::string formatOpenMetrics(const psb::svc::ServiceSnapshot& snap,
                              const InfluxSinkStatus& influx,
                              int64_t totalSamples,
                              int64_t dbSizeBytes) {
    std::ostringstream out;
    out << "# HELP psb_channel_voltage_volts Measured channel voltage in Volts\n"
        << "# TYPE psb_channel_voltage_volts gauge\n"
        << "# HELP psb_channel_target_voltage_volts Configured target voltage in Volts\n"
        << "# TYPE psb_channel_target_voltage_volts gauge\n"
        << "# HELP psb_channel_current_amperes Measured channel current in Amperes\n"
        << "# TYPE psb_channel_current_amperes gauge\n"
        << "# HELP psb_channel_status_flags Channel status bitmask\n"
        << "# TYPE psb_channel_status_flags gauge\n"
        << "# HELP psb_channel_active_fault Channel active fault bitmask\n"
        << "# TYPE psb_channel_active_fault gauge\n"
        << "# HELP psb_board_temperature_celsius Board SHT31 temperature in Celsius\n"
        << "# TYPE psb_board_temperature_celsius gauge\n"
        << "# HELP psb_board_humidity_percent Board SHT31 relative humidity in percent\n"
        << "# TYPE psb_board_humidity_percent gauge\n"
        << "# HELP psb_ext_env_status_flags External BME280 sensor status bitmask (0=absent,1=present,2=valid,4=stale,8=fault,16=paused)\n"
        << "# TYPE psb_ext_env_status_flags gauge\n"
        << "# HELP psb_ext_env_temperature_celsius External BME280 temperature in Celsius\n"
        << "# TYPE psb_ext_env_temperature_celsius gauge\n"
        << "# HELP psb_ext_env_humidity_percent External BME280 relative humidity in percent\n"
        << "# TYPE psb_ext_env_humidity_percent gauge\n"
        << "# HELP psb_ext_env_pressure_hpa External BME280 barometric pressure in hPa\n"
        << "# TYPE psb_ext_env_pressure_hpa gauge\n";

    for (const auto& b : snap.boards) {
        const std::string bid = escapePromLabel(b.boardId);
        const double iScale = std::pow(10.0, static_cast<double>(b.systemInfo.currentUnitExp));
        out << "psb_board_online{board=\"" << bid << "\"} "
            << (b.state == psb::svc::BoardConnectionState::Online ? 1 : 0) << "\n";
        out << "psb_board_temperature_celsius{board=\"" << bid << "\"} "
            << detail::formatFloat10g(static_cast<double>(b.systemInfo.boardTempRaw) * 0.1) << "\n";
        out << "psb_board_humidity_percent{board=\"" << bid << "\"} "
            << detail::formatFloat10g(static_cast<double>(b.systemInfo.boardHumidityRaw) * 0.1) << "\n";
        if (b.systemInfo.hasExtEnvSensor()) {
            out << "psb_ext_env_status_flags{board=\"" << bid << "\"} "
                << b.systemInfo.extEnvStatus << "\n";
        }
        const bool extMetricFresh =
            b.state == psb::svc::BoardConnectionState::Online &&
            b.systemInfo.hasExtEnvValidData() &&
            (b.systemInfo.extEnvStatus &
             (psb::ExtEnvStatus::FAULT | psb::ExtEnvStatus::PAUSED | psb::ExtEnvStatus::STALE)) == 0;
        if (extMetricFresh) {
            if (auto tc = b.systemInfo.extEnvTempC()) {
                out << "psb_ext_env_temperature_celsius{board=\"" << bid << "\"} "
                    << detail::formatFloat10g(*tc) << "\n";
            }
            if (auto rh = b.systemInfo.extEnvHumidityPct()) {
                out << "psb_ext_env_humidity_percent{board=\"" << bid << "\"} "
                    << detail::formatFloat10g(*rh) << "\n";
            }
            if (auto pr = b.systemInfo.extEnvPressureHpa()) {
                out << "psb_ext_env_pressure_hpa{board=\"" << bid << "\"} "
                    << detail::formatFloat10g(*pr) << "\n";
            }
        }

        for (const auto& ch : b.channels) {
            const std::string lbl =
                "{board=\"" + bid + "\",ch=\"" + std::to_string(ch.channelIndex) + "\"}";
            out << "psb_channel_voltage_volts" << lbl << " "
                << detail::formatFloat10g(ch.measuredVoltageV(b.systemInfo.voltageUnitExp)) << "\n";
            out << "psb_channel_target_voltage_volts" << lbl << " "
                << detail::formatFloat10g(psb::reg::voltageToV(ch.config.configuredTargetVRaw, b.systemInfo.voltageUnitExp)) << "\n";
            out << "psb_channel_current_amperes" << lbl << " "
                << detail::formatFloat10g(ch.measuredCurrentA(b.systemInfo.currentUnitExp)) << "\n";
            out << "psb_channel_status_flags" << lbl << " " << ch.live.status << "\n";
            out << "psb_channel_active_fault" << lbl << " " << ch.live.activeFault << "\n";
        }
    }

    out << "# HELP psb_monitor_store_samples_total Total channel samples stored in SQLite\n"
        << "# TYPE psb_monitor_store_samples_total counter\n"
        << "psb_monitor_store_samples_total " << totalSamples << "\n"
        << "# HELP psb_monitor_store_size_bytes SQLite database size in bytes\n"
        << "# TYPE psb_monitor_store_size_bytes gauge\n"
        << "psb_monitor_store_size_bytes " << dbSizeBytes << "\n"
        << "# HELP psb_monitor_influx_pushed_rows_total Rows pushed to InfluxDB\n"
        << "# TYPE psb_monitor_influx_pushed_rows_total counter\n"
        << "psb_monitor_influx_pushed_rows_total " << influx.pushedRows << "\n"
        << "# HELP psb_monitor_influx_lag_rows Pending unpushed rows for InfluxDB\n"
        << "# TYPE psb_monitor_influx_lag_rows gauge\n"
        << "psb_monitor_influx_lag_rows " << influx.lagRows << "\n";
    return out.str();
}

} // namespace psb::store
