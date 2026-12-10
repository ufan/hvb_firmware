#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>

#ifndef _WIN32
#include <arpa/inet.h>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

int reserveEphemeralPort() {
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

struct ChildDaemon {
    pid_t pid = -1;

    ChildDaemon(const std::string& exe, const std::vector<std::string>& args) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const auto& arg : args) {
            argv.push_back(const_cast<char*>(arg.c_str()));
        }
        argv.push_back(nullptr);

        pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            const int devnull = ::open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                ::dup2(devnull, STDOUT_FILENO);
                ::dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    ::close(devnull);
                }
            }
            ::execv(exe.c_str(), argv.data());
            _exit(127);
        }
    }

    ~ChildDaemon() {
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            int status = 0;
            (void)::waitpid(pid, &status, 0);
        }
    }

    bool terminateAndWaitZero(std::chrono::milliseconds timeout) {
        if (pid <= 0) {
            return false;
        }
        if (::kill(pid, SIGTERM) != 0) {
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        int status = 0;
        while (std::chrono::steady_clock::now() < deadline) {
            const pid_t rc = ::waitpid(pid, &status, WNOHANG);
            if (rc == pid) {
                pid = -1;
                return WIFEXITED(status) && WEXITSTATUS(status) == 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return false;
    }
};

int connectLoopback(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

struct HttpReply {
    int status = 0;
    std::string raw;
};

HttpReply sendHttpRequest(int port,
                          const std::string& method,
                          const std::string& path,
                          const std::string& apiKey = "",
                          const std::string& body = "",
                          int timeoutMs = 1500) {
    const int fd = connectLoopback(port);
    if (fd < 0) {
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
    if (!apiKey.empty()) {
        req << "x-psb-api-key: " << apiKey << "\r\n";
    }
    if (!body.empty()) {
        req << "Content-Type: application/json\r\n"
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

    std::string resp;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        resp.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);

    HttpReply reply;
    reply.raw = std::move(resp);
    std::istringstream lineStream(reply.raw);
    std::string httpVer;
    lineStream >> httpVer >> reply.status;
    return reply;
}

int openSseStream(int port, const std::string& apiKey, std::string* initialRead) {
    const int fd = connectLoopback(port);
    if (fd < 0) {
        return -1;
    }
    std::ostringstream req;
    req << "GET /api/events/stream HTTP/1.1\r\n"
        << "Host: 127.0.0.1:" << port << "\r\n"
        << "Accept: text/event-stream\r\n"
        << "x-psb-api-key: " << apiKey << "\r\n\r\n";
    const std::string wire = req.str();
    if (::send(fd, wire.data(), wire.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(wire.size())) {
        ::close(fd);
        return -1;
    }

    pollfd pfd{fd, POLLIN, 0};
    if (::poll(&pfd, 1, 1500) <= 0) {
        ::close(fd);
        return -1;
    }
    char buf[4096];
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) {
        ::close(fd);
        return -1;
    }
    initialRead->assign(buf, static_cast<size_t>(n));
    return fd;
}

bool waitForSubstringOnSocket(int fd, const std::string& needle, int timeoutMs) {
    std::string acc;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
        if (remaining <= 0) {
            break;
        }
        pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, static_cast<int>(remaining)) <= 0) {
            break;
        }
        char buf[4096];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        acc.append(buf, static_cast<size_t>(n));
        if (acc.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("psb-svc + psb-gateway subprocesses - concurrent SSE streams do not starve HTTP and SIGTERM exits 0",
          "[daemon_lifecycle]") {
    const std::string socketPath = psb::test::tempPath("lifecycle.sock");
    const std::string topologyPath = psb::test::tempPath("topology.toml");
    const std::string svcCfgPath = psb::test::tempPath("psb-svc.toml");
    const std::string gwCfgPath = psb::test::tempPath("psb-gateway.toml");
    const int port = reserveEphemeralPort();
    const std::string apiKey = "test-operator-secret-key";

    {
        std::ofstream topo(topologyPath);
        topo << "[[bus]]\n"
             << "name = \"bus1\"\n"
             << "port = \"/dev/does-not-exist-psb-lifecycle\"\n"
             << "baud_rate = 115200\n"
             << "  [[bus.board]]\n"
             << "  nickname = \"bench-hvb\"\n"
             << "  slave_id = 1\n";
    }
    {
        std::ofstream svcCfg(svcCfgPath);
        svcCfg << "instance_id = \"lifecycle-test\"\n"
               << "topology_path = \"" << topologyPath << "\"\n"
               << "socket_path = \"" << socketPath << "\"\n"
               << "connect_timeout_ms = 100\n"
               << "poll_interval_ms = 1000\n"
               << "allow_local_mutating_operations = true\n"
               << "allow_remote_mutating_operations = true\n";
    }
    {
        std::ofstream gwCfg(gwCfgPath);
        gwCfg << "listen_host = \"127.0.0.1\"\n"
              << "listen_port = " << port << "\n"
              << "service_socket_path = \"" << socketPath << "\"\n"
              << "require_api_key = true\n"
              << "allow_writes = true\n"
              << "[[operator]]\n"
              << "id = \"op1\"\n"
              << "display_name = \"Bench Operator\"\n"
              << "api_key = \"" << apiKey << "\"\n"
              << "credential_type = \"individual\"\n"
              << "roles = [\"operator\"]\n";
    }

    ChildDaemon svc(PSB_SVC_BIN, {"--config", svcCfgPath});

    // Wait for Unix socket to appear
    const auto sockDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!std::filesystem::exists(socketPath) && std::chrono::steady_clock::now() < sockDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(std::filesystem::exists(socketPath));

    ChildDaemon gw(PSB_GATEWAY_BIN, {"--config", gwCfgPath});

    // Wait for psb-gateway HTTP listener to accept requests
    HttpReply healthReply;
    const auto httpDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < httpDeadline) {
        healthReply = sendHttpRequest(port, "GET", "/api/health", apiKey);
        if (healthReply.status == 200) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    REQUIRE(healthReply.status == 200);
    CHECK(healthReply.raw.find("\"instanceId\":\"lifecycle-test\"") != std::string::npos);

    // Unauthenticated requests must be rejected with 401
    CHECK(sendHttpRequest(port, "GET", "/api/health").status == 401);

    // Embedded web UI is served on / without authentication; calibration routes return 501.
    const auto spaReply = sendHttpRequest(port, "GET", "/");
    CHECK(spaReply.status == 200);
    CHECK(spaReply.raw.find("<html") != std::string::npos);
    CHECK(sendHttpRequest(port, "POST", "/api/calibration/unlock", apiKey, "{}").status == 501);

    // Open /api/live/stream with ?api_key=... and verify immediate snapshot frame.
    {
        const int liveFd = connectLoopback(port);
        REQUIRE(liveFd >= 0);
        std::ostringstream liveReq;
        liveReq << "GET /api/live/stream?api_key=" << apiKey << " HTTP/1.1\r\n"
                << "Host: 127.0.0.1:" << port << "\r\n"
                << "Accept: text/event-stream\r\n\r\n";
        const std::string wire = liveReq.str();
        REQUIRE(::send(liveFd, wire.data(), wire.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(wire.size()));
        CHECK(waitForSubstringOnSocket(liveFd, "event: snapshot", 1500));
        ::close(liveFd);
    }

    // Open 6 concurrent persistent SSE connections (exceeding the 4-thread Drogon I/O pool!)
    std::vector<int> sseFds;
    for (int i = 0; i < 6; ++i) {
        std::string initial;
        const int fd = openSseStream(port, apiKey, &initial);
        REQUIRE(fd >= 0);
        CHECK(initial.find("HTTP/1.1 200") != std::string::npos);
        CHECK(initial.find("text/event-stream") != std::string::npos);
        sseFds.push_back(fd);
    }

    // Prove zero I/O thread starvation while all 6 SSE streams remain open:
    for (int i = 0; i < 5; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto h = sendHttpRequest(port, "GET", "/api/health", apiKey, "", 500);
        const auto ev = sendHttpRequest(port, "GET", "/api/events?after=0&limit=10", apiKey, "", 500);
        const auto dtMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
                .count();
        REQUIRE(h.status == 200);
        REQUIRE(ev.status == 200);
        CHECK(dtMs < 400);
    }

    // Acquire write lease and trigger a board connect command so psb-svc emits live CommandAccepted/Finished events
    const auto acquire = sendHttpRequest(
        port, "POST", "/api/write-lease/acquire", apiKey, R"({"participantId":"tab-1","meta":{"ok":true}})");
    REQUIRE(acquire.status == 200);

    // Trigger a mutating command via auto-extracting leaseId
    const auto leasePos = acquire.raw.find("\"leaseId\":\"");
    REQUIRE(leasePos != std::string::npos);
    const auto idStart = leasePos + 11;
    const auto idEnd = acquire.raw.find('"', idStart);
    REQUIRE(idEnd != std::string::npos);
    const std::string leaseId = acquire.raw.substr(idStart, idEnd - idStart);

    const auto cmdResp = sendHttpRequest(port,
                                         "POST",
                                         "/api/boards/bench-hvb/connect",
                                         apiKey,
                                         "{\"expectedLeaseId\":\"" + leaseId + "\",\"participantId\":\"tab-1\"}");
    // Offline non-existent serial port returns command failure/conflict, while emitting command events to EventRing!
    CHECK(cmdResp.status != 0);

    // Every open SSE client must receive the pushed `event: psb` frame in real time
    for (const int fd : sseFds) {
        CHECK(waitForSubstringOnSocket(fd, "event: psb", 1000));
    }

    // Send SIGTERM to psb-gateway WHILE all 6 SSE streams are still open -> must exit 0 cleanly within 2s!
    CHECK(gw.terminateAndWaitZero(std::chrono::milliseconds(2000)));

    for (const int fd : sseFds) {
        ::close(fd);
    }

    // Send SIGTERM to psb-svc -> must exit 0 cleanly within 2s!
    CHECK(svc.terminateAndWaitZero(std::chrono::milliseconds(2000)));
}
#endif
