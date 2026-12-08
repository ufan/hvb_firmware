// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "embedded_assets.h"
#include "influx_push_sink.h"
#include "monitor_config.h"
#include "monitor_http_server.h"
#include "telemetry_store.h"
#include "test_temp_dir.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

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
#include <mutex>
#include <sqlite3.h>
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
            "influx_batch_size = 250\n";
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

    // Legacy BoardSnapshotUpdated event must be filtered out of queries.
    psb::svc::ServiceEvent noisy;
    noisy.sequence = 1;
    noisy.kind = psb::svc::ServiceEventKind::BoardSnapshotUpdated;
    noisy.source = "jw_hvb";
    noisy.text = "snapshot updated";
    REQUIRE(store.recordEvent(noisy, t0 + 30000LL));
    REQUIRE(store.queryEvents(t0, t0 + 100000LL, 50).empty());

    // Only the true steady-state micro-spark at s=48 should be detected (threshold 10 nA = 100 raw).
    auto spikes = store.searchEpisodes("jw_hvb", 0, "spike", t0, t0 + 100000LL, 100, 20, "", 50);
    REQUIRE(spikes.size() == 1);
    REQUIRE(spikes[0].startMs == t0 + 48000LL);
    REQUIRE(spikes[0].peakIA == Catch::Approx(146.9e-9).epsilon(1e-5));

    // Zero false tracking errors during ramp-up, ramp-down, or discharge tail.
    auto tracking = store.searchEpisodes("jw_hvb", 0, "tracking", t0, t0 + 100000LL, 100, 20, "", 50);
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
