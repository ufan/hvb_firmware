// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"

#include "store_detail.h"
#include "types.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace psb::store {

namespace {

#ifdef _WIN32
using SocketFd = SOCKET;
constexpr SocketFd kInvalidSocket = INVALID_SOCKET;

void ensureWsaInitialized() {
    struct WsaRuntime {
        bool ok = false;
        WsaRuntime() {
            WSADATA wsa{};
            ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        }
        ~WsaRuntime() {
            if (ok) {
                WSACleanup();
            }
        }
    };
    static WsaRuntime runtime;
    (void)runtime;
}

void closeSocket(SocketFd fd) {
    if (fd != kInvalidSocket) {
        ::closesocket(fd);
    }
}

void shutdownSocket(SocketFd fd) {
    if (fd != kInvalidSocket) {
        ::shutdown(fd, SD_BOTH);
    }
}

bool setNonBlocking(SocketFd fd, bool enable) {
    u_long mode = enable ? 1UL : 0UL;
    return ::ioctlsocket(fd, FIONBIO, &mode) == 0;
}

bool isConnectInProgress() {
    const int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
}

bool isSocketEintr() {
    return WSAGetLastError() == WSAEINTR;
}

int getSocketError(SocketFd fd) {
    int err = 0;
    int len = sizeof(err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) != 0) {
        return WSAGetLastError();
    }
    return err;
}

std::string socketErrorString(int err) {
    return "WSA error " + std::to_string(err);
}

int lastSocketErrCode() {
    return WSAGetLastError();
}

bool applySocketTimeouts(SocketFd fd, int timeoutMs) {
    const DWORD ms = static_cast<DWORD>(std::max(1, timeoutMs));
    const bool sndOk = (::setsockopt(fd,
                                     SOL_SOCKET,
                                     SO_SNDTIMEO,
                                     reinterpret_cast<const char*>(&ms),
                                     sizeof(ms)) == 0);
    const bool rcvOk = (::setsockopt(fd,
                                     SOL_SOCKET,
                                     SO_RCVTIMEO,
                                     reinterpret_cast<const char*>(&ms),
                                     sizeof(ms)) == 0);
    return sndOk && rcvOk;
}

int waitSocketWritable(SocketFd fd, int sliceMs) {
    fd_set wfds;
    fd_set efds;
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(fd, &wfds);
    FD_SET(fd, &efds);
    timeval tv{};
    tv.tv_sec = sliceMs / 1000;
    tv.tv_usec = (sliceMs % 1000) * 1000;
    return ::select(0, nullptr, &wfds, &efds, &tv);
}

#else
using SocketFd = int;
constexpr SocketFd kInvalidSocket = -1;

void closeSocket(SocketFd fd) {
    if (fd != kInvalidSocket) {
        ::close(fd);
    }
}

void shutdownSocket(SocketFd fd) {
    if (fd != kInvalidSocket) {
        ::shutdown(fd, SHUT_RDWR);
    }
}

bool setNonBlocking(SocketFd fd, bool enable) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    const int next = enable ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, next) == 0;
}

bool isConnectInProgress() {
    return errno == EINPROGRESS || errno == EALREADY;
}

bool isSocketEintr() {
    return errno == EINTR;
}

int getSocketError(SocketFd fd) {
    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) {
        return errno;
    }
    return err;
}

std::string socketErrorString(int err) {
    const char* msg = std::strerror(err);
    return msg ? std::string(msg) : ("errno " + std::to_string(err));
}

int lastSocketErrCode() {
    return errno;
}

bool applySocketTimeouts(SocketFd fd, int timeoutMs) {
    const int clamped = std::max(1, timeoutMs);
    timeval tv{};
    tv.tv_sec = clamped / 1000;
    tv.tv_usec = (clamped % 1000) * 1000;
    const bool sndOk = (::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0);
    const bool rcvOk = (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
#ifdef SO_NOSIGPIPE
    int yes = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    return sndOk && rcvOk;
}

int waitSocketWritable(SocketFd fd, int sliceMs) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    while (true) {
        const int rc = ::poll(&pfd, 1, sliceMs);
        if (rc < 0 && errno == EINTR) {
            return 0;
        }
        return rc;
    }
}
#endif

struct AddrInfoGuard {
    addrinfo* list = nullptr;
    ~AddrInfoGuard() {
        if (list) {
            ::freeaddrinfo(list);
        }
    }
};

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string urlEncode(const std::string& in) {
    std::ostringstream out;
    for (unsigned char c : in) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out << static_cast<char>(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            out << hex;
        }
    }
    return out.str();
}

struct ParsedHttpUrl {
    bool valid = false;
    std::string host;
    int port = 80;
    std::string hostHeader;
    std::string pathPrefix;
    std::string error;
};

ParsedHttpUrl parseHttpUrl(const std::string& rawUrl) {
    ParsedHttpUrl out;
    const std::string url = trimAscii(rawUrl);
    if (url.empty()) {
        return out;
    }

    std::string scheme = "http";
    std::string rest = url;
    const auto schemeEnd = url.find("://");
    if (schemeEnd != std::string::npos) {
        scheme = toLowerAscii(url.substr(0, schemeEnd));
        rest = url.substr(schemeEnd + 3);
    }

    if (scheme == "https") {
        out.error = "HTTPS URLs are not supported without TLS; use http://";
        return out;
    }
    if (scheme != "http") {
        out.error = "Unsupported URL scheme '" + scheme + "://' (expected http://)";
        return out;
    }

    const size_t delim = rest.find_first_of("/?#");
    const std::string authority = (delim == std::string::npos) ? rest : rest.substr(0, delim);
    std::string rawPath;
    if (delim != std::string::npos && rest[delim] == '/') {
        const size_t pathEnd = rest.find_first_of("?#", delim);
        rawPath = (pathEnd == std::string::npos) ? rest.substr(delim) : rest.substr(delim, pathEnd - delim);
    }

    if (authority.empty()) {
        out.error = "Missing host in InfluxDB URL";
        return out;
    }
    if (authority.find('@') != std::string::npos) {
        out.error = "Userinfo in InfluxDB URL is not supported";
        return out;
    }

    bool hasExplicitPort = false;
    std::string portStr;
    if (authority.front() == '[') {
        const size_t closeBracket = authority.find(']');
        if (closeBracket == std::string::npos) {
            out.error = "Malformed IPv6 host in InfluxDB URL";
            return out;
        }
        out.host = authority.substr(1, closeBracket - 1);
        const std::string after = authority.substr(closeBracket + 1);
        if (!after.empty()) {
            if (after.front() != ':') {
                out.error = "Malformed port after IPv6 host in InfluxDB URL";
                return out;
            }
            portStr = after.substr(1);
            hasExplicitPort = true;
        }
    } else {
        const size_t firstColon = authority.find(':');
        if (firstColon != std::string::npos) {
            if (authority.find(':', firstColon + 1) != std::string::npos) {
                out.error = "IPv6 host in InfluxDB URL must be bracketed";
                return out;
            }
            out.host = authority.substr(0, firstColon);
            portStr = authority.substr(firstColon + 1);
            hasExplicitPort = true;
        } else {
            out.host = authority;
        }
    }

    if (out.host.empty()) {
        out.error = "Missing host in InfluxDB URL";
        return out;
    }
    for (unsigned char c : out.host) {
        if (std::isspace(c) || std::iscntrl(c)) {
            out.error = "Invalid whitespace or control character in InfluxDB host";
            return out;
        }
    }

    if (hasExplicitPort) {
        if (portStr.empty()) {
            out.error = "Empty port in InfluxDB URL";
            return out;
        }
        long parsedPort = 0;
        for (unsigned char c : portStr) {
            if (!std::isdigit(c)) {
                out.error = "Invalid non-numeric port '" + portStr + "' in InfluxDB URL";
                return out;
            }
            parsedPort = parsedPort * 10 + (c - '0');
            if (parsedPort > 65535) {
                out.error = "Port out of range in InfluxDB URL";
                return out;
            }
        }
        if (parsedPort < 1) {
            out.error = "Port must be between 1 and 65535 in InfluxDB URL";
            return out;
        }
        out.port = static_cast<int>(parsedPort);
    } else {
        out.port = 80;
    }

    while (!rawPath.empty() && rawPath.back() == '/') {
        rawPath.pop_back();
    }
    static constexpr const char kWriteSuffix[] = "/api/v2/write";
    constexpr size_t kWriteSuffixLen = sizeof(kWriteSuffix) - 1;
    if (rawPath == kWriteSuffix) {
        rawPath.clear();
    } else if (rawPath.size() > kWriteSuffixLen &&
               rawPath.compare(rawPath.size() - kWriteSuffixLen, kWriteSuffixLen, kWriteSuffix) == 0) {
        rawPath.erase(rawPath.size() - kWriteSuffixLen);
    }
    out.pathPrefix = std::move(rawPath);

    const bool isIpv6 = (out.host.find(':') != std::string::npos);
    out.hostHeader = isIpv6 ? ("[" + out.host + "]") : out.host;
    if (hasExplicitPort || out.port != 80) {
        out.hostHeader += ":" + std::to_string(out.port);
    }

    out.valid = true;
    return out;
}

struct HttpHeaderInfo {
    int statusCode = 0;
    bool hasContentLength = false;
    size_t contentLength = 0;
    bool chunked = false;
};

bool parseHttpHeaders(const std::string& headerBlock, HttpHeaderInfo& info) {
    const size_t firstLineEnd = headerBlock.find("\r\n");
    const std::string statusLine =
        (firstLineEnd == std::string::npos) ? headerBlock : headerBlock.substr(0, firstLineEnd);
    if (statusLine.rfind("HTTP/", 0) != 0) {
        return false;
    }
    const size_t sp = statusLine.find(' ');
    if (sp == std::string::npos) {
        return false;
    }
    size_t codeStart = sp;
    while (codeStart < statusLine.size() && statusLine[codeStart] == ' ') {
        ++codeStart;
    }
    if (codeStart + 3 > statusLine.size()) {
        return false;
    }
    int code = 0;
    for (size_t i = 0; i < 3; ++i) {
        const unsigned char c = static_cast<unsigned char>(statusLine[codeStart + i]);
        if (!std::isdigit(c)) {
            return false;
        }
        code = code * 10 + (c - '0');
    }
    info.statusCode = code;

    size_t linePos = (firstLineEnd == std::string::npos) ? headerBlock.size() : (firstLineEnd + 2);
    while (linePos < headerBlock.size()) {
        const size_t nextEnd = headerBlock.find("\r\n", linePos);
        const std::string line = (nextEnd == std::string::npos)
            ? headerBlock.substr(linePos)
            : headerBlock.substr(linePos, nextEnd - linePos);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = toLowerAscii(trimAscii(line.substr(0, colon)));
            const std::string val = trimAscii(line.substr(colon + 1));
            if (name == "content-length") {
                try {
                    info.contentLength = static_cast<size_t>(std::stoull(val));
                    info.hasContentLength = true;
                } catch (const std::exception&) {
                    // Ignore malformed Content-Length and fall back to EOF.
                }
            } else if (name == "transfer-encoding") {
                if (toLowerAscii(val).find("chunked") != std::string::npos) {
                    info.chunked = true;
                }
            }
        }
        if (nextEnd == std::string::npos) {
            break;
        }
        linePos = nextEnd + 2;
    }
    return true;
}

bool decodeChunkedBody(const std::string& rawBody, std::string& decodedOut, bool& completeOut) {
    decodedOut.clear();
    completeOut = false;
    size_t pos = 0;
    while (pos < rawBody.size()) {
        const size_t lineEnd = rawBody.find("\r\n", pos);
        if (lineEnd == std::string::npos) {
            return true;
        }
        std::string sizeStr = rawBody.substr(pos, lineEnd - pos);
        const size_t semi = sizeStr.find(';');
        if (semi != std::string::npos) {
            sizeStr.resize(semi);
        }
        sizeStr = trimAscii(sizeStr);
        if (sizeStr.empty()) {
            return false;
        }
        size_t chunkLen = 0;
        try {
            size_t parsedChars = 0;
            chunkLen = static_cast<size_t>(std::stoull(sizeStr, &parsedChars, 16));
            if (parsedChars != sizeStr.size()) {
                return false;
            }
        } catch (const std::exception&) {
            return false;
        }
        pos = lineEnd + 2;
        if (chunkLen == 0) {
            if (rawBody.compare(pos, 2, "\r\n") == 0) {
                completeOut = true;
                return true;
            }
            const size_t trailerEnd = rawBody.find("\r\n\r\n", pos);
            if (trailerEnd != std::string::npos) {
                completeOut = true;
            }
            return true;
        }
        if (pos + chunkLen + 2 > rawBody.size()) {
            return true;
        }
        if (decodedOut.size() < 4096) {
            const size_t take = std::min<size_t>(chunkLen, 4096 - decodedOut.size());
            decodedOut.append(rawBody, pos, take);
        }
        pos += chunkLen;
        if (rawBody.compare(pos, 2, "\r\n") != 0) {
            return false;
        }
        pos += 2;
    }
    return true;
}

struct HttpPostResult {
    bool ok = false;
    int statusCode = 0;
    std::string bodySnippet;
    std::string error;
};

} // namespace

struct InfluxPushSink::TransportState {
    ParsedHttpUrl parsedUrl;
    std::mutex socketMutex;
    SocketFd activeSocket = kInvalidSocket;

    void setActiveSocket(SocketFd fd) {
        std::lock_guard<std::mutex> lock(socketMutex);
        activeSocket = fd;
    }

    void clearActiveSocket() {
        std::lock_guard<std::mutex> lock(socketMutex);
        activeSocket = kInvalidSocket;
    }

    void interrupt() {
        std::lock_guard<std::mutex> lock(socketMutex);
        if (activeSocket != kInvalidSocket) {
            shutdownSocket(activeSocket);
        }
    }
};

std::string InfluxPushSink::extractBaseUrl(const std::string& fullUrl) {
    const std::string trimmed = trimAscii(fullUrl);
    if (trimmed.empty()) {
        return {};
    }
    const auto schemeEnd = trimmed.find("://");
    if (schemeEnd == std::string::npos) {
        // Assume http:// if scheme omitted
        const auto slash = trimmed.find('/');
        return "http://" + (slash == std::string::npos ? trimmed : trimmed.substr(0, slash));
    }
    const auto hostStart = schemeEnd + 3;
    const auto pathStart = trimmed.find('/', hostStart);
    if (pathStart == std::string::npos) {
        return trimmed;
    }
    return trimmed.substr(0, pathStart);
}

std::string InfluxPushSink::escapeTagValue(const std::string& val) {
    std::string out;
    out.reserve(val.size() + 4);
    for (unsigned char uc : val) {
        const char c = static_cast<char>(uc);
        if (uc < 0x20 || uc == 0x7f) {
            out.push_back('_');
        } else if (c == '\\' || c == ',' || c == '=' || c == ' ') {
            out.push_back('\\');
            out.push_back(c);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string InfluxPushSink::formatChannelLine(const UnpushedChannelRow& row) {
    const double vScale = std::pow(10.0, static_cast<double>(row.voltageUnitExp));
    const double iScale = std::pow(10.0, static_cast<double>(row.currentUnitExp));
    const double vMeas = static_cast<double>(row.vRaw) * vScale;
    const double vTarget = static_cast<double>(row.targetVRaw) * vScale;
    const double iMeasA = static_cast<double>(row.iRaw) * iScale;

    std::string line;
    line.reserve(160);
    line += "psb_channel,board=";
    line += escapeTagValue(row.boardId);
    line += ",ch=";
    line += std::to_string(row.ch);
    line += " v_meas=";
    line += detail::formatFloat10g(vMeas);
    line += ",v_target=";
    line += detail::formatFloat10g(vTarget);
    line += ",i_meas_a=";
    line += detail::formatFloat10g(iMeasA);
    line += ",status=";
    line += std::to_string(row.statusFlags);
    line += "i,fault=";
    line += std::to_string(row.activeFault);
    line += "i ";
    line += std::to_string(row.tsMs);
    return line;
}

std::string InfluxPushSink::formatBoardLine(const UnpushedBoardRow& row) {
    const double bTemp = static_cast<double>(row.boardTempRaw) * 0.1;
    const double bRh = static_cast<double>(row.boardRhRaw) * 0.1;

    std::string line;
    line.reserve(192);
    line += "psb_board,board=";
    line += escapeTagValue(row.boardId);
    line += " board_temp_c=";
    line += detail::formatFloat10g(bTemp);
    line += ",board_rh_pct=";
    line += detail::formatFloat10g(bRh);

    const auto extTempRaw = static_cast<int16_t>(row.extTempRaw);
    const auto extRhRaw = static_cast<uint16_t>(row.extRhRaw);
    const auto extPressRaw = static_cast<uint16_t>(row.extPressRaw);
    if (psb::isExtEnvTempValid(extTempRaw)) {
        line += ",ext_temp_c=";
        line += detail::formatFloat10g(static_cast<double>(extTempRaw) * 0.1);
    }
    if (psb::isExtEnvHumidityValid(extRhRaw)) {
        line += ",ext_rh_pct=";
        line += detail::formatFloat10g(static_cast<double>(extRhRaw) * 0.1);
    }
    if (psb::isExtEnvPressureValid(extPressRaw)) {
        line += ",ext_press_hpa=";
        line += detail::formatFloat10g(static_cast<double>(extPressRaw) * 0.1);
    }
    line += " ";
    line += std::to_string(row.tsMs);
    return line;
}

InfluxPushSink::InfluxPushSink(TelemetryStore& store, InfluxSinkConfig config)
    : m_store(store),
      m_config(std::move(config)),
      m_transport(std::make_unique<TransportState>()) {
    m_baseUrl = extractBaseUrl(m_config.url);
    m_transport->parsedUrl = parseHttpUrl(m_config.url);
    m_writePath = m_transport->parsedUrl.pathPrefix +
                  "/api/v2/write?org=" + urlEncode(m_config.org) +
                  "&bucket=" + urlEncode(m_config.bucket) +
                  "&precision=ms";
    m_status.enabled = !m_baseUrl.empty();
    if (m_status.enabled && !m_transport->parsedUrl.valid) {
        m_status.connected = false;
        m_status.lastError = m_transport->parsedUrl.error;
    }
}

InfluxPushSink::~InfluxPushSink() {
    stop();
}

void InfluxPushSink::start() {
    std::lock_guard<std::mutex> lock(m_wakeMutex);
    if (m_started || m_baseUrl.empty()) {
        return;
    }
    if (!m_transport->parsedUrl.valid) {
        std::lock_guard<std::mutex> stLock(m_statusMutex);
        m_status.connected = false;
        m_status.lastError = m_transport->parsedUrl.error;
        return;
    }
    m_started = true;
    m_stopRequested = false;
    m_flushRequested = true;
    m_workerThread = std::thread([this]() { workerLoop(); });
}

void InfluxPushSink::stop() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(m_wakeMutex);
        if (!m_started && !m_workerThread.joinable()) {
            return;
        }
        m_started = false;
        m_stopRequested = true;
        m_wakeCv.notify_all();
        toJoin = std::move(m_workerThread);
    }
    if (m_transport) {
        m_transport->interrupt();
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
}

void InfluxPushSink::triggerFlush() {
    std::lock_guard<std::mutex> lock(m_wakeMutex);
    if (!m_started || m_stopRequested) {
        return;
    }
    m_flushRequested = true;
    m_wakeCv.notify_one();
}

InfluxSinkStatus InfluxPushSink::status() const {
    InfluxSinkStatus copy;
    {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        copy = m_status;
    }
    if (copy.enabled && m_store.isOpen()) {
        copy.lagRows = m_store.unpushedRowCount(m_config.sinkName);
    }
    return copy;
}

bool InfluxPushSink::isStopRequested() const {
    std::lock_guard<std::mutex> lock(m_wakeMutex);
    return m_stopRequested;
}

void InfluxPushSink::workerLoop() {
    const auto interval = std::chrono::milliseconds(std::max(50, m_config.intervalMs));
    while (true) {
        {
            std::unique_lock<std::mutex> lock(m_wakeMutex);
            if (!m_stopRequested && !m_flushRequested) {
                m_wakeCv.wait_for(lock, interval, [this]() {
                    return m_stopRequested || m_flushRequested;
                });
            }
            if (m_stopRequested) {
                break;
            }
            m_flushRequested = false;
        }

        while (!isStopRequested()) {
            if (!drainOneBatch()) {
                break;
            }
        }
    }
}

void InfluxPushSink::postPayload(const std::string& payload,
                                 int& statusCodeOut,
                                 std::string& bodySnippetOut,
                                 std::string& errorOut,
                                 bool& transportOkOut) {
    statusCodeOut = 0;
    bodySnippetOut.clear();
    errorOut.clear();
    transportOkOut = false;

    const ParsedHttpUrl& url = m_transport->parsedUrl;
    std::ostringstream req;
    req << "POST " << m_writePath << " HTTP/1.1\r\n"
        << "Host: " << url.hostHeader << "\r\n"
        << "Content-Type: text/plain; charset=utf-8\r\n";
    if (!m_config.token.empty()) {
        req << "Authorization: Token " << m_config.token << "\r\n";
    }
    req << "Content-Length: " << payload.size() << "\r\n"
        << "Connection: close\r\n\r\n";
    std::string wire = req.str();
    wire += payload;

    const double rawTimeoutSec =
        (std::isfinite(m_config.requestTimeoutSec) && m_config.requestTimeoutSec > 0.0)
            ? m_config.requestTimeoutSec
            : 5.0;
    const int timeoutMs = std::max(50, static_cast<int>(std::llround(rawTimeoutSec * 1000.0)));

    HttpPostResult postRes;
    {
#ifdef _WIN32
        ensureWsaInitialized();
#endif
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;

        AddrInfoGuard addrs;
        const std::string portStr = std::to_string(url.port);
        const int gaiRc = ::getaddrinfo(url.host.c_str(), portStr.c_str(), &hints, &addrs.list);
        if (gaiRc != 0 || !addrs.list) {
            postRes.error = "HTTP resolve failed for " + url.host + ":" + portStr;
        } else {
            SocketFd connFd = kInvalidSocket;
            std::string connectErr = "HTTP connect failed";
            const auto connectDeadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

            for (addrinfo* ai = addrs.list; ai != nullptr; ai = ai->ai_next) {
                if (isStopRequested()) {
                    connectErr = "stopped";
                    break;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now >= connectDeadline) {
                    connectErr = "HTTP connect timed out";
                    break;
                }

                SocketFd fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
                if (fd == kInvalidSocket) {
                    connectErr = "socket() failed: " + socketErrorString(lastSocketErrCode());
                    continue;
                }

                m_transport->setActiveSocket(fd);
                (void)setNonBlocking(fd, true);
                const int crc = ::connect(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen));
                bool connected = false;
                if (crc == 0) {
                    connected = true;
                } else if (isConnectInProgress()) {
                    while (!isStopRequested()) {
                        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             connectDeadline - std::chrono::steady_clock::now())
                                             .count();
                        if (rem <= 0) {
                            connectErr = "HTTP connect timed out";
                            break;
                        }
                        const int sliceMs = static_cast<int>(std::min<int64_t>(rem, 100));
                        const int ready = waitSocketWritable(fd, sliceMs);
                        if (ready > 0) {
                            const int soErr = getSocketError(fd);
                            if (soErr == 0) {
                                connected = true;
                            } else {
                                connectErr = "HTTP connect failed: " + socketErrorString(soErr);
                            }
                            break;
                        }
                        if (ready < 0) {
                            connectErr = "HTTP connect poll failed: " + socketErrorString(lastSocketErrCode());
                            break;
                        }
                    }
                } else {
                    connectErr = "HTTP connect failed: " + socketErrorString(lastSocketErrCode());
                }

                if (connected) {
                    (void)setNonBlocking(fd, false);
                    (void)applySocketTimeouts(fd, timeoutMs);
                    connFd = fd;
                    break;
                }

                m_transport->clearActiveSocket();
                closeSocket(fd);
            }

            if (connFd == kInvalidSocket) {
                postRes.error = connectErr;
            } else {
                struct ActiveSocketCloser {
                    TransportState& transport;
                    SocketFd fd;
                    ~ActiveSocketCloser() {
                        transport.clearActiveSocket();
                        closeSocket(fd);
                    }
                } fdGuard{*m_transport, connFd};

                bool sendOk = true;
                size_t totalSent = 0;
                while (totalSent < wire.size()) {
                    if (isStopRequested()) {
                        postRes.error = "stopped";
                        sendOk = false;
                        break;
                    }
                    const size_t chunk = std::min<size_t>(wire.size() - totalSent, 65536);
#ifdef _WIN32
                    const int n = ::send(connFd, wire.data() + totalSent, static_cast<int>(chunk), 0);
#else
                    const int flags =
#ifdef MSG_NOSIGNAL
                        MSG_NOSIGNAL;
#else
                        0;
#endif
                    const ssize_t n = ::send(connFd, wire.data() + totalSent, chunk, flags);
#endif
                    if (n > 0) {
                        totalSent += static_cast<size_t>(n);
                        continue;
                    }
                    if (n < 0 && isSocketEintr()) {
                        continue;
                    }
                    postRes.error = "HTTP send failed: " + socketErrorString(lastSocketErrCode());
                    sendOk = false;
                    break;
                }

                if (sendOk) {
                    std::string raw;
                    raw.reserve(512);
                    char buf[4096];
                    size_t headerEnd = std::string::npos;
                    HttpHeaderInfo hdrInfo;
                    bool recvError = false;
                    bool responseComplete = false;
                    std::string chunkedDecoded;
                    constexpr size_t kMaxResponseBytes = 1048576;

                    while (!responseComplete && raw.size() < kMaxResponseBytes) {
                        if (isStopRequested()) {
                            postRes.error = "stopped";
                            recvError = true;
                            break;
                        }
#ifdef _WIN32
                        const int n = ::recv(connFd, buf, static_cast<int>(sizeof(buf)), 0);
#else
                        const ssize_t n = ::recv(connFd, buf, sizeof(buf), 0);
#endif
                        if (n == 0) {
                            break;
                        }
                        if (n < 0) {
                            if (isSocketEintr()) {
                                continue;
                            }
                            postRes.error = "HTTP recv failed: " + socketErrorString(lastSocketErrCode());
                            recvError = true;
                            break;
                        }
                        raw.append(buf, static_cast<size_t>(n));

                        if (headerEnd == std::string::npos) {
                            headerEnd = raw.find("\r\n\r\n");
                            if (headerEnd != std::string::npos) {
                                if (!parseHttpHeaders(raw.substr(0, headerEnd), hdrInfo)) {
                                    postRes.error = "Malformed HTTP response status/headers";
                                    recvError = true;
                                    break;
                                }
                            }
                        }

                        if (headerEnd != std::string::npos) {
                            const size_t bodyStart = headerEnd + 4;
                            if (hdrInfo.statusCode == 204 || hdrInfo.statusCode == 304 ||
                                (hdrInfo.statusCode >= 100 && hdrInfo.statusCode < 200)) {
                                responseComplete = true;
                            } else if (hdrInfo.hasContentLength) {
                                if (raw.size() >= bodyStart + hdrInfo.contentLength) {
                                    responseComplete = true;
                                }
                            } else if (hdrInfo.chunked) {
                                bool chunkDone = false;
                                if (!decodeChunkedBody(raw.substr(bodyStart), chunkedDecoded, chunkDone)) {
                                    postRes.error = "Malformed chunked HTTP response";
                                    recvError = true;
                                    break;
                                }
                                if (chunkDone) {
                                    responseComplete = true;
                                }
                            }
                        }
                    }

                    if (!recvError) {
                        if (headerEnd == std::string::npos) {
                            postRes.error = "Incomplete HTTP response (missing header terminator)";
                        } else {
                            postRes.ok = true;
                            postRes.statusCode = hdrInfo.statusCode;
                            const size_t bodyStart = headerEnd + 4;
                            if (hdrInfo.chunked) {
                                postRes.bodySnippet = chunkedDecoded.substr(0, 160);
                            } else if (raw.size() > bodyStart) {
                                const size_t avail = raw.size() - bodyStart;
                                const size_t take = hdrInfo.hasContentLength
                                    ? std::min(avail, std::min<size_t>(hdrInfo.contentLength, 160))
                                    : std::min<size_t>(avail, 160);
                                postRes.bodySnippet = raw.substr(bodyStart, take);
                            }
                        }
                    }
                }
            }
        }
    }

    statusCodeOut = postRes.statusCode;
    bodySnippetOut = std::move(postRes.bodySnippet);
    errorOut = std::move(postRes.error);
    transportOkOut = postRes.ok;
}

bool InfluxPushSink::drainOneBatch() {
    if (isStopRequested() || !m_store.isOpen() || !m_transport->parsedUrl.valid) {
        return false;
    }

    const int batchSize = std::max(1, m_config.batchSize);
    auto chRows = m_store.readUnpushedChannelBatch(m_config.sinkName, batchSize);
    auto bdRows = m_store.readUnpushedBoardBatch(m_config.sinkName, batchSize);

    if (chRows.empty() && bdRows.empty()) {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status.lagRows = 0;
        return false;
    }

    std::string payload;
    payload.reserve((chRows.size() + bdRows.size()) * 140);
    int64_t maxChId = 0;
    for (const auto& r : chRows) {
        payload += formatChannelLine(r);
        payload.push_back('\n');
        if (r.sampleId > maxChId) maxChId = r.sampleId;
    }
    int64_t maxBdId = 0;
    for (const auto& r : bdRows) {
        payload += formatBoardLine(r);
        payload.push_back('\n');
        if (r.sampleId > maxBdId) maxBdId = r.sampleId;
    }

    const int64_t batchRowCount = static_cast<int64_t>(chRows.size() + bdRows.size());
    const bool hitBatchLimit = (static_cast<int>(chRows.size()) >= batchSize) ||
                               (static_cast<int>(bdRows.size()) >= batchSize);

    int statusCode = 0;
    std::string bodySnippet;
    std::string postError;
    bool transportOk = false;
    postPayload(payload, statusCode, bodySnippet, postError, transportOk);

    if (isStopRequested()) {
        return false;
    }

    if (!transportOk) {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status.connected = false;
        m_status.lastError = postError;
        return false;
    }

    if (statusCode == 200 || statusCode == 204) {
        const int64_t nowMs = detail::nowEpochMs();
        const auto cur = m_store.getSinkCursor(m_config.sinkName);
        const int64_t nextChId = std::max(cur.lastSampleId, maxChId);
        const int64_t nextBdId = std::max(cur.lastBoardSampleId, maxBdId);
        m_store.advanceSinkCursor(m_config.sinkName, nextChId, nextBdId, nowMs);

        {
            std::lock_guard<std::mutex> lock(m_statusMutex);
            m_status.connected = true;
            m_status.pushedRows += batchRowCount;
            m_status.lastPushMs = nowMs;
            m_status.lastError.clear();
        }
        return hitBatchLimit;
    }

    // Permanent schema/line-protocol rejection (HTTP 400 / 422): isolate and quarantine
    // poison rows so valid siblings still push and sink_cursors never stall forever.
    if (statusCode == 400 || statusCode == 422) {
        int64_t pushed = 0;
        int64_t dropped = 0;
        std::string lastDropErr;
        auto cur = m_store.getSinkCursor(m_config.sinkName);
        int64_t nextChId = cur.lastSampleId;
        int64_t nextBdId = cur.lastBoardSampleId;
        bool abortedByTransient = false;

        for (const auto& r : chRows) {
            if (isStopRequested()) {
                abortedByTransient = true;
                break;
            }
            std::string singleLine = formatChannelLine(r);
            singleLine.push_back('\n');
            int sc = 0;
            std::string snip;
            std::string perr;
            bool ok = false;
            postPayload(singleLine, sc, snip, perr, ok);
            if (!ok || (sc != 200 && sc != 204 && sc != 400 && sc != 422)) {
                abortedByTransient = true;
                std::lock_guard<std::mutex> lock(m_statusMutex);
                m_status.connected = false;
                m_status.lastError = !ok ? perr : ("InfluxDB HTTP " + std::to_string(sc));
                break;
            }
            if (sc == 200 || sc == 204) {
                ++pushed;
            } else {
                ++dropped;
                lastDropErr = "Quarantined channel row id=" + std::to_string(r.sampleId) +
                              " (HTTP " + std::to_string(sc) +
                              (snip.empty() ? ")" : (": " + snip + ")"));
            }
            if (r.sampleId > nextChId) nextChId = r.sampleId;
        }

        if (!abortedByTransient) {
            for (const auto& r : bdRows) {
                if (isStopRequested()) {
                    abortedByTransient = true;
                    break;
                }
                std::string singleLine = formatBoardLine(r);
                singleLine.push_back('\n');
                int sc = 0;
                std::string snip;
                std::string perr;
                bool ok = false;
                postPayload(singleLine, sc, snip, perr, ok);
                if (!ok || (sc != 200 && sc != 204 && sc != 400 && sc != 422)) {
                    abortedByTransient = true;
                    std::lock_guard<std::mutex> lock(m_statusMutex);
                    m_status.connected = false;
                    m_status.lastError = !ok ? perr : ("InfluxDB HTTP " + std::to_string(sc));
                    break;
                }
                if (sc == 200 || sc == 204) {
                    ++pushed;
                } else {
                    ++dropped;
                    lastDropErr = "Quarantined board row id=" + std::to_string(r.sampleId) +
                                  " (HTTP " + std::to_string(sc) +
                                  (snip.empty() ? ")" : (": " + snip + ")"));
                }
                if (r.sampleId > nextBdId) nextBdId = r.sampleId;
            }
        }

        const int64_t nowMs = detail::nowEpochMs();
        if (nextChId > cur.lastSampleId || nextBdId > cur.lastBoardSampleId) {
            m_store.advanceSinkCursor(m_config.sinkName, nextChId, nextBdId, nowMs);
        }
        {
            std::lock_guard<std::mutex> lock(m_statusMutex);
            if (!abortedByTransient) {
                m_status.connected = true;
            }
            m_status.pushedRows += pushed;
            m_status.droppedRows += dropped;
            if (pushed > 0) {
                m_status.lastPushMs = nowMs;
            }
            if (dropped > 0 && !abortedByTransient) {
                m_status.lastError = lastDropErr;
            }
        }
        return !abortedByTransient && hitBatchLimit;
    }

    {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status.connected = false;
        m_status.lastError = "InfluxDB HTTP " + std::to_string(statusCode) +
                             (bodySnippet.empty() ? "" : (": " + bodySnippet));
    }
    return false;
}

} // namespace psb::store
