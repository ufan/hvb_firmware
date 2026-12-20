// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "openmetrics_format.h"
#include "register_map.h"
#include "service_runtime.h"
#include "store_runtime_attachment.h"
#include "telemetry_store.h"
#include "test_temp_dir.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <sqlite3.h>
#include <string>
#include <thread>
#include <vector>

using namespace psb::store;

namespace {

psb::svc::ServiceSnapshot makeSyntheticSnapshot(const std::string& boardId,
                                                int32_t vRaw,
                                                int32_t iRaw,
                                                int32_t targetVRaw,
                                                int32_t opTargetVRaw,
                                                uint16_t status,
                                                uint16_t activeFault,
                                                int16_t boardTempRaw = 254,
                                                uint16_t boardRhRaw = 482) {
    psb::svc::ServiceSnapshot snap;
    snap.serviceInstanceId = "test-store";
    snap.topologyRevision = 1;

    psb::svc::BoardSnapshot b;
    b.boardId = boardId;
    b.port = "/dev/test-rs485-0";
    b.baudRate = 115200;
    b.slaveId = 1;
    b.state = psb::svc::BoardConnectionState::Online;
    b.systemInfo.variantId = 1;
    b.systemInfo.boardHwRevision = 1;
    b.systemInfo.voltageUnitExp = -1;  // 0.1 V/LSB for synthetic legacy-magnitude store tests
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
    void setRequestHandler(std::function<int(const std::string& body)> fn) {
        std::lock_guard<std::mutex> lock(m_mu);
        m_handler = std::move(fn);
    }

    std::vector<std::string> acceptedBodies() const {
        std::lock_guard<std::mutex> lock(m_mu);
        return m_acceptedBodies;
    }

    std::vector<std::string> requestHeaders() const {
        std::lock_guard<std::mutex> lock(m_mu);
        return m_requestHeaders;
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
        const std::string headers = raw.substr(0, headerEnd);
        const std::string body = raw.substr(headerEnd + 4, contentLen);
        int code = m_statusCode.load();
        std::function<int(const std::string&)> handlerCopy;
        {
            std::lock_guard<std::mutex> lock(m_mu);
            handlerCopy = m_handler;
        }
        if (handlerCopy) {
            code = handlerCopy(body);
        }
        {
            std::lock_guard<std::mutex> lock(m_mu);
            m_requestHeaders.push_back(headers);
            if (code == 204 || code == 200) {
                m_acceptedBodies.push_back(body);
            }
        }

        const std::string statusText = (code == 204) ? "No Content"
                                     : (code == 200) ? "OK"
                                     : (code == 400) ? "Bad Request"
                                     : (code == 422) ? "Unprocessable Entity"
                                                     : "Service Unavailable";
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
    std::vector<std::string> m_requestHeaders;
    std::function<int(const std::string&)> m_handler;
};

psb::svc::ServiceAccessPolicy allowLocalWrites() {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    return policy;
}

psb::svc::ServiceRequestContext localRequest() {
    return {
        psb::svc::ServiceClientLocation::Local,
        psb::svc::ServiceOperationKind::MutatingCommand,
    };
}

} // namespace

TEST_CASE("TelemetryStore WAL ingestion preserves 1s micro-spark across 1m rollup and supports :memory: DB",
          "[psb_store][sqlite]") {
    const std::string dbPath = psb::test::tempPath("store_spark_rollup.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));
    REQUIRE(store.isOpen());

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

    // Offline snapshots & board samples are skipped cleanly so outages create true time gaps.
    auto offlineSnap = makeSyntheticSnapshot("jw_hvb", 15000, 10, 15000, 15000, 0, 0);
    offlineSnap.boards[0].state = psb::svc::BoardConnectionState::Offline;
    REQUIRE(store.recordSnapshot(offlineSnap, t0 + 121000LL));
    REQUIRE(store.recordBoardSample(offlineSnap.boards[0], t0 + 122000LL));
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

    // :memory: ephemeral store must open, ingest, query, and report 0 for dbFileSizeBytes cleanly.
    TelemetryStore memStore;
    REQUIRE(memStore.open(":memory:", err));
    REQUIRE(memStore.isOpen());
    REQUIRE(memStore.dbPath() == ":memory:");
    REQUIRE(memStore.dbFileSizeBytes() == 0);

    for (int s = 0; s < 10; ++s) {
        const auto snap = makeSyntheticSnapshot(
            "mem_hvb", 10000, static_cast<int16_t>(s == 5 ? 2500 : 10),
            10000, 10000, psb::ChStatus::OUTPUT_ENABLE_ACTIVE, 0);
        REQUIRE(memStore.recordBoardSample(snap.boards[0], t0 + s * 1000LL));
    }
    REQUIRE(memStore.totalSampleCount() == 10);
    REQUIRE(memStore.dbFileSizeBytes() == 0);
    const auto memSeries = memStore.querySeries("mem_hvb", 0, t0, t0 + 10000LL, 20);
    REQUIRE(memSeries.points.size() == 10);
    const auto memRollup = memStore.querySeries("mem_hvb", 0, t0, t0 + sevenHoursMs, 20);
    REQUIRE(memRollup.tier == "rollup_1m");
    REQUIRE(memRollup.points.size() == 1);
    REQUIRE(memRollup.points[0].iMaxA == Catch::Approx(250e-9).epsilon(1e-6));

    const auto memHist = memStore.queryHistogram("mem_hvb", 0, t0, t0 + 10000LL, 10);
    REQUIRE(memHist.voltage.sampleCount == 10);
    const std::string memCsv = memStore.exportCsv("mem_hvb", 0, t0, t0 + 10000LL);
    REQUIRE(memCsv.find("mem_hvb") != std::string::npos);
    const std::string memBackupPath = psb::test::tempPath("mem_backup.sqlite");
    REQUIRE(memStore.createSnapshotBackup(memBackupPath, err));
    REQUIRE(std::filesystem::exists(memBackupPath));
}

TEST_CASE("TelemetryStore queryHistogram computes accurate Welford mean/stddev/p99 and bins",
          "[psb_store][histogram]") {
    const std::string dbPath = psb::test::tempPath("store_histogram.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700001000000LL;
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

TEST_CASE("TelemetryStore searchEpisodes groups spikes/faults/tracking/events and exempts ramps & steady DC loads",
          "[psb_store][search]") {
    {
        const std::string dbPath = psb::test::tempPath("store_episodes.sqlite");
        TelemetryStore store;
        std::string err;
        REQUIRE(store.open(dbPath, err));

        const int64_t t0 = 1700002000000LL;
        for (int s = 0; s < 30; ++s) {
            int16_t iRaw = 10;
            int16_t vRaw = 10000;
            uint16_t fault = 0;
            if (s >= 2 && s <= 4) iRaw = 2500;
            if (s >= 12 && s <= 13) iRaw = 4500;
            if (s == 20 || s == 21) fault = psb::FaultCause::CURRENT;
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

    // Ramp, RC discharge tail, and steady DC spike exemption
    const std::string dbPath = psb::test::tempPath("store_ramp_exempt.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700002500000LL;
    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;
    const uint16_t kRamp = kOn | psb::ChStatus::RAMPING_ACTIVE;

    for (int s = 0; s < 10; ++s) {
        auto snap = makeSyntheticSnapshot("jw_hvb", 2, -1, 1000, 0, psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    for (int s = 10; s <= 16; ++s) {
        const int16_t v = static_cast<int16_t>((s - 9) * 140);
        const int16_t i = static_cast<int16_t>((s - 9) * 170);
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, v, kRamp, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    for (int s = 17; s < 80; ++s) {
        const int16_t i = (s == 48) ? 1469 : 1019;
        auto snap = makeSyntheticSnapshot("jw_hvb", 998, i, 1000, 1000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    for (int s = 80; s <= 86; ++s) {
        const int16_t v = static_cast<int16_t>((86 - s) * 150);
        const int16_t i = static_cast<int16_t>((86 - s) * 150);
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, v, kRamp, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
    }
    const int16_t tailV[] = {77, 41, 24, 15, 10, 7, 5, 2};
    const int16_t tailI[] = {74, 40, 21, 13, 8, 5, 3, -1};
    for (int k = 0; k < 8; ++k) {
        auto snap = makeSyntheticSnapshot("jw_hvb", tailV[k], tailI[k], 1000, 0, psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + (87 + k) * 1000LL));
    }
    for (int k = 0; k < 16; ++k) {
        const int16_t v = static_cast<int16_t>(900 + k * 6);
        const int16_t i = static_cast<int16_t>(1020 + (16 - k) * 30);
        auto snap = makeSyntheticSnapshot("jw_hvb", v, i, 1000, 1000, kOn, 0);
        REQUIRE(store.recordSnapshot(snap, t0 + (95 + k) * 1000LL));
    }

    psb::svc::ServiceEvent noisy;
    noisy.sequence = 1;
    noisy.kind = psb::svc::ServiceEventKind::BoardSnapshotUpdated;
    noisy.source = "jw_hvb";
    noisy.text = "snapshot updated";
    REQUIRE(store.recordEvent(noisy, t0 + 30000LL));
    REQUIRE(store.queryEvents(t0, t0 + 120000LL, 50).empty());

    for (int e = 0; e < 40; ++e) {
        psb::svc::ServiceEvent ev;
        ev.sequence = static_cast<uint64_t>(10 + e);
        ev.kind = psb::svc::ServiceEventKind::CommandFinished;
        ev.source = "jw_hvb";
        ev.text = "routine command";
        REQUIRE(store.recordEvent(ev, t0 + 100000LL + e * 100LL));
    }

    auto spikes = store.searchEpisodes("jw_hvb", 0, "spike", t0, t0 + 120000LL, 50, 20, "", 50);
    REQUIRE(spikes.size() == 1);
    REQUIRE(spikes[0].startMs == t0 + 48000LL);
    REQUIRE(spikes[0].peakIA == Catch::Approx(146.9e-9).epsilon(1e-5));

    auto anoms = store.searchEpisodes("jw_hvb", 0, "anomalies", t0, t0 + 120000LL, 50, 20, "", 20);
    bool foundSpike = false;
    for (const auto& ep : anoms) {
        REQUIRE(ep.kind != "event");
        if (ep.kind == "spike" && ep.startMs == t0 + 48000LL) {
            foundSpike = true;
        }
    }
    REQUIRE(foundSpike);

    auto tracking = store.searchEpisodes("jw_hvb", 0, "tracking", t0, t0 + 95000LL, 50, 20, "", 50);
    REQUIRE(tracking.empty());
}

TEST_CASE("TelemetryStore exportCsv preserves 1e-10 A precision and VACUUM INTO creates valid snapshot",
          "[psb_store][export]") {
    const std::string dbPath = psb::test::tempPath("store_export.sqlite");
    const std::string backupPath = psb::test::tempPath("store_export_backup.sqlite");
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

TEST_CASE("TelemetryStore renameBoard collision rejection and two-tier retention prune with watermark safety",
          "[psb_store][sqlite][rename][retention]") {
    {
        const std::string dbPath = psb::test::tempPath("store_rename.sqlite");
        TelemetryStore store;
        std::string err;
        REQUIRE(store.open(dbPath, err));

        const int64_t t0 = 1700010000000LL;
        const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;

        for (int s = 0; s < 40; ++s) {
            const int16_t iRaw = (s == 20) ? 3500 : 10;
            auto snap = makeSyntheticSnapshot("hvb-old", 12000, iRaw, 12000, 12000, kOn, 0);
            REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
        }
        for (int s = 0; s < 5; ++s) {
            auto snap = makeSyntheticSnapshot("hvb-occupied", 5000, 20, 5000, 5000, kOn, 0);
            REQUIRE(store.recordSnapshot(snap, t0 + s * 1000LL));
        }
        REQUIRE(store.totalSampleCount() == 45);

        std::string renameErr;
        REQUIRE_FALSE(store.canRenameBoard("hvb-old", "hvb-occupied", renameErr));
        REQUIRE(!renameErr.empty());
        renameErr.clear();
        REQUIRE_FALSE(store.renameBoard("hvb-old", "hvb-occupied", renameErr));
        REQUIRE(!renameErr.empty());

        renameErr.clear();
        REQUIRE(store.canRenameBoard("hvb-old", "hvb-renamed", renameErr));
        REQUIRE(store.renameBoard("hvb-old", "hvb-renamed", renameErr));
        REQUIRE(renameErr.empty());

        REQUIRE(store.querySeries("hvb-old", 0, t0, t0 + 40000LL, 50).points.empty());
        const auto rawSeries = store.querySeries("hvb-renamed", 0, t0, t0 + 40000LL, 100);
        int64_t rawCount = 0;
        for (const auto& pt : rawSeries.points) rawCount += pt.sampleCount;
        REQUIRE(rawCount == 40);

        const auto spikes =
            store.searchEpisodes("hvb-renamed", 0, "spike", t0, t0 + 40000LL, 50, 20, "", 20);
        REQUIRE(spikes.size() == 1);
        REQUIRE(spikes[0].boardId == "hvb-renamed");
        REQUIRE(spikes[0].peakIA == Catch::Approx(350e-9).epsilon(1e-6));
    }

    const std::string dbPath = psb::test::tempPath("store_retention.sqlite");
    constexpr int64_t kDayMs = 86400000LL;
    const int64_t nowMs = 1750000020000LL;
    const int64_t tVeryOld = nowMs - 100LL * kDayMs;
    const int64_t tMid = nowMs - 10LL * kDayMs;
    const int64_t tRecent = nowMs - 1LL * kDayMs;

    {
        TelemetryStore store;
        std::string err;
        REQUIRE(store.open(dbPath, err));
        store.initRetentionDefaults({7, 90});
        REQUIRE_FALSE(store.setRetentionConfig({-1, 90}, err));
        REQUIRE_FALSE(store.setRetentionConfig({7, 3651}, err));
        REQUIRE(store.setRetentionConfig({5, 60}, err));
        store.close();
    }

    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));
    store.initRetentionDefaults({30, 365});
    REQUIRE(store.getRetentionConfig().rawRetentionDays == 5);
    REQUIRE(store.getRetentionConfig().rollupRetentionDays == 60);

    const uint16_t kOn = psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO;
    for (int i = 0; i < 3; ++i) {
        REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 10000, 20, 10000, 10000, kOn, 0),
                                     tVeryOld + i * 1000LL));
    }
    for (int i = 0; i < 4; ++i) {
        REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 12000, 35, 12000, 12000, kOn, 0),
                                     tMid + i * 1000LL));
    }
    for (int i = 0; i < 5; ++i) {
        REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 15000, 50, 15000, 15000, kOn, 0),
                                     tRecent + i * 1000LL));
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

    const auto guardedRes = store.pruneOldData(nowMs, 0, 0, false);
    REQUIRE(guardedRes.deletedChannelSamples == 0);
    REQUIRE(guardedRes.deletedBoardSamples == 0);
    REQUIRE(guardedRes.deletedRollups == 1);
    REQUIRE(guardedRes.deletedEvents == 1);
    REQUIRE(store.totalSampleCount() == 12);

    const auto res = store.pruneOldData(nowMs, std::nullopt, std::nullopt, true);
    REQUIRE(res.deletedChannelSamples == 7);
    REQUIRE(res.deletedBoardSamples == 7);
    REQUIRE(res.deletedRollups == 0);
    REQUIRE(res.deletedEvents == 0);
    REQUIRE(store.totalSampleCount() == 5);
}

TEST_CASE("InfluxPushSink formats Line Protocol / OpenMetrics and recovers 503->204 without Drogon",
          "[psb_store][influx][openmetrics]") {
    UnpushedChannelRow ch;
    ch.boardId = "jw_hvb revB";
    ch.ch = 0;
    ch.tsMs = 1700000000123LL;
    ch.voltageUnitExp = -1;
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

    UnpushedBoardRow bd;
    bd.boardId = "jw_hvb revB";
    bd.tsMs = 1700000000123LL;
    bd.boardTempRaw = 254;
    bd.boardRhRaw = 482;
    bd.extTempRaw = 231;
    bd.extRhRaw = 445;
    bd.extPressRaw = 10132;
    const std::string bdLine = InfluxPushSink::formatBoardLine(bd);
    REQUIRE(bdLine ==
            "psb_board,board=jw_hvb\\ revB board_temp_c=25.4,board_rh_pct=48.2,"
            "ext_temp_c=23.1,ext_rh_pct=44.5,ext_press_hpa=1013.2 1700000000123");

    auto snap = makeSyntheticSnapshot("jw_hvb", 15005, 1, 15000, 15000, 3, 0);
    const std::string metrics = formatOpenMetrics(snap, InfluxSinkStatus{}, 1, 4096);
    REQUIRE(metrics.find("psb_channel_current_amperes{board=\"jw_hvb\",ch=\"0\"} 1e-10\n") != std::string::npos);
    REQUIRE(metrics.find("psb_ext_env_status_flags{board=\"jw_hvb\"} 3\n") != std::string::npos);
    REQUIRE(metrics.find("psb_ext_env_temperature_celsius{board=\"jw_hvb\"} 23.1\n") != std::string::npos);
    REQUIRE(metrics.find("psb_monitor_store_samples_total 1\n") != std::string::npos);

    // Paused / stale / absent BME280 suppresses frozen value gauges while still exposing status bitmask
    snap.boards[0].systemInfo.extEnvStatus =
        psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID | psb::ExtEnvStatus::PAUSED;
    const std::string pausedMetrics = formatOpenMetrics(snap, InfluxSinkStatus{}, 1, 4096);
    REQUIRE(pausedMetrics.find("psb_ext_env_status_flags{board=\"jw_hvb\"} 19\n") != std::string::npos);
    REQUIRE(pausedMetrics.find("psb_ext_env_temperature_celsius{board=\"jw_hvb\"}") == std::string::npos);

    // Unsupported https:// and malformed URLs return clear errors cleanly.
    {
        TelemetryStore tmpStore;
        InfluxSinkConfig httpsCfg;
        httpsCfg.url = "https://influx.example.com:8086";
        InfluxPushSink httpsSink(tmpStore, httpsCfg);
        const auto st = httpsSink.status();
        REQUIRE(st.enabled);
        REQUIRE_FALSE(st.connected);
        REQUIRE(st.lastError.find("HTTPS") != std::string::npos);
    }
    {
        TelemetryStore tmpStore;
        InfluxSinkConfig badPortCfg;
        badPortCfg.url = "http://127.0.0.1:99999";
        InfluxPushSink badPortSink(tmpStore, badPortCfg);
        const auto st = badPortSink.status();
        REQUIRE(st.enabled);
        REQUIRE_FALSE(st.connected);
        REQUIRE(!st.lastError.empty());
    }

    const std::string dbPath = psb::test::tempPath("store_influx_recovery.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    MockInfluxServer server;
    REQUIRE(server.start());
    server.setStatusCode(503);

    const int64_t t0 = 1700004000000LL;
    for (int i = 0; i < 12; ++i) {
        auto s = makeSyntheticSnapshot("jw_hvb",
                                       static_cast<int16_t>(1000 + i),
                                       static_cast<int16_t>(5 + i),
                                       1000, 1000, 3, 0);
        REQUIRE(store.recordSnapshot(s, t0 + i * 1000LL));
    }

    InfluxSinkConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/proxy";
    cfg.org = "jianwei";
    cfg.bucket = "psb_test";
    cfg.token = "test-token";
    cfg.batchSize = 5;
    cfg.intervalMs = 80;
    cfg.requestTimeoutSec = 2.0;

    InfluxPushSink sink(store, cfg);
    sink.start();

    for (int i = 0; i < 40 && server.totalRequests() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(server.totalRequests() >= 1);
    REQUIRE(server.acceptedBodies().empty());
    REQUIRE(store.unpushedRowCount(cfg.sinkName) == 24);

    // Verify prefix + Authorization header were sent accurately.
    const auto hdrs = server.requestHeaders();
    REQUIRE(!hdrs.empty());
    REQUIRE(hdrs[0].find("POST /proxy/api/v2/write?org=jianwei&bucket=psb_test&precision=ms HTTP/1.1") !=
            std::string::npos);
    REQUIRE(hdrs[0].find("Authorization: Token test-token") != std::string::npos);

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

    int chLines = 0;
    int bdLines = 0;
    for (const auto& body : server.acceptedBodies()) {
        size_t start = 0;
        while (start < body.size()) {
            auto end = body.find('\n', start);
            if (end == std::string::npos) end = body.size();
            const std::string recLine = body.substr(start, end - start);
            if (recLine.rfind("psb_channel,", 0) == 0) chLines++;
            if (recLine.rfind("psb_board,", 0) == 0) bdLines++;
            start = end + 1;
        }
    }
    REQUIRE(chLines == 12);
    REQUIRE(bdLines == 12);

    // Verify triggerFlush() wakes up promptly even with a long intervalMs, and /api/v2/write suffix isn't doubled.
    {
        const std::string flushDb = psb::test::tempPath("store_influx_flush.sqlite");
        TelemetryStore fStore;
        REQUIRE(fStore.open(flushDb, err));

        MockInfluxServer fServer;
        REQUIRE(fServer.start());
        fServer.setStatusCode(204);

        InfluxSinkConfig fCfg;
        fCfg.url = "http://127.0.0.1:" + std::to_string(fServer.port()) + "/api/v2/write";
        fCfg.intervalMs = 60000; // 60s cadence — must flush immediately via triggerFlush()
        fCfg.requestTimeoutSec = 2.0;

        InfluxPushSink fSink(fStore, fCfg);
        fSink.start();
        REQUIRE(fStore.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 1000, 5, 1000, 1000, 3, 0),
                                      t0 + 50000LL));
        fSink.triggerFlush();

        for (int i = 0; i < 40 && fStore.unpushedRowCount(fCfg.sinkName) > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        fSink.stop();
        fServer.stop();

        REQUIRE(fStore.unpushedRowCount(fCfg.sinkName) == 0);
        const auto fHdrs = fServer.requestHeaders();
        REQUIRE(!fHdrs.empty());
        REQUIRE(fHdrs[0].find("POST /api/v2/write?org=") == 0);
    }

    // Verify stop() interrupts a stalled server promptly instead of blocking for requestTimeoutSec.
    {
        const int stallFd = ::socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(stallFd >= 0);
        int yes = 1;
        ::setsockopt(stallFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        REQUIRE(::bind(stallFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        REQUIRE(::getsockname(stallFd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        const int stallPort = ntohs(addr.sin_port);
        REQUIRE(::listen(stallFd, 4) == 0);

        const std::string stallDb = psb::test::tempPath("store_influx_stall.sqlite");
        TelemetryStore sStore;
        REQUIRE(sStore.open(stallDb, err));
        REQUIRE(sStore.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 1000, 5, 1000, 1000, 3, 0),
                                      t0 + 60000LL));

        InfluxSinkConfig sCfg;
        sCfg.url = "http://127.0.0.1:" + std::to_string(stallPort);
        sCfg.intervalMs = 50;
        sCfg.requestTimeoutSec = 10.0; // Long timeout — stop() must interrupt quickly.
        InfluxPushSink sSink(sStore, sCfg);

        std::atomic<int> acceptedFd{-1};
        std::thread acceptThread([&]() {
            const int cfd = ::accept(stallFd, nullptr, nullptr);
            acceptedFd.store(cfd);
        });

        sSink.start();
        for (int i = 0; i < 40 && acceptedFd.load() < 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(acceptedFd.load() >= 0);

        const auto stopStart = std::chrono::steady_clock::now();
        sSink.stop();
        const auto stopElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - stopStart)
                                       .count();
        REQUIRE(stopElapsedMs < 1500);

        if (acceptThread.joinable()) acceptThread.join();
        if (acceptedFd.load() >= 0) ::close(acceptedFd.load());
        ::close(stallFd);
    }
}

TEST_CASE("StoreRuntimeAttachment observes ServiceRuntime end-to-end across sampling, events, Pass-2 rename, and pruneNow",
          "[psb_store][runtime]") {
    const std::string dbPath = psb::test::tempPath("store_runtime_e2e.sqlite");
    const std::string topoPath = psb::test::tempPath("store_runtime_topo.toml");
    const std::string fakePort = "/dev/test-rs485-store-0";

    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));
    REQUIRE(store.setRetentionConfig({5, 60}, err));

    auto topo = psb::TopologyConfig::singleBoard(fakePort, 115200, 1, "hvb-old");
    REQUIRE(topo.save(topoPath));

    psb::svc::ServiceConfig svcCfg = psb::svc::ServiceConfig::defaults();
    svcCfg.topologyPath = topoPath;
    svcCfg.pollIntervalMs = 80;

    auto runtimeOpt = psb::svc::ServiceRuntime::create(svcCfg);
    REQUIRE(runtimeOpt.has_value());
    auto& runtime = **runtimeOpt;

    auto shared = runtime.sharedBusForEndpoint(fakePort, 115200);
    REQUIRE(shared != nullptr);

    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    inputRegs[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    inputRegs[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    inputRegs[SYS_VARIANT_ID] = 1;
    inputRegs[SYS_SUPPORTED_CHANNELS] = 1;
    inputRegs[SYS_BOARD_HW_REVISION] = 1;
    inputRegs[SYS_BOARD_TEMPERATURE] = 250;
    inputRegs[SYS_BOARD_HUMIDITY] = 450;
    inputRegs[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    inputRegs[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));
    inputRegs[psb::reg::chAddr(0, CH_CAPABILITY_FLAGS)] =
        CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
        CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
    psb::reg::int32ToRegs(1000000, inputRegs[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_HI)],
                          inputRegs[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_LO)]);
    psb::reg::int32ToRegs(2500, inputRegs[psb::reg::chAddr(0, CH_MEASURED_CURRENT_HI)],
                          inputRegs[psb::reg::chAddr(0, CH_MEASURED_CURRENT_LO)]);
    inputRegs[psb::reg::chAddr(0, CH_STATUS_BITS)] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
    shared->bus->attachTestArrays(1, inputRegs, holdingRegs, 1200);

    MockInfluxServer server;
    REQUIRE(server.start());
    server.setStatusCode(503); // Hold sink cursor at 0 initially so pruneNow respects watermark.

    InfluxSinkConfig sinkCfg;
    sinkCfg.url = "http://127.0.0.1:" + std::to_string(server.port());
    sinkCfg.batchSize = 50;
    sinkCfg.intervalMs = 80;
    InfluxPushSink sink(store, sinkCfg);

    auto attachment = std::make_shared<StoreRuntimeAttachment>(store, &sink);
    runtime.addObserver(attachment);

    // Seed one very old sample (> 5d old) and one very old event (> 60d old) before starting.
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    constexpr int64_t kDayMs = 86400000LL;
    REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("hvb-old", 5000, 10, 5000, 5000, 3, 0),
                                 nowMs - 10LL * kDayMs));
    {
        psb::svc::ServiceEvent oldEv;
        oldEv.sequence = 999;
        oldEv.kind = psb::svc::ServiceEventKind::CommandFinished;
        oldEv.source = "hvb-old";
        oldEv.text = "aged out";
        REQUIRE(store.recordEvent(oldEv, nowMs - 90LL * kDayMs));
    }

    // With sink enabled and cursor at 0, pruneNow() must NOT delete unpushed raw rows,
    // while still deleting expired events (> 60d).
    const auto guardedPrune = attachment->pruneNow();
    REQUIRE(guardedPrune.deletedChannelSamples == 0);
    REQUIRE(guardedPrune.deletedBoardSamples == 0);
    REQUIRE(guardedPrune.deletedEvents == 1);

    attachment->startPruneTimer(std::chrono::seconds(3600));
    sink.start();
    runtime.start();

    for (int i = 0; i < 40 && store.totalSampleCount() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    REQUIRE(store.totalSampleCount() >= 3);

    // BoardSnapshotUpdated heartbeat noise must NEVER be stored in service_events,
    // while real transitions (BoardConnecting, BoardOnline) are stored.
    const auto evs = store.queryEvents(0, nowMs + 60000LL, 200);
    REQUIRE(!evs.empty());
    bool sawOnline = false;
    for (const auto& ev : evs) {
        REQUIRE(ev.kind != static_cast<int>(psb::svc::ServiceEventKind::BoardSnapshotUpdated));
        if (ev.kind == static_cast<int>(psb::svc::ServiceEventKind::BoardOnline)) {
            sawOnline = true;
        }
    }
    REQUIRE(sawOnline);

    // Trigger Pass-2 replaceTopology rename ("hvb-old" -> "hvb-new") and verify onBoardRenamed migrates SQLite!
    auto replacement = psb::TopologyConfig::singleBoard(fakePort, 115200, 1, "hvb-new");
    const auto repRes = runtime.replaceTopology(allowLocalWrites(), localRequest(), replacement, false);
    REQUIRE(repRes.status == psb::svc::ServiceCommandStatus::Completed);

    // Wait for at least one post-rename sample under "hvb-new"
    const int64_t countBefore = store.totalSampleCount();
    for (int i = 0; i < 40 && store.totalSampleCount() <= countBefore; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }

    const auto oldSeries = store.querySeries("hvb-old", 0, 0, nowMs + 60000LL, 100);
    REQUIRE(oldSeries.points.empty());
    const auto newSeries = store.querySeries("hvb-new", 0, 0, nowMs + 60000LL, 100);
    REQUIRE(!newSeries.points.empty());

    // Recover Influx server -> 204 and wait for cursor to advance past the 10-day-old sample.
    server.setStatusCode(204);
    for (int i = 0; i < 60 && store.unpushedRowCount(sinkCfg.sinkName) > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(store.unpushedRowCount(sinkCfg.sinkName) == 0);

    // Now pruneNow() can safely remove the 10-day-old raw row while preserving live samples!
    const auto postPrune = attachment->pruneNow();
    REQUIRE(postPrune.deletedChannelSamples == 1);
    REQUIRE(postPrune.deletedBoardSamples == 1);

    runtime.removeObserver(attachment);
    attachment->stopPruneTimer();
    runtime.stop();
    sink.stop();
    server.stop();
}

TEST_CASE("TelemetryStore querySeries null-gaps paused, stale, faulted, and absent ext_env rows",
          "[psb_store][ext_env]") {
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(":memory:", err));

    const int64_t t0 = 1796712220000LL;

    // 1. Healthy PRESENT | VALID sample -> populated ext values
    auto sValid = makeSyntheticSnapshot("jw_hvb", 0, 0, 0, 0, 0, 0);
    sValid.boards[0].systemInfo.extEnvTempRaw = 180;
    sValid.boards[0].systemInfo.extEnvHumidityRaw = 136;
    sValid.boards[0].systemInfo.extEnvPressureRaw = 10126;
    sValid.boards[0].systemInfo.extEnvStatus =
        psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID;
    REQUIRE(store.recordSnapshot(sValid, t0));

    // 2. PAUSED (firmware retains frozen raw registers alongside PRESENT | VALID | PAUSED) -> null-gapped
    auto sPaused = sValid;
    sPaused.boards[0].systemInfo.extEnvStatus =
        psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID | psb::ExtEnvStatus::PAUSED;
    REQUIRE(store.recordSnapshot(sPaused, t0 + 10000LL));

    // 3. STALE (firmware retains last raw registers alongside PRESENT | VALID | STALE) -> null-gapped
    auto sStale = sValid;
    sStale.boards[0].systemInfo.extEnvStatus =
        psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID | psb::ExtEnvStatus::STALE;
    REQUIRE(store.recordSnapshot(sStale, t0 + 20000LL));

    // 4. ABSENT (sentinels + status=0) -> null-gapped
    auto sAbsent = sValid;
    sAbsent.boards[0].systemInfo.extEnvTempRaw = ENV_TEMP_INVALID_RAW;
    sAbsent.boards[0].systemInfo.extEnvHumidityRaw = ENV_HUMIDITY_INVALID_RAW;
    sAbsent.boards[0].systemInfo.extEnvPressureRaw = ENV_PRESSURE_INVALID_RAW;
    sAbsent.boards[0].systemInfo.extEnvStatus = 0;
    REQUIRE(store.recordSnapshot(sAbsent, t0 + 30000LL));

    const auto ser = store.querySeries("jw_hvb", 0, t0, t0 + 30000LL, 30);
    REQUIRE(ser.env.size() == 4);
    REQUIRE(ser.env[0].extTempC.has_value());
    CHECK(*ser.env[0].extTempC == Catch::Approx(18.0));
    CHECK(*ser.env[0].extRhPct == Catch::Approx(13.6));
    CHECK(*ser.env[0].extPressHpa == Catch::Approx(1012.6));

    CHECK_FALSE(ser.env[1].extTempC.has_value());
    CHECK_FALSE(ser.env[1].extRhPct.has_value());
    CHECK_FALSE(ser.env[1].extPressHpa.has_value());

    CHECK_FALSE(ser.env[2].extTempC.has_value());
    CHECK_FALSE(ser.env[2].extPressHpa.has_value());

    CHECK_FALSE(ser.env[3].extTempC.has_value());
    CHECK_FALSE(ser.env[3].extPressHpa.has_value());
}

TEST_CASE("TelemetryStore migrates pre-Option-C schema non-destructively and records 24-bit raw_adc_v/i + channel_cal_configs",
          "[psb_store][raw_adc]") {
    const std::string dbPath = psb::test::tempPath("store_legacy_raw_adc_mig.sqlite");
    std::error_code ec;
    std::filesystem::remove(dbPath, ec);

    // 1. Create a pre-Option-C database WITHOUT raw_adc_v / raw_adc_i or channel_cal_configs
    {
        sqlite3* legacyDb = nullptr;
        REQUIRE(sqlite3_open(dbPath.c_str(), &legacyDb) == SQLITE_OK);
        const char* legacySql = R"sql(
            CREATE TABLE boards (
                board_pk INTEGER PRIMARY KEY,
                board_id TEXT UNIQUE NOT NULL,
                variant_id INTEGER,
                hw_revision INTEGER,
                current_unit_exp INTEGER NOT NULL,
                supported_channels INTEGER
            );
            INSERT INTO boards VALUES(1, 'jw_hvb', 1, 1, -10, 2);
            CREATE TABLE channel_samples (
                sample_id INTEGER PRIMARY KEY,
                board_pk INTEGER NOT NULL,
                ch INTEGER NOT NULL,
                ts_ms INTEGER NOT NULL,
                online INTEGER,
                v_raw INTEGER,
                i_raw INTEGER,
                target_v_raw INTEGER,
                op_target_v_raw INTEGER,
                status_flags INTEGER,
                active_fault INTEGER,
                fault_history INTEGER
            );
            INSERT INTO channel_samples VALUES(1, 1, 0, 1700000000000, 1, 8000, 8142, 8000, 8000, 3, 0, 0);
        )sql";
        REQUIRE(sqlite3_exec(legacyDb, legacySql, nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(legacyDb);
    }

    // 2. Open with updated TelemetryStore -> must migrate cleanly and preserve historical row
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));
    REQUIRE(store.totalSampleCount() == 1);

    auto snap = makeSyntheticSnapshot("jw_hvb", 8000, 8142, 8000, 8000, 3, 0);
    snap.boards[0].channels[0].live.hasRawAdcVoltage = true;
    snap.boards[0].channels[0].live.hasRawAdcCurrent = true;
    snap.boards[0].channels[0].live.rawAdcVoltage = 3349123;
    snap.boards[0].channels[0].live.rawAdcCurrent = -546123;
    snap.boards[0].channels[0].calibration.measVCalK = 23887;
    snap.boards[0].channels[0].calibration.measVCalKExp = -8;
    snap.boards[0].channels[0].calibration.measVCalB = -2;
    snap.boards[0].channels[0].calibration.measICalK = 14901;
    snap.boards[0].channels[0].calibration.measICalKExp = -7;
    snap.boards[0].channels[0].calibration.measICalB = 3;
    REQUIRE(store.recordSnapshot(snap, 1700000001000LL));

    const std::string csv = store.exportCsv("jw_hvb", 0, 1700000000000LL, 1700000002000LL);
    CHECK(csv.find(",,\n") != std::string::npos);                 // Historical row has NULL raw_adc_v/i
    CHECK(csv.find(",3349123,-546123\n") != std::string::npos);   // New row has exact 24-bit counts
    store.close();

    // 3. Verify channel_cal_configs persisted in SQLite
    sqlite3* checkDb = nullptr;
    REQUIRE(sqlite3_open_v2(dbPath.c_str(), &checkDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(checkDb,
                               "SELECT meas_v_cal_k, meas_v_cal_k_exp, meas_v_cal_b, "
                               "meas_i_cal_k, meas_i_cal_k_exp, meas_i_cal_b "
                               "FROM channel_cal_configs WHERE board_pk=1 AND ch=0;",
                               -1, &stmt, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    CHECK(sqlite3_column_int(stmt, 0) == 23887);
    CHECK(sqlite3_column_int(stmt, 1) == -8);
    CHECK(sqlite3_column_int(stmt, 2) == -2);
    CHECK(sqlite3_column_int(stmt, 3) == 14901);
    CHECK(sqlite3_column_int(stmt, 4) == -7);
    CHECK(sqlite3_column_int(stmt, 5) == 3);
    sqlite3_finalize(stmt);
    sqlite3_close(checkDb);
}

TEST_CASE("TelemetryStore serves v4 32-bit high-res voltage/current across series, rollup, histogram, CSV, and Influx batch",
          "[psb_store][v4][high-res]") {
    const std::string dbPath = psb::test::tempPath("store_high_res.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700020020000LL;
    auto snap = makeSyntheticSnapshot("jw_hvb", 800037, 814246, 800000, 800000,
                                      psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
    auto& b = snap.boards[0];
    b.systemInfo.protoMajor = VC_PROTOCOL_MAJOR;
    b.systemInfo.protoMinor = VC_PROTOCOL_MINOR;
    b.systemInfo.voltageUnitExp = -3;   // 1 mV/LSB
    b.systemInfo.currentUnitExp = -12;  // 1 pA/LSB
    auto& ch = b.channels[0];
    ch.live.voltageRaw = 800037;
    ch.live.currentRaw = 814246;
    ch.config.configuredTargetVRaw = 800000;
    ch.live.operationalTargetVoltageRaw = 800000;
    ch.live.hasRawAdcVoltage = true;
    ch.live.hasRawAdcCurrent = true;
    ch.live.rawAdcVoltage = 3350094;
    ch.live.rawAdcCurrent = 546236;
    ch.calibration.measVCalK = 239869926U;
    ch.calibration.measVCalKExp = -9;
    ch.calibration.measVCalB = -241;
    ch.calibration.measICalK = 149086155U;
    ch.calibration.measICalKExp = -8;
    ch.calibration.measICalB = -2302;

    const double expectedV = ch.measuredVoltageV(b.systemInfo.voltageUnitExp);
    const double expectedI = ch.measuredCurrentA(b.systemInfo.currentUnitExp);
    REQUIRE(expectedV == Catch::Approx(800.037).epsilon(1e-6));
    REQUIRE(expectedI == Catch::Approx(814.246e-9).epsilon(1e-6));

    REQUIRE(store.recordSnapshot(snap, t0));

    // 1. Raw querySeries
    const auto rawSeries = store.querySeries("jw_hvb", 0, t0 - 1000, t0 + 1000, 100);
    CHECK(rawSeries.voltageUnitExp == -3);
    CHECK(rawSeries.currentUnitExp == -12);
    REQUIRE(rawSeries.points.size() == 1);
    CHECK(rawSeries.points[0].vAvg == Catch::Approx(expectedV).epsilon(1e-6));
    CHECK(rawSeries.points[0].iAvgA == Catch::Approx(expectedI).epsilon(1e-6));

    // 2. Rollup 1m querySeries (span > 6 h triggers channel_rollup_1m)
    const auto rollupSeries = store.querySeries("jw_hvb", 0, t0 - 1000, t0 + 8LL * 3600LL * 1000LL, 100);
    CHECK(rollupSeries.voltageUnitExp == -3);
    REQUIRE(rollupSeries.points.size() == 1);
    CHECK(rollupSeries.points[0].vAvg == Catch::Approx(expectedV).epsilon(1e-6));
    CHECK(rollupSeries.points[0].iAvgA == Catch::Approx(expectedI).epsilon(1e-6));

    // 3. Histogram
    const auto hist = store.queryHistogram("jw_hvb", 0, t0 - 1000, t0 + 1000, 10);
    CHECK(hist.voltageUnitExp == -3);
    REQUIRE(hist.voltage.sampleCount == 1);
    REQUIRE(hist.current.sampleCount == 1);
    CHECK(hist.voltage.mean == Catch::Approx(expectedV).epsilon(1e-6));
    CHECK(hist.current.mean == Catch::Approx(expectedI).epsilon(1e-6));

    // 4. CSV export uses native 1 mV/LSB V and 1 pA/LSB I
    const std::string csv = store.exportCsv("jw_hvb", 0, t0 - 1000, t0 + 1000);
    CHECK(csv.find("800.037") != std::string::npos);

    // 5. InfluxDB unpushed channel batch carries vRaw/iRaw + unit exponents
    const auto unpushed = store.readUnpushedChannelBatch("influx", 10);
    REQUIRE(unpushed.size() == 1);
    CHECK(unpushed[0].voltageUnitExp == -3);
    CHECK(unpushed[0].currentUnitExp == -12);
    CHECK(unpushed[0].vRaw == 800037);
    CHECK(unpushed[0].iRaw == 814246);

    // 6. OpenMetrics / Prometheus uses native v4 V and I
    const std::string prom = formatOpenMetrics(snap, InfluxSinkStatus{}, 1, t0);
    CHECK(prom.find("800.037") != std::string::npos);
}

TEST_CASE("TelemetryStore atomically rescales history on v3<->v4 unit-exponent transitions",
          "[psb_store][v4][rescale]") {
    const std::string dbPath = psb::test::tempPath("store_rescale_v3_v4.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700030040000LL;
    // Seed HVB v3 row (-1 / -10) and LVB v3 row (-1 / -3)
    auto hvbV3 = makeSyntheticSnapshot("jw_hvb", 8005, 8142, 8000, 8000,
                                       psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
    hvbV3.boards[0].systemInfo.voltageUnitExp = -1;
    hvbV3.boards[0].systemInfo.currentUnitExp = -10;
    hvbV3.boards[0].channels[0].live.hasRawAdcVoltage = true;
    hvbV3.boards[0].channels[0].live.rawAdcVoltage = 3350094;
    hvbV3.boards[0].channels[0].live.hasRawAdcCurrent = true;
    hvbV3.boards[0].channels[0].live.rawAdcCurrent = 546236;
    REQUIRE(store.recordSnapshot(hvbV3, t0));

    auto lvbV3 = makeSyntheticSnapshot("jw_lvb", 123, 456, 120, 120,
                                       psb::ChStatus::OUTPUT_ENABLE_ACTIVE, 0);
    lvbV3.boards[0].systemInfo.voltageUnitExp = -1;
    lvbV3.boards[0].systemInfo.currentUnitExp = -3;
    REQUIRE(store.recordSnapshot(lvbV3, t0));

    // Close and reopen so cache miss exercises DB-backed exponent transition detection
    store.close();
    REQUIRE(store.open(dbPath, err));

    // Upgrade HVB to v4 (-3 / -12) and LVB to v4 (-3 / -6)
    auto hvbV4 = makeSyntheticSnapshot("jw_hvb", 800537, 814246, 800000, 800000,
                                       psb::ChStatus::OUTPUT_ENABLE_ACTIVE | psb::ChStatus::OUTPUT_DRIVE_NONZERO, 0);
    hvbV4.boards[0].systemInfo.voltageUnitExp = -3;
    hvbV4.boards[0].systemInfo.currentUnitExp = -12;
    REQUIRE(store.recordSnapshot(hvbV4, t0 + 1000LL));

    auto lvbV4 = makeSyntheticSnapshot("jw_lvb", 12345, 456789, 12000, 12000,
                                       psb::ChStatus::OUTPUT_ENABLE_ACTIVE, 0);
    lvbV4.boards[0].systemInfo.voltageUnitExp = -3;
    lvbV4.boards[0].systemInfo.currentUnitExp = -6;
    REQUIRE(store.recordSnapshot(lvbV4, t0 + 1000LL));

    // Verify raw series preserves physical values for both old and new samples
    const auto hvbRaw = store.querySeries("jw_hvb", 0, t0 - 1000, t0 + 2000, 100);
    CHECK(hvbRaw.voltageUnitExp == -3);
    CHECK(hvbRaw.currentUnitExp == -12);
    REQUIRE(hvbRaw.points.size() == 2);
    CHECK(hvbRaw.points[0].vAvg == Catch::Approx(800.5).epsilon(1e-6));
    CHECK(hvbRaw.points[0].iAvgA == Catch::Approx(814.2e-9).epsilon(1e-6));
    CHECK(hvbRaw.points[1].vAvg == Catch::Approx(800.537).epsilon(1e-6));
    CHECK(hvbRaw.points[1].iAvgA == Catch::Approx(814.246e-9).epsilon(1e-6));

    // Verify 1m rollup rescaled cleanly (span > 6h forces rollup_1m)
    const auto hvbRollup = store.querySeries("jw_hvb", 0, t0 - 1000, t0 + 8LL * 3600LL * 1000LL, 100);
    REQUIRE(hvbRollup.points.size() == 1);
    CHECK(hvbRollup.points[0].vAvg == Catch::Approx((800.5 + 800.537) * 0.5).epsilon(1e-6));
    CHECK(hvbRollup.points[0].iAvgA == Catch::Approx((814.2e-9 + 814.246e-9) * 0.5).epsilon(1e-6));

    // Verify LVB (-3 -> -6, x1000) rescaled cleanly
    const auto lvbRaw = store.querySeries("jw_lvb", 0, t0 - 1000, t0 + 2000, 100);
    REQUIRE(lvbRaw.points.size() == 2);
    CHECK(lvbRaw.points[0].vAvg == Catch::Approx(12.3).epsilon(1e-6));
    CHECK(lvbRaw.points[0].iAvgA == Catch::Approx(0.456).epsilon(1e-6));
    CHECK(lvbRaw.points[1].vAvg == Catch::Approx(12.345).epsilon(1e-6));
    CHECK(lvbRaw.points[1].iAvgA == Catch::Approx(0.456789).epsilon(1e-6));

    // Verify raw_adc_* untouched and Influx batch carries rescaled v4 integers
    const auto csv = store.exportCsv("jw_hvb", 0, t0 - 1000, t0 + 2000);
    CHECK(csv.find("3350094,546236") != std::string::npos);
    const auto batch = store.readUnpushedChannelBatch("rescale_test", 10);
    REQUIRE(batch.size() == 4);
    CHECK(batch[0].vRaw == 800500);
    CHECK(batch[0].iRaw == 814200);
    CHECK(batch[1].vRaw == 12300);
    CHECK(batch[1].iRaw == 456000);

    // Downscale round-trip: HVB back to v3 (-1 / -10) rounds symmetrically without throwing
    auto hvbBack = makeSyntheticSnapshot("jw_hvb", 8005, 8142, 8000, 8000, 0, 0);
    hvbBack.boards[0].systemInfo.voltageUnitExp = -1;
    hvbBack.boards[0].systemInfo.currentUnitExp = -10;
    REQUIRE(store.recordSnapshot(hvbBack, t0 + 2000LL));
    const auto hvbDown = store.querySeries("jw_hvb", 0, t0 - 1000, t0 + 3000, 100);
    CHECK(hvbDown.voltageUnitExp == -1);
    CHECK(hvbDown.currentUnitExp == -10);
    REQUIRE(hvbDown.points.size() == 3);
    CHECK(hvbDown.points[0].vAvg == Catch::Approx(800.5).epsilon(1e-6));
    CHECK(hvbDown.points[1].vAvg == Catch::Approx(800.5).epsilon(1e-6)); // 800537 -> 8005
    CHECK(hvbDown.points[1].iAvgA == Catch::Approx(814.2e-9).epsilon(1e-6));
}

TEST_CASE("InfluxPushSink escapes tags, quarantines HTTP 400 poison rows, and enforces retention safety floor",
          "[psb_store][influx][retention]") {
    REQUIRE(InfluxPushSink::escapeTagValue("a\\b,c=d e\r\n\t") == "a\\\\b\\,c\\=d\\ e___");

    const std::string dbPath = psb::test::tempPath("store_influx_poison.sqlite");
    TelemetryStore store;
    std::string err;
    REQUIRE(store.open(dbPath, err));

    const int64_t t0 = 1700040000000LL;
    REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("good_board", 100, 10, 100, 100, 3, 0), t0));
    REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("poison_board", 200, 20, 200, 200, 3, 0), t0 + 1000));
    REQUIRE(store.recordSnapshot(makeSyntheticSnapshot("good_board", 300, 30, 300, 300, 3, 0), t0 + 2000));

    MockInfluxServer server;
    REQUIRE(server.start());
    server.setRequestHandler([](const std::string& body) {
        return (body.find("poison_board") != std::string::npos) ? 400 : 204;
    });

    InfluxSinkConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(server.port());
    cfg.batchSize = 10;
    cfg.intervalMs = 60;
    cfg.requestTimeoutSec = 2.0;
    cfg.sinkName = "poison_sink";

    InfluxPushSink sink(store, cfg);
    sink.start();
    for (int i = 0; i < 60 && store.unpushedRowCount(cfg.sinkName) > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    sink.stop();
    server.stop();

    REQUIRE(store.unpushedRowCount(cfg.sinkName) == 0);
    const auto st = sink.status();
    CHECK(st.connected);
    CHECK(st.pushedRows == 4);  // 2 good channel + 2 good board rows
    CHECK(st.droppedRows == 2); // 1 poison channel + 1 poison board row

    // Verify StoreRuntimeAttachment::pruneNow() enforces retention safety floor on stalled cursor
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    constexpr int64_t kDayMs = 86400000LL;
    const std::string floorDbPath = psb::test::tempPath("store_retention_floor.sqlite");
    TelemetryStore floorStore;
    REQUIRE(floorStore.open(floorDbPath, err));
    RetentionConfig rcfg;
    rcfg.rawRetentionDays = 7;
    rcfg.rollupRetentionDays = 90;
    REQUIRE(floorStore.setRetentionConfig(rcfg, err));

    REQUIRE(floorStore.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 100, 10, 100, 100, 3, 0), nowMs - 20LL * kDayMs));
    REQUIRE(floorStore.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 200, 20, 200, 200, 3, 0), nowMs - 10LL * kDayMs));
    REQUIRE(floorStore.recordSnapshot(makeSyntheticSnapshot("jw_hvb", 300, 30, 300, 300, 3, 0), nowMs - 1LL * kDayMs));

    InfluxSinkConfig stalledCfg;
    stalledCfg.url = "http://127.0.0.1:1"; // unreachable/enabled sink, cursor remains at 0
    stalledCfg.sinkName = "stalled_sink";
    InfluxPushSink stalledSink(floorStore, stalledCfg);
    StoreRuntimeAttachment attach(floorStore, &stalledSink, stalledCfg.sinkName);
    const auto pruned = attach.pruneNow();
    CHECK(pruned.deletedChannelSamples == 1); // 20d (> 14d ceiling) pruned; 10d and 1d preserved
    CHECK(pruned.deletedBoardSamples == 1);
    CHECK(floorStore.totalSampleCount() == 2);
}
