// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "embedded_assets.h"
#include "influx_push_sink.h"
#include "monitor_backend.h"
#include "monitor_config.h"
#include "monitor_http_server.h"
#include "telemetry_store.h"
#include "test_temp_dir.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <json/json.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <sqlite3.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace psb::monitor;

namespace {

psb::svc::ServiceSnapshot makeSyntheticSnapshot(const std::string& boardId,
                                                int16_t vRaw,
                                                int16_t iRaw,
                                                int16_t targetVRaw,
                                                int16_t opTargetVRaw,
                                                uint16_t status,
                                                uint16_t activeFault,
                                                int16_t boardTempRaw = 254,
                                                uint16_t boardRhRaw = 482) {
    psb::svc::ServiceSnapshot snap;
    snap.serviceInstanceId = "test-monitor";
    snap.topologyRevision = 1;

    psb::svc::BoardSnapshot b;
    b.boardId = boardId;
    b.port = "/dev/ttyUSB2";
    b.baudRate = 115200;
    b.slaveId = 1;
    b.state = psb::svc::BoardConnectionState::Online;
    b.systemInfo.variantId = 1;
    b.systemInfo.boardHwRevision = 1;
    b.systemInfo.currentUnitExp = -10; // 0.1 nA/LSB
    b.systemInfo.supportedChannels = 1;
    b.systemInfo.sysCapFlags = psb::SysCap::ENV_SENSOR | psb::SysCap::EXT_ENV_SENSOR;
    b.systemInfo.boardTempRaw = boardTempRaw;
    b.systemInfo.boardHumidityRaw = boardRhRaw;
    b.systemInfo.extEnvTempRaw = 231;
    b.systemInfo.extEnvHumidityRaw = 445;
    b.systemInfo.extEnvPressureRaw = 10132;
    b.systemInfo.extEnvStatus = psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
    b.systemInfo.uptimeSec = 3600;

    psb::svc::ChannelSnapshot ch;
    ch.boardId = boardId;
    ch.channelIndex = 0;
    ch.name = "CH0";
    ch.online = true;
    ch.capabilityFlags = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                         CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
    ch.live.voltageRaw = vRaw;
    ch.live.currentRaw = iRaw;
    ch.live.operationalTargetVoltageRaw = opTargetVRaw;
    ch.live.status = status;
    ch.live.activeFault = activeFault;
    ch.config.configuredTargetVRaw = targetVRaw;
    b.channels.push_back(ch);

    snap.boards.push_back(std::move(b));
    return snap;
}

// Minimal deterministic POSIX mock HTTP server for testing InfluxPushSink outage recovery
// without touching Drogon's singleton app().
class MockInfluxServer {
public:
    MockInfluxServer() = default;
    ~MockInfluxServer() { stop(); }

    bool start() {
        m_listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (m_listenFd < 0) return false;

        int yes = 1;
        ::setsockopt(m_listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(m_listenFd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        m_port = ntohs(addr.sin_port);
        if (::listen(m_listenFd, 16) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }

        m_stop.store(false);
        m_thread = std::thread([this]() { serveLoop(); });
        return true;
    }

    void stop() {
        m_stop.store(true);
        if (m_listenFd >= 0) {
            ::shutdown(m_listenFd, SHUT_RDWR);
            ::close(m_listenFd);
            m_listenFd = -1;
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    int port() const { return m_port; }
    void setStatusCode(int code) { m_statusCode.store(code); }

    std::vector<std::string> acceptedBodies() const {
        std::lock_guard<std::mutex> lock(m_mu);
        return m_acceptedBodies;
    }

    int totalRequests() const { return m_totalRequests.load(); }

private:
    void serveLoop() {
        while (!m_stop.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(m_listenFd, &rfds);
            timeval tv{0, 50000};
            const int ready = ::select(m_listenFd + 1, &rfds, nullptr, nullptr, &tv);
            if (ready <= 0) {
                continue;
            }
            const int fd = ::accept(m_listenFd, nullptr, nullptr);
            if (fd < 0) {
                continue;
            }
            handleConn(fd);
            ::close(fd);
        }
    }

    void handleConn(int fd) {
        timeval tv{1, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        std::string raw;
        char buf[4096];
        size_t headerEnd = std::string::npos;
        size_t contentLen = 0;

        while (true) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw.append(buf, static_cast<size_t>(n));
            if (headerEnd == std::string::npos) {
                headerEnd = raw.find("\r\n\r\n");
                if (headerEnd != std::string::npos) {
                    const std::string headers = raw.substr(0, headerEnd);
                    auto pos = headers.find("Content-Length:");
                    if (pos == std::string::npos) pos = headers.find("content-length:");
                    if (pos != std::string::npos) {
                        auto lineEnd = headers.find("\r\n", pos);
                        std::string val = headers.substr(pos + 15, lineEnd - (pos + 15));
                        contentLen = static_cast<size_t>(std::stoul(val));
                    }
                }
            }
            if (headerEnd != std::string::npos && raw.size() >= headerEnd + 4 + contentLen) {
                break;
            }
        }

        if (headerEnd == std::string::npos) {
            return;
        }
        m_totalRequests.fetch_add(1);
        const int code = m_statusCode.load();
        const std::string body = raw.substr(headerEnd + 4, contentLen);
        if (code == 204 || code == 200) {
            std::lock_guard<std::mutex> lock(m_mu);
            m_acceptedBodies.push_back(body);
        }

        const std::string statusText = (code == 204) ? "No Content" : "Service Unavailable";
        const std::string resp =
            "HTTP/1.1 " + std::to_string(code) + " " + statusText + "\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)::send(fd, resp.data(), resp.size(), 0);
    }

    int m_listenFd = -1;
    int m_port = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_statusCode{204};
    std::atomic<int> m_totalRequests{0};
    std::thread m_thread;
    mutable std::mutex m_mu;
    std::vector<std::string> m_acceptedBodies;
};

} // namespace

TEST_CASE("MonitorConfig parses listen address and synthesizes single-board topology", "[psb_monitor]") {
    std::string host;
    int port = 0;
    REQUIRE(MonitorConfig::parseListenAddress("0.0.0.0:8080", host, port));
    REQUIRE(host == "0.0.0.0");
    REQUIRE(port == 8080);

    REQUIRE(MonitorConfig::parseListenAddress(":9090", host, port));
    REQUIRE(host == "0.0.0.0");
    REQUIRE(port == 9090);

    REQUIRE_FALSE(MonitorConfig::parseListenAddress("no_port", host, port));

    MonitorConfig cfg;
    cfg.port = "/dev/ttyUSB2";
    cfg.baudRate = 115200;
    cfg.slaveId = 3;
    cfg.boardName = "jw_hvb_revB";
    auto topo = MonitorConfig::synthesizeSingleBoardTopology(cfg);
    REQUIRE(topo.buses.size() == 1);
    REQUIRE(topo.buses[0].port == "/dev/ttyUSB2");
    REQUIRE(topo.buses[0].boards.size() == 1);
    REQUIRE(topo.buses[0].boards[0].slaveId == 3);
    REQUIRE(topo.buses[0].boards[0].nickname == "jw_hvb_revB");

    const std::string tomlPath = psb::test::tempPath("monitor_aliases.toml");
    {
        FILE* fp = std::fopen(tomlPath.c_str(), "wb");
        REQUIRE(fp != nullptr);
        const char* txt =
            "port = \"/dev/ttyUSB2\"\n"
            "baud_rate = 57600\n"
            "slave_id = 2\n"
            "board_id = \"jw_hvb\"\n"
            "db_path = \"/tmp/test_alias.sqlite\"\n"
            "poll_interval_ms = 500\n"
            "influx_batch_size = 250\n"
            "[storage]\n"
            "raw_retention_days = 14\n"
            "rollup_retention_days = 180\n";
        std::fwrite(txt, 1, std::strlen(txt), fp);
        std::fclose(fp);
    }
    auto loaded = MonitorConfig::loadToml(tomlPath);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->baudRate == 57600);
    REQUIRE(loaded->slaveId == 2);
    REQUIRE(loaded->boardName == "jw_hvb");
    REQUIRE(loaded->dbPath == "/tmp/test_alias.sqlite");
    REQUIRE(loaded->pollIntervalMs == 500);
    REQUIRE(loaded->influxBatchSize == 250);
    REQUIRE(loaded->rawRetentionDays == 14);
    REQUIRE(loaded->rollupRetentionDays == 180);
}

TEST_CASE("TelemetryStore WAL ingestion preserves 1s 450 nA micro-spark across 1m rollup and series tiers",
          "[psb_monitor][sqlite]") {
    const std::string dbPath = psb::test::tempPath("spark_rollup.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    // 120 seconds of baseline 1.0 nA (10 raw @ 0.1 nA/LSB) with a single 1s 450.0 nA spark (4500 raw) at t+42s.
    const int64_t t0 = 1700000040000LL; // aligned on a minute boundary
    for (int s = 0; s < 120; ++s) {
        const int16_t iRaw = (s == 42) ? 4500 : 10;
        const auto snap = makeSyntheticSnapshot(
            "jw_hvb", 15000, iRaw, 15000, 15000,
            psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO,
            0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }

    REQUIRE(store.totalSampleCount() == 120);
    REQUIRE(store.dbFileSizeBytes() > 0);

    // Offline snapshots are skipped cleanly so outages create true time gaps without stale-row bloat.
    auto offlineSnap = makeSyntheticSnapshot("jw_hvb", 15000, 10, 15000, 15000, 0, 0);
    offlineSnap.boards[0].state = psb::svc::BoardConnectionState::Offline;
    REQUIRE(store.recordSnapshot(offlineSnap, t0 + 121000LL));
    REQUIRE(store.totalSampleCount() == 120);

    // Raw tier (<= 6h)
    auto rawSeries = store.querySeries("jw_hvb", 0, t0, t0 + 120000LL, 20);
    REQUIRE(rawSeries.tier == "raw");
    REQUIRE(!rawSeries.points.empty());
    double maxRawI = 0.0;
    for (const auto& pt : rawSeries.points) {
        if (pt.iMaxA > maxRawI) maxRawI = pt.iMaxA;
    }
    REQUIRE(maxRawI == Catch::Approx(450e-9).epsilon(1e-6));
    REQUIRE(!rawSeries.env.empty());
    REQUIRE(rawSeries.env[0].boardTempC == Catch::Approx(25.4).epsilon(1e-4));

    // Rollup 1m tier (> 6h span forces channel_rollup_1m)
    const int64_t sevenHoursMs = 7LL * 3600LL * 1000LL;
    auto rollupSeries = store.querySeries("jw_hvb", 0, t0, t0 + sevenHoursMs, 100);
    REQUIRE(rollupSeries.tier == "rollup_1m");
    REQUIRE(!rollupSeries.points.empty());
    double maxRollupI = 0.0;
    for (const auto& pt : rollupSeries.points) {
        if (pt.iMaxA > maxRollupI) maxRollupI = pt.iMaxA;
    }
    REQUIRE(maxRollupI == Catch::Approx(450e-9).epsilon(1e-6));
}

TEST_CASE("TelemetryStore queryHistogram computes accurate Welford mean/stddev/p99 and bins",
          "[psb_monitor][histogram]") {
    const std::string dbPath = psb::test::tempPath("histogram.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700001000000LL;
    // 100 samples: vRaw = 1000 + i (100.0V .. 109.9V), iRaw = 1 + i (0.1 nA .. 10.0 nA)
    for (int i = 0; i < 100; ++i) {
        auto snap = makeSyntheticSnapshot("jw_hvb",
                                          static_cast<int16_t>(1000 + i),
                                          static_cast<int16_t>(1 + i),
                                          1000, 1000,
                                          psb::ChStatus::OUTPUT_ENABLE_ACTIVE, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + i * 1000LL));
    }

    auto hist = store.queryHistogram("jw_hvb", 0, t0, t0 + 100000LL, 20);
    REQUIRE(hist.voltage.sampleCount == 100);
    REQUIRE(hist.voltage.minVal == Catch::Approx(100.0).epsilon(1e-6));
    REQUIRE(hist.voltage.maxVal == Catch::Approx(109.9).epsilon(1e-6));
    REQUIRE(hist.voltage.mean == Catch::Approx(104.95).epsilon(1e-6));
    REQUIRE(hist.voltage.p99 >= 109.7);
    REQUIRE(hist.voltage.bins.size() == 20);

    int64_t vBinSum = 0;
    for (const auto& b : hist.voltage.bins) vBinSum += b.count;
    REQUIRE(vBinSum == 100);

    REQUIRE(hist.current.sampleCount == 100);
    REQUIRE(hist.current.minVal == Catch::Approx(1e-10).epsilon(1e-6));
    REQUIRE(hist.current.maxVal == Catch::Approx(100e-10).epsilon(1e-6));
    REQUIRE(hist.current.stddev > 0.0);
}

TEST_CASE("TelemetryStore searchEpisodes groups contiguous spikes, faults, tracking errors, and events",
          "[psb_monitor][search]") {
    const std::string dbPath = psb::test::tempPath("episodes.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700002000000LL;
    for (int s = 0; s < 30; ++s) {
        int16_t iRaw = 10;
        int16_t vRaw = 10000;
        uint16_t fault = 0;
        // Episode 1 spike: s = 2, 3, 4 (3 contiguous 1s ticks)
        if (s >= 2 && s <= 4) iRaw = 2500;
        // Episode 2 spike: s = 12, 13 (gap = 8s > 2500ms -> separate episode)
        if (s >= 12 && s <= 13) iRaw = 4500;
        // Fault episode: s = 20, 21
        if (s == 20 || s == 21) fault = psb::FaultCause::CURRENT;
        // Tracking error episode: s = 25, 26
        if (s == 25 || s == 26) vRaw = 9500;

        auto snap = makeSyntheticSnapshot(
            "jw_hvb", vRaw, iRaw, 10000, 10000,
            psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO,
            fault);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }

    psb::svc::ServiceEvent ev;
    ev.sequence = 7;
    ev.kind = psb::svc::ServiceEventKind::CommandFinished;
    ev.source = "jw_hvb";
    ev.text = "target voltage updated to 1000V";
    REQUIRE(store.recordEvent(ev, t0 + 15000LL));

    auto spikes = store.searchEpisodes("jw_hvb", 0, "spike", t0, t0 + 30000LL, 1000, 20, "", 50);
    REQUIRE(spikes.size() == 2);
    // Ordered newest first
    REQUIRE(spikes[0].startMs == t0 + 12000LL);
    REQUIRE(spikes[0].sampleCount == 2);
    REQUIRE(spikes[0].peakIA == Catch::Approx(450e-9).epsilon(1e-6));
    REQUIRE(spikes[1].startMs == t0 + 2000LL);
    REQUIRE(spikes[1].sampleCount == 3);

    auto faults = store.searchEpisodes("jw_hvb", 0, "fault", t0, t0 + 30000LL, 1000, 20, "", 50);
    REQUIRE(faults.size() == 1);
    REQUIRE(faults[0].sampleCount == 2);
    REQUIRE(faults[0].faultOr == psb::FaultCause::CURRENT);

    auto tracking = store.searchEpisodes("jw_hvb", 0, "tracking", t0, t0 + 30000LL, 1000, 200, "", 50);
    REQUIRE(tracking.size() == 1);
    REQUIRE(tracking[0].sampleCount == 2);
    REQUIRE(tracking[0].maxVErrV == Catch::Approx(50.0).epsilon(1e-4));

    auto events = store.searchEpisodes("jw_hvb", 0, "event", t0, t0 + 30000LL, 1000, 20, "1000V", 50);
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].summary.find("1000V") != std::string::npos);
}

TEST_CASE("TelemetryStore spike detector exempts ramping, RC discharge tails, and steady DC loads",
          "[psb_monitor][search][spike]") {
    const std::string dbPath = psb::test::tempPath("ramp_exempt_spikes.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700002500000LL;
    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;
    const uint16_t kRamp = kOn | psb::ChStatus::RAMPING_ACTIVE;

    // 0..9s: OFF idle (0 V, 0 nA)
    for (int s = 0; s < 10; ++s) {
        auto snap = makeSyntheticSnapshot("jw_hvb", 2, -1, 1000, 0, psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    // 10..16s: Ramp up 0 -> 100V with displacement/load current ramping up to 120 nA (1200 raw)
    for (int s = 10; s <= 16; ++s) {
        const int16_t v = static_cast<int16_t>((s - 9) * 140);
        const int16_t i = static_cast<int16_t>((s - 9) * 170);
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, v, kRamp, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    // 17..79s: Steady 100V on 1 GOhm load (~101.9 nA = 1019 raw), with ONE true micro-spark at s=48 (+45 nA -> 1469 raw)
    for (int s = 17; s < 80; ++s) {
        const int16_t i = (s == 48) ? 1469 : 1019;
        auto snap = makeSyntheticSnapshot("jw_hvb", 998, i, 1000, 1000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    // 80..86s: Ramp down 100 -> 0V
    for (int s = 80; s <= 86; ++s) {
        const int16_t v = static_cast<int16_t>((86 - s) * 150);
        const int16_t i = static_cast<int16_t>((86 - s) * 150);
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, v, kRamp, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    // 87..94s: Post-ramp RC capacitive discharge tail after RAMPING_ACTIVE clears
    const int16_t tailV[] = {77, 41, 24, 15, 10, 7, 5, 2};
    const int16_t tailI[] = {74, 40, 21, 13, 8, 5, 3, -1};
    for (int k = 0; k < 8; ++k) {
        auto snap = makeSyntheticSnapshot("jw_hvb", tailV[k], tailI[k], 1000, 0, psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + (87 + k) * 1000LL));
    }

    // 95..110s: Post-ramp analog HV slew while OUTPUT_ENABLE_ACTIVE is ON and RAMPING_ACTIVE already cleared
    // (simulates HV DC-DC / filter capacitor finishing slew after DAC target reached)
    for (int k = 0; k < 16; ++k) {
        const int16_t v = static_cast<int16_t>(900 + k * 6); // +0.6V/s slew while outEn=1
        const int16_t i = static_cast<int16_t>(1020 + (16 - k) * 30); // decaying charging current
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, 1000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + (95 + k) * 1000LL));
    }

    // Legacy BoardSnapshotUpdated event must be filtered out of queries.
    psb::svc::ServiceEvent noisy;
    noisy.sequence = 1;
    noisy.kind = psb::svc::ServiceEventKind::BoardSnapshotUpdated;
    noisy.source = "jw_hvb";
    noisy.text = "snapshot updated";
    REQUIRE(store.recordEvent(noisy, t0 + 30000LL));
    REQUIRE(store.queryEvents(t0, t0 + 120000LL, 50).empty());

    // Add 40 normal audit events to verify kind="anomalies" does NOT let events evict real spikes.
    for (int e = 0; e < 40; ++e) {
        psb::svc::ServiceEvent ev;
        ev.sequence = static_cast<uint64_t>(10 + e);
        ev.kind = psb::svc::ServiceEventKind::CommandFinished;
        ev.source = "jw_hvb";
        ev.text = "routine command";
        REQUIRE(store.recordEvent(ev, t0 + 100000LL + e * 100LL));
    }

    // Only the true steady-state micro-spark at s=48 should be detected (threshold 5 nA = 50 raw).
    auto spikes = store.searchEpisodes("jw_hvb", 0, "spike", t0, t0 + 120000LL, 50, 20, "", 50);
    REQUIRE(spikes.size() == 1);
    REQUIRE(spikes[0].startMs == t0 + 48000LL);
    REQUIRE(spikes[0].peakIA == Catch::Approx(146.9e-9).epsilon(1e-5));

    // kind="anomalies" never returns service_events (40 newer events must not evict the real spike).
    auto anoms = store.searchEpisodes("jw_hvb", 0, "anomalies", t0, t0 + 120000LL, 50, 20, "", 20);
    bool foundSpike = false;
    for (const auto& ep : anoms) {
        REQUIRE(ep.kind != "event");
        if (ep.kind == "spike" && ep.startMs == t0 + 48000LL) {
            foundSpike = true;
        }
    }
    REQUIRE(foundSpike);

    // Zero false tracking errors during ramp-up, ramp-down, or discharge tail.
    auto tracking = store.searchEpisodes("jw_hvb", 0, "tracking", t0, t0 + 95000LL, 50, 20, "", 50);
    REQUIRE(tracking.empty());
}

TEST_CASE("TelemetryStore exportCsv preserves 1e-10 A precision and VACUUM INTO creates valid snapshot",
          "[psb_monitor][export]") {
    const std::string dbPath = psb::test::tempPath("export.sqlite");
    const std::string backupPath = psb::test::tempPath("export_backup.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700003000000LL;
    auto snap = makeSyntheticSnapshot("jw_hvb", 1000, 1, 1000, 1000,
                                      psb::ChStatus::OUTPUT_ENABLE_ACTIVE, 0);
    REQUIRE(store.recordSnapshot(snap, t0));

    const std::string csv = store.exportCsv("jw_hvb", 0, t0 - 1000, t0 + 1000);
    REQUIRE(csv.find("ts_ms,board_id,ch,online") == 0);
    REQUIRE(csv.find(",1e-10,") != std::string::npos);

    REQUIRE(store.createSnapshotBackup(backupPath, err));
    REQUIRE(std::filesystem::exists(backupPath));

    sqlite3* checkDb = nullptr;
    REQUIRE(sqlite3_open_v2(backupPath.c_str(), &checkDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(checkDb, "SELECT COUNT(*) FROM channel_samples;", -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    REQUIRE(sqlite3_column_int64(stmt, 0) == 1);
    sqlite3_finalize(stmt);
    sqlite3_close_v2(checkDb);
}

TEST_CASE("InfluxPushSink formats Line Protocol accurately including 1e-10 A and OpenMetrics",
          "[psb_monitor][influx]") {
    UnpushedChannelRow ch;
    ch.boardId = "jw_hvb revB";
    ch.ch = 0;
    ch.tsMs = 1700000000123LL;
    ch.currentUnitExp = -10;
    ch.vRaw = 15005;
    ch.targetVRaw = 15000;
    ch.iRaw = 1; // 1e-10 A
    ch.statusFlags = 3;
    ch.activeFault = 0;

    const std::string line = InfluxPushSink::formatChannelLine(ch);
    REQUIRE(line ==
            "psb_channel,board=jw_hvb\\ revB,ch=0 v_meas=1500.5,v_target=1500,"
            "i_meas_a=1e-10,status=3i,fault=0i 1700000000123");

    REQUIRE(InfluxPushSink::extractBaseUrl("http://192.168.101.200:8086/api/v2/write") ==
            "http://192.168.101.200:8086");

    // Verify OpenMetrics also formats 1e-10 A without truncation.
    auto snap = makeSyntheticSnapshot("jw_hvb", 15005, 1, 15000, 15000, 3, 0);
    const std::string metrics = MonitorHttpServer::formatOpenMetrics(snap, InfluxSinkStatus{}, 1, 4096);
    REQUIRE(metrics.find("psb_channel_current_amperes{board=\"jw_hvb\",ch=\"0\"} 1e-10\n") != std::string::npos);

    // Verify embedded asset gzip + zlib inflate fallback works.
    const auto* indexAsset = findEmbeddedAsset("/");
    REQUIRE(indexAsset != nullptr);
    std::string inflated;
    REQUIRE(MonitorHttpServer::gunzipBytes(indexAsset->gzipData, indexAsset->gzipSize, inflated));
    REQUIRE(inflated.find("PSB Monitor") != std::string::npos);
}

TEST_CASE("InfluxPushSink recovers cleanly from 503 outage to 204 backfill with zero drops or duplicates",
          "[psb_monitor][influx][recovery]") {
    const std::string dbPath = psb::test::tempPath("influx_recovery.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    MockInfluxServer server;
    REQUIRE(server.start());
    server.setStatusCode(503);

    // Insert 12 snapshots while InfluxDB is returning 503.
    const int64_t t0 = 1700004000000LL;
    for (int i = 0; i < 12; ++i) {
        auto snap = makeSyntheticSnapshot("jw_hvb", 1000 + i, 5 + i, 1000, 1000, 3, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + i * 1000LL));
    }

    InfluxSinkConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(server.port());
    cfg.org = "jianwei";
    cfg.bucket = "psb_test";
    cfg.token = "test-token";
    cfg.batchSize = 5;
    cfg.intervalMs = 80;
    cfg.requestTimeoutSec = 2.0;

    InfluxPushSink sink(store, cfg);
    sink.start();

    // Wait for at least one failed attempt during outage.
    for (int i = 0; i < 30 && server.totalRequests() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(server.totalRequests() >= 1);
    REQUIRE(server.acceptedBodies().empty());
    REQUIRE(store.unpushedRowCount(cfg.sinkName) == 24); // 12 channel + 12 board rows

    // Recover InfluxDB -> 204 No Content.
    server.setStatusCode(204);
    for (int i = 0; i < 60 && store.unpushedRowCount(cfg.sinkName) > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    sink.stop();
    server.stop();

    REQUIRE(store.unpushedRowCount(cfg.sinkName) == 0);
    const auto st = sink.status();
    REQUIRE(st.connected);
    REQUIRE(st.pushedRows == 24);

    // Count exact unique channel & board lines received (0 drops, 0 duplicates).
    int chLines = 0;
    int bdLines = 0;
    for (const auto& body : server.acceptedBodies()) {
        size_t start = 0;
        while (start < body.size()) {
            auto end = body.find('\n', start);
            if (end == std::string::npos) end = body.size();
            const std::string line = body.substr(start, end - start);
            if (line.rfind("psb_channel,", 0) == 0) chLines++;
            if (line.rfind("psb_board,", 0) == 0) bdLines++;
            start = end + 1;
        }
    }
    REQUIRE(chLines == 12);
    REQUIRE(bdLines == 12);
}

namespace {

int reserveLoopbackPort() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    socklen_t len = sizeof(addr);
    REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    const int port = ntohs(addr.sin_port);
    ::close(fd);
    return port;
}

struct TestHttpResponse {
    int status = 0;
    std::string headers;
    std::string body;
    Json::Value json;
};

TestHttpResponse sendLoopbackHttp(int port,
                                  const std::string& method,
                                  const std::string& path,
                                  const std::string& body = {},
                                  const std::string& contentType = "application/json",
                                  int timeoutMs = 2000) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return {};
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }

    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::ostringstream req;
    req << method << " " << path << " HTTP/1.1\r\n"
        << "Host: 127.0.0.1:" << port << "\r\n"
        << "Connection: close\r\n";
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") {
        req << "Content-Type: " << contentType << "\r\n"
            << "Content-Length: " << body.size() << "\r\n";
    }
    req << "\r\n" << body;

    const std::string wire = req.str();
    size_t sent = 0;
    while (sent < wire.size()) {
        const ssize_t n = ::send(fd, wire.data() + sent, wire.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            ::close(fd);
            return {};
        }
        sent += static_cast<size_t>(n);
    }

    std::string raw;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        raw.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);

    TestHttpResponse out;
    std::istringstream statusStream(raw);
    std::string httpVer;
    statusStream >> httpVer >> out.status;

    const auto hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd != std::string::npos) {
        out.headers = raw.substr(0, hdrEnd);
        out.body = raw.substr(hdrEnd + 4);
    }

    if (!out.body.empty()) {
        Json::CharReaderBuilder rb;
        std::string errs;
        std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
        (void)reader->parse(out.body.data(),
                            out.body.data() + out.body.size(),
                            &out.json,
                            &errs);
    }
    return out;
}

std::string jsonStr(const Json::Value& v) {
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    return Json::writeString(wb, v);
}

} // namespace

TEST_CASE("InProcessServiceBackend zero-config startup boots cleanly with 0 boards and persists default topology",
          "[psb_monitor][zero_config]") {
    MonitorConfig defaultStemCfg;
    defaultStemCfg.dbPath = "/var/lib/psb-monitor/psb_monitor.sqlite";
    REQUIRE(MonitorConfig::resolveTopologyPath(defaultStemCfg) ==
            "/var/lib/psb-monitor/topology.toml");

    MonitorConfig zeroCfg;
    zeroCfg.dbPath = psb::test::tempPath("zero_config_boot.sqlite");
    const std::string expectedTopoPath = MonitorConfig::resolveTopologyPath(zeroCfg);
    REQUIRE(expectedTopoPath.find("zero_config_boot.topology.toml") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove(expectedTopoPath, ec);
    REQUIRE_FALSE(std::filesystem::exists(expectedTopoPath));

    std::string err;
    InProcessServiceBackend backend(zeroCfg);
    REQUIRE(backend.init(err));
    REQUIRE(err.empty());
    REQUIRE(backend.topologyPath() == expectedTopoPath);
    REQUIRE(std::filesystem::exists(expectedTopoPath));

    REQUIRE(backend.start());
    const auto snap = backend.snapshot();
    REQUIRE(snap.boards.empty());
    REQUIRE(snap.topologyPath == expectedTopoPath);
    REQUIRE(backend.topologyConfig().totalBoardCount() == 0);
    backend.stop();

    // Also verify quick-start --port seeds persistent topology on first boot and preserves
    // subsequent Web-UI additions across restarts instead of wiping back to 1 board.
    MonitorConfig upgradeCfg;
    upgradeCfg.dbPath = psb::test::tempPath("quickstart_upgrade.sqlite");
    upgradeCfg.port = "/dev/does-not-exist-psb-quickstart-1";
    upgradeCfg.baudRate = 115200;
    upgradeCfg.slaveId = 1;
    upgradeCfg.boardName = "hvb-initial";
    const std::string upgradeTopoPath = MonitorConfig::resolveTopologyPath(upgradeCfg);
    std::filesystem::remove(upgradeTopoPath, ec);

    {
        InProcessServiceBackend b1(upgradeCfg);
        REQUIRE(b1.init(err));
        REQUIRE(b1.topologyConfig().totalBoardCount() == 1);
        const auto addRes = b1.addBoard("bus2",
                                        "/dev/does-not-exist-psb-quickstart-2",
                                        115200,
                                        2,
                                        "lvb-added",
                                        true);
        REQUIRE(addRes.status == psb::svc::ServiceCommandStatus::Completed);
        REQUIRE(b1.topologyConfig().totalBoardCount() == 2);
        b1.stop();
    }
    {
        InProcessServiceBackend b2(upgradeCfg);
        REQUIRE(b2.init(err));
        REQUIRE(b2.topologyConfig().totalBoardCount() == 2);
        b2.stop();
    }
}

TEST_CASE("TelemetryStore renameBoard preserves raw, 1m rollup, and episode history and rejects collisions",
          "[psb_monitor][sqlite][rename]") {
    const std::string dbPath = psb::test::tempPath("rename_board.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700010000000LL;
    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;

    // Record 40 samples under "hvb-old" including a 350 nA spike at s = 20.
    for (int s = 0; s < 40; ++s) {
        const int16_t iRaw = (s == 20) ? 3500 : 10;
        auto snap = makeSyntheticSnapshot("hvb-old", 12000, iRaw, 12000, 12000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }

    // Record 5 samples under a separate board "hvb-occupied".
    for (int s = 0; s < 5; ++s) {
        auto snap = makeSyntheticSnapshot("hvb-occupied", 5000, 20, 5000, 5000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    REQUIRE(store.totalSampleCount() == 45);

    // Collision onto already-populated board must be rejected cleanly.
    std::string renameErr;
    REQUIRE_FALSE(store.canRenameBoard("hvb-old", "hvb-occupied", renameErr));
    REQUIRE(!renameErr.empty());
    renameErr.clear();
    REQUIRE_FALSE(store.renameBoard("hvb-old", "hvb-occupied", renameErr));
    REQUIRE(!renameErr.empty());

    // Offline board with 0 historical rows renames trivially.
    renameErr.clear();
    REQUIRE(store.canRenameBoard("offline-never-sampled", "offline-new-name", renameErr));
    REQUIRE(store.renameBoard("offline-never-sampled", "offline-new-name", renameErr));

    // Valid rename "hvb-old" -> "hvb-renamed" migrates 100% of raw, rollup_1m, and episodes.
    renameErr.clear();
    REQUIRE(store.canRenameBoard("hvb-old", "hvb-renamed", renameErr));
    REQUIRE(store.renameBoard("hvb-old", "hvb-renamed", renameErr));
    REQUIRE(renameErr.empty());

    // Old name now has 0 series points; new name owns all 40 historical samples.
    REQUIRE(store.querySeries("hvb-old", 0, t0, t0 + 40000LL, 50).points.empty());

    const auto rawSeries = store.querySeries("hvb-renamed", 0, t0, t0 + 40000LL, 100);
    REQUIRE(rawSeries.tier == "raw");
    int64_t rawCount = 0;
    double rawPeakI = 0.0;
    for (const auto& pt : rawSeries.points) {
        rawCount += pt.sampleCount;
        if (pt.iMaxA > rawPeakI) rawPeakI = pt.iMaxA;
    }
    REQUIRE(rawCount == 40);
    REQUIRE(rawPeakI == Catch::Approx(350e-9).epsilon(1e-6));

    const auto rollupSeries =
        store.querySeries("hvb-renamed", 0, t0, t0 + 7LL * 3600LL * 1000LL, 100);
    REQUIRE(rollupSeries.tier == "rollup_1m");
    REQUIRE(!rollupSeries.points.empty());
    double rollupPeakI = 0.0;
    int64_t rollupCount = 0;
    for (const auto& pt : rollupSeries.points) {
        rollupCount += pt.sampleCount;
        if (pt.iMaxA > rollupPeakI) rollupPeakI = pt.iMaxA;
    }
    REQUIRE(rollupCount == 40);
    REQUIRE(rollupPeakI == Catch::Approx(350e-9).epsilon(1e-6));

    const auto spikes =
        store.searchEpisodes("hvb-renamed", 0, "spike", t0, t0 + 40000LL, 50, 20, "", 20);
    REQUIRE(spikes.size() == 1);
    REQUIRE(spikes[0].boardId == "hvb-renamed");
    REQUIRE(spikes[0].startMs == t0 + 20000LL);
    REQUIRE(spikes[0].peakIA == Catch::Approx(350e-9).epsilon(1e-6));

    // Appending new snapshots under "hvb-renamed" seamlessly shares the same board_pk.
    auto postSnap = makeSyntheticSnapshot("hvb-renamed", 12000, 12, 12000, 12000, kOn, 0);
    REQUIRE(store.recordSnapshot(postSnap, t0 + 41000LL));
    REQUIRE(store.totalSampleCount() == 46);
    const auto combined = store.querySeries("hvb-renamed", 0, t0, t0 + 45000LL, 100);
    int64_t combinedCount = 0;
    for (const auto& pt : combined.points) combinedCount += pt.sampleCount;
    REQUIRE(combinedCount == 41);
}

TEST_CASE("MonitorHttpServer end-to-end serial and topology REST API with SQLite rename and TOML round-trip",
          "[psb_monitor][http][topology]") {
    const std::string dbPath = psb::test::tempPath("http_topology_e2e.sqlite");
    const std::string expectedTopoPath = [&]() {
        MonitorConfig tmp;
        tmp.dbPath = dbPath;
        return MonitorConfig::resolveTopologyPath(tmp);
    }();
    std::error_code ec;
    std::filesystem::remove(expectedTopoPath, ec);

    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    // Pre-seed SQLite telemetry history for "hvb-alpha" (12 samples) and "hvb-taken" (2 samples).
    const int64_t t0 = 1700020000000LL;
    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;
    for (int s = 0; s < 12; ++s) {
        auto snap = makeSyntheticSnapshot("hvb-alpha", 10000, 15, 10000, 10000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    for (int s = 0; s < 2; ++s) {
        auto snap = makeSyntheticSnapshot("hvb-taken", 8000, 10, 8000, 8000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }

    const int httpPort = reserveLoopbackPort();
    MonitorConfig cfg;
    cfg.listenHost = "127.0.0.1";
    cfg.listenPort = httpPort;
    cfg.dbPath = dbPath;
    cfg.pollIntervalMs = 1000;

    InProcessServiceBackend backend(cfg);
    REQUIRE(backend.init(err));
    REQUIRE(backend.start());

    MonitorHttpServer httpServer(cfg, backend, store, nullptr);
    struct ServerGuard {
        MonitorHttpServer& server;
        InProcessServiceBackend& backend;
        ~ServerGuard() {
            server.stop();
            backend.stop();
        }
    } guard{httpServer, backend};

    REQUIRE(httpServer.start());

    // Wait for Drogon listener to accept loopback requests.
    TestHttpResponse health;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        health = sendLoopbackHttp(httpPort, "GET", "/api/health");
        if (health.status == 200) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(health.status == 200);
    REQUIRE(health.json["boardsTotal"].asInt() == 0);
    REQUIRE(health.json["retention"].isObject());
    REQUIRE(health.json["retention"]["rawRetentionDays"].asInt() == 7);
    REQUIRE(health.json["retention"]["rollupRetentionDays"].asInt() == 90);

    // 0. POST /api/storage/retention validation & persistence
    {
        Json::Value badRet(Json::objectValue);
        badRet["rawRetentionDays"] = -1;
        badRet["rollupRetentionDays"] = 90;
        const auto badResp = sendLoopbackHttp(httpPort, "POST", "/api/storage/retention", jsonStr(badRet));
        REQUIRE(badResp.status == 400);
        REQUIRE_FALSE(badResp.json["ok"].asBool());

        Json::Value okRet(Json::objectValue);
        okRet["rawRetentionDays"] = 14;
        okRet["rollupRetentionDays"] = 180;
        const auto okResp = sendLoopbackHttp(httpPort, "POST", "/api/storage/retention", jsonStr(okRet));
        REQUIRE(okResp.status == 200);
        REQUIRE(okResp.json["ok"].asBool());
        REQUIRE(okResp.json["retention"]["rawRetentionDays"].asInt() == 14);
        REQUIRE(okResp.json["retention"]["rollupRetentionDays"].asInt() == 180);
    }

    // 1. GET /api/serial/ports
    const auto portsResp = sendLoopbackHttp(httpPort, "GET", "/api/serial/ports");
    REQUIRE(portsResp.status == 200);
    REQUIRE(portsResp.json["ok"].asBool());
    REQUIRE(portsResp.json["ports"].isArray());
    REQUIRE(portsResp.json["baudRates"].isArray());
    bool found115200 = false;
    for (const auto& b : portsResp.json["baudRates"]) {
        if (b.asInt() == 115200) found115200 = true;
    }
    REQUIRE(found115200);

    // 2. POST /api/serial/scan validation (400 on inverted range, error on non-existent fake port)
    {
        Json::Value badScan(Json::objectValue);
        badScan["port"] = "/dev/does-not-exist-psb-http-1";
        badScan["startSlaveId"] = 10;
        badScan["endSlaveId"] = 2;
        const auto badResp = sendLoopbackHttp(httpPort, "POST", "/api/serial/scan", jsonStr(badScan));
        REQUIRE(badResp.status == 400);
        REQUIRE_FALSE(badResp.json["ok"].asBool());
    }

    // 3. POST /api/topology/boards (add 2 boards across 2 fake ports with auto busName + channelAliases)
    {
        Json::Value b1(Json::objectValue);
        b1["port"] = "/dev/does-not-exist-psb-http-1";
        b1["baudRate"] = 115200;
        b1["slaveId"] = 1;
        b1["boardId"] = "hvb-alpha";
        b1["channelAliases"].append("drift");
        b1["channelAliases"].append("anode");
        const auto r1 = sendLoopbackHttp(httpPort, "POST", "/api/topology/boards", jsonStr(b1));
        REQUIRE(r1.status == 200);
        REQUIRE(r1.json["ok"].asBool());

        Json::Value b2(Json::objectValue);
        b2["port"] = "/dev/does-not-exist-psb-http-2";
        b2["slaveId"] = 3;
        b2["boardId"] = "lvb-beta";
        const auto r2 = sendLoopbackHttp(httpPort, "POST", "/api/topology/boards", jsonStr(b2));
        REQUIRE(r2.status == 200);
        REQUIRE(r2.json["ok"].asBool());
    }

    // Verify /api/snapshot includes topologyPath, buses, busName, and channelAliases.
    {
        const auto snapResp = sendLoopbackHttp(httpPort, "GET", "/api/snapshot");
        REQUIRE(snapResp.status == 200);
        REQUIRE(snapResp.json["topologyPath"].asString() == expectedTopoPath);
        REQUIRE(snapResp.json["buses"].size() == 2);
        REQUIRE(snapResp.json["buses"][0]["name"].asString() == "bus1");
        REQUIRE(snapResp.json["buses"][1]["name"].asString() == "bus2");
        REQUIRE(snapResp.json["boards"].size() == 2);
        REQUIRE(snapResp.json["boards"][0]["boardId"].asString() == "hvb-alpha");
        REQUIRE(snapResp.json["boards"][0]["busName"].asString() == "bus1");
        REQUIRE(snapResp.json["boards"][0]["channelAliases"].size() == 2);
        REQUIRE(snapResp.json["boards"][0]["channelAliases"][0].asString() == "drift");
    }

    // 4. Groups CRUD: POST /api/topology/groups + /channels + PATCH alias & group rename
    {
        Json::Value gReq(Json::objectValue);
        gReq["groupId"] = "muon-plane";
        const auto gr = sendLoopbackHttp(httpPort, "POST", "/api/topology/groups", jsonStr(gReq));
        REQUIRE(gr.status == 200);
        REQUIRE(gr.json["ok"].asBool());

        Json::Value gcReq(Json::objectValue);
        gcReq["boardId"] = "hvb-alpha";
        gcReq["ch"] = 0;
        gcReq["alias"] = "drift-ch";
        const auto gcr = sendLoopbackHttp(
            httpPort, "POST", "/api/topology/groups/muon-plane/channels", jsonStr(gcReq));
        REQUIRE(gcr.status == 200);

        Json::Value renAlias(Json::objectValue);
        renAlias["nextAlias"] = "drift-top";
        const auto rar = sendLoopbackHttp(
            httpPort, "PATCH", "/api/topology/groups/muon-plane/channels/drift-ch", jsonStr(renAlias));
        REQUIRE(rar.status == 200);

        Json::Value renGrp(Json::objectValue);
        renGrp["nextGroupId"] = "muon-layer-1";
        const auto rgr =
            sendLoopbackHttp(httpPort, "PATCH", "/api/topology/groups/muon-plane", jsonStr(renGrp));
        REQUIRE(rgr.status == 200);
    }

    // 5. PATCH /api/topology/boards/{id}: verify SQLite collision returns 409, then valid rename
    //    migrates SQLite history AND updates channelAliases + group board reference!
    {
        Json::Value collide(Json::objectValue);
        collide["nextBoardId"] = "hvb-taken";
        const auto colResp =
            sendLoopbackHttp(httpPort, "PATCH", "/api/topology/boards/hvb-alpha", jsonStr(collide));
        REQUIRE(colResp.status == 409);
        REQUIRE_FALSE(colResp.json["ok"].asBool());

        Json::Value patchReq(Json::objectValue);
        patchReq["nextBoardId"] = "hvb-top";
        patchReq["channelAliases"].append("cathode");
        patchReq["channelAliases"].append("mesh");
        const auto pr =
            sendLoopbackHttp(httpPort, "PATCH", "/api/topology/boards/hvb-alpha", jsonStr(patchReq));
        REQUIRE(pr.status == 200);
        REQUIRE(pr.json["ok"].asBool());

        const std::string histUrl = "/api/history/series?board=hvb-top&ch=0&from=" +
                                    std::to_string(t0) + "&to=" + std::to_string(t0 + 20000LL) +
                                    "&buckets=100";
        const auto histResp = sendLoopbackHttp(httpPort, "GET", histUrl);
        REQUIRE(histResp.status == 200);
        int64_t migratedCount = 0;
        for (const auto& pt : histResp.json["points"]) {
            migratedCount += pt["sampleCount"].asInt64();
        }
        REQUIRE(migratedCount == 12);
    }

    // 6. GET /api/topology & GET /api/export/topology.toml
    const auto topoGet = sendLoopbackHttp(httpPort, "GET", "/api/topology");
    REQUIRE(topoGet.status == 200);
    REQUIRE(topoGet.json["ok"].asBool());
    REQUIRE(topoGet.json["topologyPath"].asString() == expectedTopoPath);
    REQUIRE(topoGet.json["buses"].size() == 2);
    REQUIRE(topoGet.json["buses"][0]["boards"][0]["boardId"].asString() == "hvb-top");
    REQUIRE(topoGet.json["buses"][0]["boards"][0]["channelAliases"][0].asString() == "cathode");
    REQUIRE(topoGet.json["groups"].size() == 1);
    REQUIRE(topoGet.json["groups"][0]["groupId"].asString() == "muon-layer-1");
    REQUIRE(topoGet.json["groups"][0]["channels"][0]["boardId"].asString() == "hvb-top");
    REQUIRE(topoGet.json["groups"][0]["channels"][0]["alias"].asString() == "drift-top");

    const auto exported = sendLoopbackHttp(httpPort, "GET", "/api/export/topology.toml");
    REQUIRE(exported.status == 200);
    REQUIRE(exported.headers.find("application/toml") != std::string::npos);
    REQUIRE(exported.body.find("hvb-top") != std::string::npos);
    REQUIRE(exported.body.find("muon-layer-1") != std::string::npos);

    // 7. Mutate via DELETE endpoints, then round-trip restore via PUT /api/topology {"toml": ...}
    {
        REQUIRE(sendLoopbackHttp(
                    httpPort, "DELETE", "/api/topology/groups/muon-layer-1/channels/drift-top")
                    .status == 200);
        REQUIRE(sendLoopbackHttp(httpPort, "DELETE", "/api/topology/groups/muon-layer-1").status ==
                200);
        REQUIRE(sendLoopbackHttp(httpPort, "DELETE", "/api/topology/boards/lvb-beta").status == 200);

        const auto afterDel = sendLoopbackHttp(httpPort, "GET", "/api/topology");
        REQUIRE(afterDel.status == 200);
        REQUIRE(afterDel.json["buses"].size() == 1);
        REQUIRE(afterDel.json["groups"].empty());

        Json::Value putToml(Json::objectValue);
        putToml["toml"] = exported.body;
        const auto putResp = sendLoopbackHttp(httpPort, "PUT", "/api/topology", jsonStr(putToml));
        REQUIRE(putResp.status == 200);
        REQUIRE(putResp.json["ok"].asBool());

        const auto restored = sendLoopbackHttp(httpPort, "GET", "/api/topology");
        REQUIRE(restored.status == 200);
        REQUIRE(restored.json["buses"].size() == 2);
        REQUIRE(restored.json["groups"].size() == 1);
        REQUIRE(restored.json["groups"][0]["groupId"].asString() == "muon-layer-1");
        REQUIRE(restored.json["groups"][0]["channels"].size() == 1);
        REQUIRE(restored.json["groups"][0]["channels"][0]["alias"].asString() == "drift-top");

        // Also verify JSON-object PUT /api/topology round-trip.
        Json::Value putJson(Json::objectValue);
        putJson["buses"] = restored.json["buses"];
        putJson["groups"] = restored.json["groups"];
        const auto putJsonResp = sendLoopbackHttp(httpPort, "PUT", "/api/topology", jsonStr(putJson));
        REQUIRE(putJsonResp.status == 200);
        REQUIRE(putJsonResp.json["ok"].asBool());
    }

    // 8. POST /api/storage/prune removes the old pre-seeded 2023 samples and updates /api/health
    {
        const auto pruneResp = sendLoopbackHttp(httpPort, "POST", "/api/storage/prune", "{}");
        REQUIRE(pruneResp.status == 200);
        REQUIRE(pruneResp.json["ok"].asBool());
        REQUIRE(pruneResp.json["deletedChannelSamples"].asInt64() == 14);
        REQUIRE(pruneResp.json["deletedBoardSamples"].asInt64() == 14);
        REQUIRE(pruneResp.json["totalDeleted"].asInt64() >= 28);
        REQUIRE(pruneResp.json["sampleCount"].asInt64() == 0);
        REQUIRE(pruneResp.json["dbSizeBytes"].asInt64() > 0);

        const auto healthAfter = sendLoopbackHttp(httpPort, "GET", "/api/health");
        REQUIRE(healthAfter.status == 200);
        REQUIRE(healthAfter.json["retention"]["rawRetentionDays"].asInt() == 14);
        REQUIRE(healthAfter.json["retention"]["rollupRetentionDays"].asInt() == 180);
        REQUIRE(healthAfter.json["retention"]["lastPruneMs"].asInt64() > 0);
        REQUIRE(healthAfter.json["retention"]["lastDeletedRows"].asInt64() >= 28);
    }
}

TEST_CASE("TelemetryStore two-tier retention persists across reopen and prunes raw vs rollup tiers",
          "[psb_monitor][sqlite][retention]") {
    const std::string dbPath = psb::test::tempPath("retention_prune.sqlite");
    constexpr int64_t kDayMs = 86400000LL;
    const int64_t nowMs = 1750000020000LL; // aligned nicely
    const int64_t tVeryOld = nowMs - 100LL * kDayMs;
    const int64_t tMid = nowMs - 10LL * kDayMs;
    const int64_t tRecent = nowMs - 1LL * kDayMs;

    // 1. Open, set retention config, and verify validation + persistence across reopen.
    {
        TelemetryStore store;
        std::string err;
        REQUIRE(store.open(dbPath, err));
        store.initRetentionDefaults({7, 90});
        REQUIRE(store.getRetentionConfig().rawRetentionDays == 7);
        REQUIRE(store.getRetentionConfig().rollupRetentionDays == 90);

        REQUIRE_FALSE(store.setRetentionConfig({-1, 90}, err));
        REQUIRE_FALSE(store.setRetentionConfig({7, 3651}, err));
        REQUIRE(store.setRetentionConfig({5, 60}, err));
        REQUIRE(store.getRetentionConfig().rawRetentionDays == 5);
        REQUIRE(store.getRetentionConfig().rollupRetentionDays == 60);
        store.close();
    }

    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));
    // Re-init with different defaults: persisted settings (5, 60) must win.
    store.initRetentionDefaults({30, 365});
    REQUIRE(store.getRetentionConfig().rawRetentionDays == 5);
    REQUIRE(store.getRetentionConfig().rollupRetentionDays == 60);

    // 2. Seed samples and events across 3 age buckets:
    //    - tVeryOld (100d ago): older than both raw (5d) and rollup (60d)
    //    - tMid     (10d ago):  older than raw (5d), within rollup (60d)
    //    - tRecent  (1d ago):   within both raw (5d) and rollup (60d)
    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;
    for (int i = 0; i < 3; ++i) {
        auto snapOld = makeSyntheticSnapshot("jw_hvb", 10000, 20, 10000, 10000, kOn, 0);
        REQUIRE(store.recordSnapshot(snapOld, tVeryOld + i * 1000LL));
    }
    for (int i = 0; i < 4; ++i) {
        auto snapMid = makeSyntheticSnapshot("jw_hvb", 12000, 35, 12000, 12000, kOn, 0);
        REQUIRE(store.recordSnapshot(snapMid, tMid + i * 1000LL));
    }
    for (int i = 0; i < 5; ++i) {
        auto snapRec = makeSyntheticSnapshot("jw_hvb", 15000, 50, 15000, 15000, kOn, 0);
        REQUIRE(store.recordSnapshot(snapRec, tRecent + i * 1000LL));
    }
    REQUIRE(store.totalSampleCount() == 12);

    auto addEvt = [&](uint64_t seq, int64_t ts, const char* text) {
        psb::svc::ServiceEvent ev;
        ev.sequence = seq;
        ev.kind = psb::svc::ServiceEventKind::CommandFinished;
        ev.source = "jw_hvb";
        ev.text = text;
        REQUIRE(store.recordEvent(ev, ts));
    };
    addEvt(1, tVeryOld, "very old event");
    addEvt(2, tMid, "mid event");
    addEvt(3, tRecent, "recent event");

    // 3. Prune with InfluxDB cursor at 0: raw rows must NOT be dropped yet, but very old rollups/events are.
    const auto guardedRes = store.pruneOldData(nowMs, 0, 0, false);
    REQUIRE(guardedRes.deletedChannelSamples == 0);
    REQUIRE(guardedRes.deletedBoardSamples == 0);
    REQUIRE(guardedRes.deletedRollups == 1);
    REQUIRE(guardedRes.deletedEvents == 1);
    REQUIRE(store.totalSampleCount() == 12);

    // 4. Prune without cursor guard (manual prune / non-Influx mode):
    //    deletes raw samples from tVeryOld (3) + tMid (4) = 7, preserves tRecent (5),
    //    and preserves tMid + tRecent rollups and events.
    const auto res = store.pruneOldData(nowMs, std::nullopt, std::nullopt, true);
    REQUIRE(res.deletedChannelSamples == 7);
    REQUIRE(res.deletedBoardSamples == 7);
    REQUIRE(res.deletedRollups == 0);
    REQUIRE(res.deletedEvents == 0);
    REQUIRE(res.prunedAtMs == nowMs);
    REQUIRE(store.totalSampleCount() == 5);

    const auto lastRes = store.lastPruneResult();
    REQUIRE(lastRes.deletedChannelSamples == 7);
    REQUIRE(lastRes.deletedBoardSamples == 7);
    REQUIRE(lastRes.prunedAtMs == nowMs);

    // Raw tier at tMid is gone, raw tier at tRecent is preserved.
    REQUIRE(store.querySeries("jw_hvb", 0, tMid - 5000LL, tMid + 10000LL, 50).points.empty());
    const auto recentRaw = store.querySeries("jw_hvb", 0, tRecent - 5000LL, tRecent + 10000LL, 50);
    REQUIRE(recentRaw.tier == "raw");
    int64_t recentCount = 0;
    for (const auto& pt : recentRaw.points) recentCount += pt.sampleCount;
    REQUIRE(recentCount == 5);

    // Rollup 1m tier (> 6h span) still has tMid and tRecent buckets (tVeryOld was pruned).
    const auto rollupMid = store.querySeries("jw_hvb", 0, tMid - kDayMs, tMid + kDayMs, 100);
    REQUIRE(rollupMid.tier == "rollup_1m");
    REQUIRE(rollupMid.points.size() == 1);
    REQUIRE(rollupMid.points[0].sampleCount == 4);

    const auto rollupVeryOld = store.querySeries("jw_hvb", 0, tVeryOld - kDayMs, tVeryOld + kDayMs, 100);
    REQUIRE(rollupVeryOld.tier == "rollup_1m");
    REQUIRE(rollupVeryOld.points.empty());

    // Events within rollupRetentionDays (tMid + tRecent) remain; tVeryOld was pruned.
    const auto remainingEvents = store.queryEvents(0, nowMs + kDayMs, 50);
    REQUIRE(remainingEvents.size() == 2);
}
