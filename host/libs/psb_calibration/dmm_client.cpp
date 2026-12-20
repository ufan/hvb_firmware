// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <setupapi.h>
#include <winusb.h>
#include <usb.h>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
#endif

#include "dmm_client.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace psb::cal {

namespace {

std::string trimCopy(const std::string& s) {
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

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    return toLowerCopy(haystack).find(toLowerCopy(needle)) != std::string::npos;
}

void setErr(std::string* errorOut, const std::string& msg) {
    if (errorOut) {
        *errorOut = msg;
    }
}

bool isScpiNoError(const std::string& errReply) {
    const std::string t = trimCopy(errReply);
    return t.rfind("+0", 0) == 0 || t.rfind("0,", 0) == 0 || t == "0";
}

bool parseDoubleStrict(const std::string& raw, double& out) {
    const std::string t = trimCopy(raw);
    if (t.empty()) {
        return false;
    }
    std::istringstream iss(t);
    iss.imbue(std::locale::classic());
    double val = 0.0;
    if (!(iss >> val)) {
        return false;
    }
    iss >> std::ws;
    if (!iss.eof() || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

std::string formatCompactDouble(double v) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << v;
    return oss.str();
}

#if defined(_WIN32)
bool ensureWinsock(std::string* errorOut) {
    static std::once_flag once;
    static int initRc = 0;
    std::call_once(once, []() {
        WSADATA wsa{};
        initRc = WSAStartup(MAKEWORD(2, 2), &wsa);
    });
    if (initRc != 0) {
        setErr(errorOut, "WSAStartup failed with code " + std::to_string(initRc));
        return false;
    }
    return true;
}

std::string formatWinError(DWORD errCode) {
    char* buf = nullptr;
    const DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        errCode,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buf),
        0,
        nullptr);
    std::string msg = "WinError " + std::to_string(errCode);
    if (len > 0 && buf) {
        msg += ": " + trimCopy(std::string(buf, len));
    }
    if (buf) {
        LocalFree(buf);
    }
    return msg;
}
#endif

// ---------------------------------------------------------------------------
// SCPI over TCP (POSIX + Winsock2)
// ---------------------------------------------------------------------------
class ScpiTcpDmmClient final : public ScpiDmmClientBase {
public:
    ScpiTcpDmmClient(std::string host, uint16_t port, DmmClientConfig cfg)
        : ScpiDmmClientBase(cfg.writeSettleMs)
        , m_host(std::move(host))
        , m_port(port)
        , m_timeoutMs(std::max(100, cfg.timeoutMs)) {}

    ~ScpiTcpDmmClient() override { close(); }

    DmmTransportKind transportKind() const override { return DmmTransportKind::TcpScpi; }

    std::string uri() const override {
        return "scpi://" + m_host + ":" + std::to_string(m_port);
    }

    bool connect(std::string* errorOut = nullptr) override {
        close();
        if (m_host.empty()) {
            setErr(errorOut, "Empty SCPI TCP host");
            return false;
        }
#if defined(_WIN32)
        if (!ensureWinsock(errorOut)) {
            return false;
        }
#endif
        struct addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        const std::string portStr = std::to_string(m_port);
        struct addrinfo* res = nullptr;
        const int gaiRc = ::getaddrinfo(m_host.c_str(), portStr.c_str(), &hints, &res);
        if (gaiRc != 0 || !res) {
            setErr(errorOut, "Failed to resolve SCPI host " + m_host + ":" + portStr);
            return false;
        }

        std::string lastErr = "Unable to connect to " + m_host + ":" + portStr;
        for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
#if defined(_WIN32)
            SOCKET s = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (s == INVALID_SOCKET) {
                lastErr = formatWinError(static_cast<DWORD>(WSAGetLastError()));
                continue;
            }
            u_long nonBlock = 1;
            ioctlsocket(s, FIONBIO, &nonBlock);
            int rc = ::connect(s, rp->ai_addr, static_cast<int>(rp->ai_addrlen));
            if (rc == SOCKET_ERROR) {
                const int wsaErr = WSAGetLastError();
                if (wsaErr != WSAEWOULDBLOCK) {
                    lastErr = formatWinError(static_cast<DWORD>(wsaErr));
                    ::closesocket(s);
                    continue;
                }
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(s, &wfds);
                TIMEVAL tv{};
                tv.tv_sec = m_timeoutMs / 1000;
                tv.tv_usec = (m_timeoutMs % 1000) * 1000;
                const int sel = ::select(0, nullptr, &wfds, nullptr, &tv);
                if (sel <= 0) {
                    lastErr = "SCPI TCP connect timed out (" + m_host + ":" + portStr + ")";
                    ::closesocket(s);
                    continue;
                }
                int soErr = 0;
                int soLen = sizeof(soErr);
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen);
                if (soErr != 0) {
                    lastErr = formatWinError(static_cast<DWORD>(soErr));
                    ::closesocket(s);
                    continue;
                }
            }
            nonBlock = 0;
            ioctlsocket(s, FIONBIO, &nonBlock);
            DWORD tmo = static_cast<DWORD>(m_timeoutMs);
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof(tmo));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tmo), sizeof(tmo));
            m_sock = s;
            break;
#else
            int s = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (s < 0) {
                lastErr = std::strerror(errno);
                continue;
            }
            const int oldFlags = ::fcntl(s, F_GETFL, 0);
            ::fcntl(s, F_SETFL, oldFlags | O_NONBLOCK);
            int rc = ::connect(s, rp->ai_addr, rp->ai_addrlen);
            if (rc < 0) {
                if (errno != EINPROGRESS) {
                    lastErr = std::strerror(errno);
                    ::close(s);
                    continue;
                }
                const auto connectDeadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(m_timeoutMs);
                int prc = 0;
                while (true) {
                    const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           connectDeadline - std::chrono::steady_clock::now())
                                           .count();
                    if (remMs <= 0) {
                        prc = 0;
                        break;
                    }
                    struct pollfd pfd{};
                    pfd.fd = s;
                    pfd.events = POLLOUT;
                    prc = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(1, remMs)));
                    if (prc < 0 && errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if (prc <= 0) {
                    lastErr = "SCPI TCP connect timed out (" + m_host + ":" + portStr + ")";
                    ::close(s);
                    continue;
                }
                int soErr = 0;
                socklen_t soLen = sizeof(soErr);
                if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0) {
                    lastErr = std::strerror(soErr ? soErr : errno);
                    ::close(s);
                    continue;
                }
            }
            ::fcntl(s, F_SETFL, oldFlags);
            struct timeval tv{};
            tv.tv_sec = m_timeoutMs / 1000;
            tv.tv_usec = (m_timeoutMs % 1000) * 1000;
            ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            m_fd = s;
            break;
#endif
        }
        ::freeaddrinfo(res);
        if (!isConnected()) {
            setErr(errorOut, lastErr);
            return false;
        }
        return true;
    }

    void close() override {
        clearCachedIdn();
#if defined(_WIN32)
        if (m_sock != INVALID_SOCKET) {
            ::closesocket(m_sock);
            m_sock = INVALID_SOCKET;
        }
#else
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
#endif
    }

    bool isConnected() const override {
#if defined(_WIN32)
        return m_sock != INVALID_SOCKET;
#else
        return m_fd >= 0;
#endif
    }

protected:
    bool writeLine(const std::string& line, std::string* errorOut) override {
        if (!isConnected()) {
            setErr(errorOut, "SCPI TCP socket not connected");
            return false;
        }
        const std::string msg = line + "\n";
        size_t sent = 0;
        while (sent < msg.size()) {
#if defined(_WIN32)
            const int n = ::send(m_sock, msg.data() + sent,
                                 static_cast<int>(msg.size() - sent), 0);
            if (n <= 0) {
                setErr(errorOut, "SCPI TCP send failed: " + formatWinError(static_cast<DWORD>(WSAGetLastError())));
                return false;
            }
#else
            const ssize_t n = ::send(m_fd, msg.data() + sent, msg.size() - sent, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("SCPI TCP send failed: ") + std::strerror(errno));
                return false;
            }
            if (n == 0) {
                setErr(errorOut, "SCPI TCP connection closed during send");
                return false;
            }
#endif
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    bool queryLine(const std::string& line, std::string& replyOut, std::string* errorOut) override {
#if !defined(_WIN32)
        // Drain any stale unread bytes before transmitting a new query.
        if (m_fd >= 0) {
            char drain[256];
            while (::recv(m_fd, drain, sizeof(drain), MSG_DONTWAIT) > 0) {}
        }
#endif
        if (!writeLine(line, errorOut)) {
            return false;
        }
        std::string buf;
        char chunk[1024];
#if !defined(_WIN32)
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(m_timeoutMs);
#endif
        while (buf.find('\n') == std::string::npos) {
#if defined(_WIN32)
            const int n = ::recv(m_sock, chunk, sizeof(chunk), 0);
            if (n == 0) {
                setErr(errorOut, "SCPI TCP connection closed waiting for " + line);
                return false;
            }
            if (n < 0) {
                setErr(errorOut, "SCPI TCP recv failed: " + formatWinError(static_cast<DWORD>(WSAGetLastError())));
                return false;
            }
#else
            const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
            if (remMs <= 0) {
                setErr(errorOut, "SCPI TCP timeout waiting for " + line);
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = m_fd;
            pfd.events = POLLIN;
            const int prc = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(1, remMs)));
            if (prc == 0) {
                setErr(errorOut, "SCPI TCP timeout waiting for " + line);
                return false;
            }
            if (prc < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("SCPI TCP poll failed: ") + std::strerror(errno));
                return false;
            }
            const ssize_t n = ::recv(m_fd, chunk, sizeof(chunk), 0);
            if (n == 0) {
                setErr(errorOut, "SCPI TCP connection closed waiting for " + line);
                return false;
            }
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                setErr(errorOut, std::string("SCPI TCP recv failed: ") + std::strerror(errno));
                return false;
            }
#endif
            buf.append(chunk, static_cast<size_t>(n));
            if (buf.size() > 65536) {
                setErr(errorOut, "SCPI TCP reply exceeded 64 KB without newline");
                return false;
            }
        }
        const size_t nl = buf.find('\n');
        replyOut = trimCopy(buf.substr(0, nl));
        return true;
    }

private:
    std::string m_host;
    uint16_t m_port = 5025;
    int m_timeoutMs = 5000;
#if defined(_WIN32)
    SOCKET m_sock = INVALID_SOCKET;
#else
    int m_fd = -1;
#endif
};

// ---------------------------------------------------------------------------
// SCPI over Serial / USB-CDC / USB-RS232
// ---------------------------------------------------------------------------
class ScpiSerialDmmClient final : public ScpiDmmClientBase {
public:
    ScpiSerialDmmClient(std::string portPath, int baudRate, DmmClientConfig cfg)
        : ScpiDmmClientBase(cfg.writeSettleMs)
        , m_portPath(std::move(portPath))
        , m_baudRate(baudRate)
        , m_timeoutMs(std::max(100, cfg.timeoutMs)) {}

    ~ScpiSerialDmmClient() override { close(); }

    DmmTransportKind transportKind() const override { return DmmTransportKind::SerialScpi; }

    std::string uri() const override {
        return "serial://" + m_portPath + "?baud=" + std::to_string(m_baudRate);
    }

    bool connect(std::string* errorOut = nullptr) override {
        close();
        if (m_portPath.empty()) {
            setErr(errorOut, "Empty SCPI serial port path");
            return false;
        }
#if defined(_WIN32)
        std::string openName = m_portPath;
        if (openName.rfind("\\\\.\\", 0) != 0 &&
            (containsCaseInsensitive(openName, "COM"))) {
            openName = "\\\\.\\" + openName;
        }
        HANDLE h = CreateFileA(openName.c_str(),
                               GENERIC_READ | GENERIC_WRITE,
                               0,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            setErr(errorOut, "Failed to open serial DMM port " + m_portPath + ": " +
                             formatWinError(GetLastError()));
            return false;
        }
        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        if (!GetCommState(h, &dcb)) {
            setErr(errorOut, "GetCommState failed: " + formatWinError(GetLastError()));
            CloseHandle(h);
            return false;
        }
        dcb.BaudRate = static_cast<DWORD>(m_baudRate);
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        if (!SetCommState(h, &dcb)) {
            setErr(errorOut, "SetCommState failed: " + formatWinError(GetLastError()));
            CloseHandle(h);
            return false;
        }
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = 50;
        to.ReadTotalTimeoutConstant = static_cast<DWORD>(m_timeoutMs);
        to.ReadTotalTimeoutMultiplier = 10;
        to.WriteTotalTimeoutConstant = static_cast<DWORD>(m_timeoutMs);
        to.WriteTotalTimeoutMultiplier = 10;
        if (!SetCommTimeouts(h, &to)) {
            setErr(errorOut, "SetCommTimeouts failed: " + formatWinError(GetLastError()));
            CloseHandle(h);
            return false;
        }
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
        m_handle = h;
        return true;
#else
        int fd = ::open(m_portPath.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (fd < 0) {
            setErr(errorOut, "Failed to open serial DMM port " + m_portPath + ": " +
                             std::strerror(errno));
            return false;
        }
        struct termios tio{};
        if (::tcgetattr(fd, &tio) != 0) {
            setErr(errorOut, std::string("tcgetattr failed: ") + std::strerror(errno));
            ::close(fd);
            return false;
        }
        ::cfmakeraw(&tio);
        speed_t spd = B115200;
        switch (m_baudRate) {
            case 9600: spd = B9600; break;
            case 19200: spd = B19200; break;
            case 38400: spd = B38400; break;
            case 57600: spd = B57600; break;
            case 115200: spd = B115200; break;
            default:
                setErr(errorOut, "Unsupported SCPI serial baud rate: " + std::to_string(m_baudRate));
                ::close(fd);
                return false;
        }
        ::cfsetispeed(&tio, spd);
        ::cfsetospeed(&tio, spd);
        tio.c_cflag = (tio.c_cflag & ~CSIZE) | CS8 | CLOCAL | CREAD;
        tio.c_cflag &= ~(PARENB | CSTOPB);
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 1;
        if (::tcsetattr(fd, TCSANOW, &tio) != 0) {
            setErr(errorOut, std::string("tcsetattr failed: ") + std::strerror(errno));
            ::close(fd);
            return false;
        }
        ::tcflush(fd, TCIOFLUSH);
        m_fd = fd;
        return true;
#endif
    }

    void close() override {
        clearCachedIdn();
#if defined(_WIN32)
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
#else
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
#endif
    }

    bool isConnected() const override {
#if defined(_WIN32)
        return m_handle != INVALID_HANDLE_VALUE;
#else
        return m_fd >= 0;
#endif
    }

protected:
    bool writeLine(const std::string& line, std::string* errorOut) override {
        if (!isConnected()) {
            setErr(errorOut, "SCPI serial port not connected");
            return false;
        }
        const std::string msg = line + "\n";
#if defined(_WIN32)
        DWORD written = 0;
        if (!WriteFile(m_handle, msg.data(), static_cast<DWORD>(msg.size()), &written, nullptr) ||
            written != msg.size()) {
            setErr(errorOut, "SCPI serial write failed: " + formatWinError(GetLastError()));
            return false;
        }
        return true;
#else
        size_t sent = 0;
        while (sent < msg.size()) {
            const ssize_t n = ::write(m_fd, msg.data() + sent, msg.size() - sent);
            if (n < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("SCPI serial write failed: ") + std::strerror(errno));
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
#endif
    }

    bool queryLine(const std::string& line, std::string& replyOut, std::string* errorOut) override {
#if !defined(_WIN32)
        if (m_fd >= 0) {
            char drain[256];
            struct pollfd dpfd{m_fd, POLLIN, 0};
            while (::poll(&dpfd, 1, 0) > 0 && (dpfd.revents & POLLIN)) {
                if (::read(m_fd, drain, sizeof(drain)) <= 0) break;
            }
        }
#endif
        if (!writeLine(line, errorOut)) {
            return false;
        }
        std::string buf;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_timeoutMs);
        char chunk[256];
        while (buf.find('\n') == std::string::npos) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                setErr(errorOut, "SCPI serial timeout waiting for " + line);
                return false;
            }
#if defined(_WIN32)
            DWORD nRead = 0;
            if (!ReadFile(m_handle, chunk, sizeof(chunk), &nRead, nullptr)) {
                setErr(errorOut, "SCPI serial read failed: " + formatWinError(GetLastError()));
                return false;
            }
            if (nRead > 0) {
                buf.append(chunk, nRead);
            }
#else
            const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            struct pollfd pfd{};
            pfd.fd = m_fd;
            pfd.events = POLLIN;
            const int prc = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(1, remMs)));
            if (prc == 0) {
                setErr(errorOut, "SCPI serial timeout waiting for " + line);
                return false;
            }
            if (prc < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("SCPI serial poll failed: ") + std::strerror(errno));
                return false;
            }
            const ssize_t n = ::read(m_fd, chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                setErr(errorOut, std::string("SCPI serial read failed: ") + std::strerror(errno));
                return false;
            }
            if (n > 0) {
                buf.append(chunk, static_cast<size_t>(n));
            }
#endif
            if (buf.size() > 65536) {
                setErr(errorOut, "SCPI serial reply exceeded 64 KB");
                return false;
            }
        }
        replyOut = trimCopy(buf.substr(0, buf.find('\n')));
        return true;
    }

private:
    std::string m_portPath;
    int m_baudRate = 115200;
    int m_timeoutMs = 5000;
#if defined(_WIN32)
    HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
    int m_fd = -1;
#endif
};

// ---------------------------------------------------------------------------
// SCPI over USB / USBTMC
// ---------------------------------------------------------------------------
#if !defined(_WIN32)

std::string readTrimmedSysfs(const std::filesystem::path& p) {
    std::ifstream ifs(p);
    if (!ifs.is_open()) {
        return {};
    }
    std::string s;
    std::getline(ifs, s);
    return trimCopy(s);
}

std::vector<UsbDmmDeviceInfo> discoverLinuxUsbtmcDevices() {
    std::vector<UsbDmmDeviceInfo> found;
    std::error_code ec;
    for (int idx = 0; idx < 16; ++idx) {
        const std::string devName = "usbtmc" + std::to_string(idx);
        const std::string devPath = "/dev/" + devName;
        if (!std::filesystem::exists(devPath, ec)) {
            continue;
        }
        UsbDmmDeviceInfo info;
        info.uri = "usbtmc://" + devPath;
        info.backend = "linux-usbtmc";

        // sysfs symlink layout: /sys/class/usbmisc/usbtmcN/device -> USB interface dir,
        // whose parent is the USB device dir containing idVendor / idProduct / product.
        std::filesystem::path sysIface = std::filesystem::path("/sys/class/usbmisc") / devName / "device";
        std::filesystem::path usbDev = std::filesystem::weakly_canonical(sysIface / "..", ec);
        std::string vid = readTrimmedSysfs(usbDev / "idVendor");
        std::string pid = readTrimmedSysfs(usbDev / "idProduct");
        std::string mfg = readTrimmedSysfs(usbDev / "manufacturer");
        std::string prod = readTrimmedSysfs(usbDev / "product");
        if (vid.empty()) {
            vid = readTrimmedSysfs(sysIface / "idVendor");
            pid = readTrimmedSysfs(sysIface / "idProduct");
            mfg = readTrimmedSysfs(sysIface / "manufacturer");
            prod = readTrimmedSysfs(sysIface / "product");
        }
        std::string desc = devPath;
        if (!mfg.empty() || !prod.empty()) {
            desc += " [" + trimCopy(mfg + " " + prod) + "]";
        }
        if (!vid.empty() && !pid.empty()) {
            desc += " (" + vid + ":" + pid + ")";
        }
        info.description = desc;
        info.looksLikeHantek = containsCaseInsensitive(desc, "hantek") ||
                               containsCaseInsensitive(desc, "hdm30") ||
                               (toLowerCopy(vid) == "049f" && toLowerCopy(pid) == "605e") ||
                               toLowerCopy(vid) == "2474";
        found.push_back(std::move(info));
    }
    std::stable_sort(found.begin(), found.end(),
                     [](const UsbDmmDeviceInfo& a, const UsbDmmDeviceInfo& b) {
                         return a.looksLikeHantek && !b.looksLikeHantek;
                     });
    return found;
}

class LinuxUsbtmcDmmClient final : public ScpiDmmClientBase {
public:
    LinuxUsbtmcDmmClient(std::string targetSpec, DmmClientConfig cfg)
        : ScpiDmmClientBase(cfg.writeSettleMs)
        , m_targetSpec(std::move(targetSpec))
        , m_timeoutMs(std::max(200, cfg.timeoutMs)) {}

    ~LinuxUsbtmcDmmClient() override { close(); }

    DmmTransportKind transportKind() const override { return DmmTransportKind::Usbtmc; }

    std::string uri() const override {
        return m_resolvedPath.empty() ? ("usbtmc://" + m_targetSpec)
                                      : ("usbtmc://" + m_resolvedPath);
    }

    bool connect(std::string* errorOut = nullptr) override {
        close();
        std::string pathToOpen = m_targetSpec;
        if (pathToOpen.empty() || pathToOpen == "auto") {
            const auto devs = discoverLinuxUsbtmcDevices();
            if (devs.empty()) {
                setErr(errorOut,
                       "No /dev/usbtmc* device found. Connect HDM3065 USB Device port "
                       "or use --dmm scpi://<ip>:5025.");
                return false;
            }
            pathToOpen = devs.front().uri.substr(9); // strip "usbtmc://"
        } else if (pathToOpen.find(':') != std::string::npos && pathToOpen[0] != '/') {
            // vid:pid match
            const auto devs = discoverLinuxUsbtmcDevices();
            const std::string want = toLowerCopy(pathToOpen);
            bool matched = false;
            for (const auto& d : devs) {
                if (toLowerCopy(d.description).find(want) != std::string::npos) {
                    pathToOpen = d.uri.substr(9);
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                setErr(errorOut, "No Linux /dev/usbtmc* device matching USB ID " + pathToOpen);
                return false;
            }
        }

        const int fd = ::open(pathToOpen.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            std::string msg = "Failed to open USBTMC device " + pathToOpen + ": " +
                              std::strerror(errno);
            if (errno == EACCES || errno == EPERM) {
                msg += " (hint: add a udev rule granting GROUP=\"plugdev\" / MODE=\"0666\" "
                       "for /dev/usbtmc* and re-plug USB)";
            }
            setErr(errorOut, msg);
            return false;
        }
        m_fd = fd;
        m_resolvedPath = pathToOpen;
        return true;
    }

    void close() override {
        clearCachedIdn();
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }

    bool isConnected() const override { return m_fd >= 0; }

protected:
    bool writeLine(const std::string& line, std::string* errorOut) override {
        if (m_fd < 0) {
            setErr(errorOut, "Linux USBTMC device not connected");
            return false;
        }
        const std::string msg = line + "\n";
        size_t sent = 0;
        while (sent < msg.size()) {
            const ssize_t n = ::write(m_fd, msg.data() + sent, msg.size() - sent);
            if (n < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("USBTMC write failed: ") + std::strerror(errno));
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    bool queryLine(const std::string& line, std::string& replyOut, std::string* errorOut) override {
#if !defined(_WIN32)
        if (m_fd >= 0) {
            char drain[256];
            struct pollfd dpfd{m_fd, POLLIN, 0};
            while (::poll(&dpfd, 1, 0) > 0 && (dpfd.revents & POLLIN)) {
                if (::read(m_fd, drain, sizeof(drain)) <= 0) break;
            }
        }
#endif
        if (!writeLine(line, errorOut)) {
            return false;
        }
        std::string buf;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_timeoutMs);
        char chunk[4096];
        while (buf.find('\n') == std::string::npos) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                setErr(errorOut, "USBTMC read timeout waiting for " + line);
                return false;
            }
            const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            struct pollfd pfd{};
            pfd.fd = m_fd;
            pfd.events = POLLIN;
            const int prc = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(1, remMs)));
            if (prc == 0) {
                setErr(errorOut, "USBTMC poll timeout waiting for " + line);
                return false;
            }
            if (prc < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("USBTMC poll failed: ") + std::strerror(errno));
                return false;
            }
            // Kernel usbtmc returns one complete USBTMC response transfer per unbuffered read().
            const ssize_t n = ::read(m_fd, chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR) continue;
                setErr(errorOut, std::string("USBTMC read failed: ") + std::strerror(errno));
                return false;
            }
            if (n == 0) {
                break;
            }
            buf.append(chunk, static_cast<size_t>(n));
            if (buf.size() > 65536) {
                break;
            }
        }
        const size_t nl = buf.find('\n');
        replyOut = trimCopy(nl == std::string::npos ? buf : buf.substr(0, nl));
        if (replyOut.empty()) {
            setErr(errorOut, "Empty USBTMC reply for " + line);
            return false;
        }
        return true;
    }

private:
    std::string m_targetSpec;
    std::string m_resolvedPath;
    int m_timeoutMs = 5000;
    int m_fd = -1;
};

#else // _WIN32

// Runtime IVI-VISA loader (`LoadLibraryA("visa64.dll")`): zero static DLL import
// and zero external VISA SDK headers required. Works automatically when official
// Keysight IO Libraries / NI-VISA / Hantek USBTMC driver is installed.
struct VisaApi {
    using ViStatus = int32_t;
    using ViUInt32 = uint32_t;
    using ViSession = uint32_t;
    using ViFindList = uint32_t;

    using FnOpenDefaultRM = ViStatus(WINAPI*)(ViSession*);
    using FnFindRsrc = ViStatus(WINAPI*)(ViSession, const char*, ViFindList*, ViUInt32*, char*);
    using FnFindNext = ViStatus(WINAPI*)(ViFindList, char*);
    using FnOpen = ViStatus(WINAPI*)(ViSession, const char*, ViUInt32, ViUInt32, ViSession*);
    using FnSetAttribute = ViStatus(WINAPI*)(ViSession, ViUInt32, uint64_t);
    using FnWrite = ViStatus(WINAPI*)(ViSession, const uint8_t*, ViUInt32, ViUInt32*);
    using FnRead = ViStatus(WINAPI*)(ViSession, uint8_t*, ViUInt32, ViUInt32*);
    using FnClose = ViStatus(WINAPI*)(ViUInt32);

    HMODULE dll = nullptr;
    FnOpenDefaultRM viOpenDefaultRM = nullptr;
    FnFindRsrc viFindRsrc = nullptr;
    FnFindNext viFindNext = nullptr;
    FnOpen viOpen = nullptr;
    FnSetAttribute viSetAttribute = nullptr;
    FnWrite viWrite = nullptr;
    FnRead viRead = nullptr;
    FnClose viClose = nullptr;

    static constexpr ViUInt32 VI_ATTR_TMO_VALUE = 0x3FFF001AU;

    template <typename Fn>
    static Fn loadSym(HMODULE mod, const char* name) {
        return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
    }

    bool load() {
        if (dll) return true;
        dll = LoadLibraryA("visa64.dll");
        if (!dll) return false;
        viOpenDefaultRM = loadSym<FnOpenDefaultRM>(dll, "viOpenDefaultRM");
        viFindRsrc = loadSym<FnFindRsrc>(dll, "viFindRsrc");
        viFindNext = loadSym<FnFindNext>(dll, "viFindNext");
        viOpen = loadSym<FnOpen>(dll, "viOpen");
        viSetAttribute = loadSym<FnSetAttribute>(dll, "viSetAttribute");
        viWrite = loadSym<FnWrite>(dll, "viWrite");
        viRead = loadSym<FnRead>(dll, "viRead");
        viClose = loadSym<FnClose>(dll, "viClose");
        if (!viOpenDefaultRM || !viFindRsrc || !viFindNext || !viOpen ||
            !viSetAttribute || !viWrite || !viRead || !viClose) {
            FreeLibrary(dll);
            dll = nullptr;
            return false;
        }
        return true;
    }

    ~VisaApi() {
        if (dll) {
            FreeLibrary(dll);
            dll = nullptr;
        }
    }
};

struct WinUsbMatch {
    std::string devicePath;
    std::string vidPid;
    bool isUsbtmcClass = false;
    bool looksLikeHantek = false;
};

std::string extractVidPidFromPath(const std::string& path) {
    const std::string lower = toLowerCopy(path);
    const size_t vp = lower.find("vid_");
    const size_t pp = lower.find("pid_");
    if (vp != std::string::npos && pp != std::string::npos &&
        vp + 8 <= lower.size() && pp + 8 <= lower.size()) {
        return lower.substr(vp + 4, 4) + ":" + lower.substr(pp + 4, 4);
    }
    return {};
}

std::vector<WinUsbMatch> enumerateWinUsbCandidates(const std::string& vidPidFilter) {
    static const GUID kGuids[] = {
        // GUID_DEVINTERFACE_WINUSB
        {0xDEE824EF, 0x729B, 0x4A0E, {0x9C, 0x14, 0xB7, 0x11, 0x7D, 0x33, 0xA8, 0x17}},
        // Microsoft generic WinUSB interface GUID (used by Zadig)
        {0x88BAE032, 0x5A81, 0x49F0, {0xBC, 0x3D, 0xA4, 0xFF, 0x13, 0x82, 0x16, 0xD6}},
        // GUID_DEVINTERFACE_USB_DEVICE
        {0xA5DCBF10, 0x6530, 0x11D2, {0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED}},
    };

    std::vector<WinUsbMatch> matches;
    std::vector<std::string> seenLower;

    for (const GUID& guid : kGuids) {
        HDEVINFO devInfo = SetupDiGetClassDevsA(
            &guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devInfo == INVALID_HANDLE_VALUE) {
            continue;
        }
        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        for (DWORD idx = 0;
             SetupDiEnumDeviceInterfaces(devInfo, nullptr, &guid, idx, &ifData);
             ++idx) {
            DWORD reqSize = 0;
            SetupDiGetDeviceInterfaceDetailA(devInfo, &ifData, nullptr, 0, &reqSize, nullptr);
            if (reqSize == 0) {
                continue;
            }
            std::vector<uint8_t> detailBuf(reqSize, 0);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_A>(detailBuf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
            if (!SetupDiGetDeviceInterfaceDetailA(devInfo, &ifData, detail, reqSize, nullptr, nullptr)) {
                continue;
            }
            const std::string devPath = detail->DevicePath;
            const std::string pathLower = toLowerCopy(devPath);
            if (std::find(seenLower.begin(), seenLower.end(), pathLower) != seenLower.end()) {
                continue;
            }
            seenLower.push_back(pathLower);

            const std::string vidPid = extractVidPidFromPath(pathLower);
            if (!vidPidFilter.empty() && toLowerCopy(vidPidFilter) != vidPid) {
                continue;
            }

            // Probe interface class / bulk endpoints using WinUSB.
            HANDLE fileHandle = CreateFileA(
                devPath.c_str(),
                GENERIC_WRITE | GENERIC_READ,
                FILE_SHARE_WRITE | FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                nullptr);
            if (fileHandle == INVALID_HANDLE_VALUE) {
                continue;
            }
            WINUSB_INTERFACE_HANDLE winusbHandle = nullptr;
            bool okIface = false;
            bool isUsbtmc = false;
            if (WinUsb_Initialize(fileHandle, &winusbHandle)) {
                USB_INTERFACE_DESCRIPTOR ifDesc{};
                if (WinUsb_QueryInterfaceSettings(winusbHandle, 0, &ifDesc)) {
                    isUsbtmc = (ifDesc.bInterfaceClass == 0xFE && ifDesc.bInterfaceSubClass == 0x03);
                    bool hasIn = false;
                    bool hasOut = false;
                    for (UCHAR p = 0; p < ifDesc.bNumEndpoints; ++p) {
                        WINUSB_PIPE_INFORMATION pipe{};
                        if (WinUsb_QueryPipe(winusbHandle, 0, p, &pipe) &&
                            pipe.PipeType == UsbdPipeTypeBulk) {
                            if (USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) hasIn = true;
                            else hasOut = true;
                        }
                    }
                    okIface = (hasIn && hasOut) && (isUsbtmc || !vidPidFilter.empty());
                }
                WinUsb_Free(winusbHandle);
            }
            CloseHandle(fileHandle);

            if (okIface) {
                WinUsbMatch m;
                m.devicePath = devPath;
                m.vidPid = vidPid;
                m.isUsbtmcClass = isUsbtmc;
                m.looksLikeHantek = (vidPid == "049f:605e") ||
                                    (vidPid.rfind("2474:", 0) == 0);
                matches.push_back(std::move(m));
            }
        }
        SetupDiDestroyDeviceInfoList(devInfo);
    }

    std::stable_sort(matches.begin(), matches.end(),
                     [](const WinUsbMatch& a, const WinUsbMatch& b) {
                         if (a.looksLikeHantek != b.looksLikeHantek) {
                             return a.looksLikeHantek;
                         }
                         return a.isUsbtmcClass && !b.isUsbtmcClass;
                     });
    return matches;
}

class WindowsUsbDmmClient final : public ScpiDmmClientBase {
public:
    WindowsUsbDmmClient(std::string targetSpec, DmmClientConfig cfg)
        : ScpiDmmClientBase(cfg.writeSettleMs)
        , m_targetSpec(std::move(targetSpec))
        , m_timeoutMs(std::max(200, cfg.timeoutMs)) {}

    ~WindowsUsbDmmClient() override { close(); }

    DmmTransportKind transportKind() const override { return DmmTransportKind::Usbtmc; }

    std::string uri() const override {
        return m_activeUri.empty() ? ("usbtmc://" + m_targetSpec) : m_activeUri;
    }

    bool connect(std::string* errorOut = nullptr) override {
        close();

        const bool explicitVisa = containsCaseInsensitive(m_targetSpec, "::INSTR") ||
                                  (toLowerCopy(m_targetSpec).rfind("usb", 0) == 0 &&
                                   m_targetSpec != "auto" &&
                                   m_targetSpec.find(':') != std::string::npos &&
                                   m_targetSpec.find("::") != std::string::npos);

        // 1. Try runtime visa64.dll (official Hantek/Keysight/NI-VISA USBTMC driver).
        std::string visaErr;
        if (m_targetSpec.find('\\') == std::string::npos) {
            if (tryConnectVisa(&visaErr)) {
                return true;
            }
            if (explicitVisa) {
                setErr(errorOut, visaErr);
                return false;
            }
        }

        // 2. Fallback to direct inbox WinUSB (Zadig/WinUSB USBTMC Class 0xFE/0x03).
        std::string winUsbErr;
        if (tryConnectWinUsb(&winUsbErr)) {
            return true;
        }

        std::string combined = "No Windows USBTMC DMM connected.";
        if (!visaErr.empty()) combined += " VISA: " + visaErr + ".";
        if (!winUsbErr.empty()) combined += " WinUSB: " + winUsbErr + ".";
        combined += " Ensure HDM3065 USB Device port is connected and bound to VISA/USBTMC or WinUSB (Zadig), or use LAN scpi://<ip>:5025.";
        setErr(errorOut, combined);
        return false;
    }

    void close() override {
        clearCachedIdn();
        if (m_usingVisa) {
            if (m_visaInstr && m_visa.viClose) {
                m_visa.viClose(m_visaInstr);
            }
            if (m_visaRm && m_visa.viClose) {
                m_visa.viClose(m_visaRm);
            }
            m_visaInstr = 0;
            m_visaRm = 0;
            m_usingVisa = false;
        }
        if (m_winusbHandle) {
            WinUsb_Free(m_winusbHandle);
            m_winusbHandle = nullptr;
        }
        if (m_fileHandle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_fileHandle);
            m_fileHandle = INVALID_HANDLE_VALUE;
        }
        m_activeUri.clear();
    }

    bool isConnected() const override {
        return (m_usingVisa && m_visaInstr != 0) ||
               (m_winusbHandle != nullptr && m_fileHandle != INVALID_HANDLE_VALUE);
    }

protected:
    bool writeLine(const std::string& line, std::string* errorOut) override {
        if (!isConnected()) {
            setErr(errorOut, "Windows USBTMC DMM not connected");
            return false;
        }
        const std::string payload = line + "\n";
        if (m_usingVisa) {
            VisaApi::ViUInt32 written = 0;
            const VisaApi::ViStatus st = m_visa.viWrite(
                m_visaInstr,
                reinterpret_cast<const uint8_t*>(payload.data()),
                static_cast<VisaApi::ViUInt32>(payload.size()),
                &written);
            if (st < 0 || written != payload.size()) {
                setErr(errorOut, "VISA viWrite failed (status=" + std::to_string(st) + ")");
                return false;
            }
            return true;
        }

        const uint8_t tag = nextBTag();
        auto pkt = buildUsbtmcDevDepMsgOut(tag, payload);
        ULONG transferred = 0;
        if (!WinUsb_WritePipe(m_winusbHandle, m_bulkOutPipe, pkt.data(),
                              static_cast<ULONG>(pkt.size()), &transferred, nullptr) ||
            transferred != pkt.size()) {
            setErr(errorOut, "WinUSB USBTMC write failed: " + formatWinError(GetLastError()));
            return false;
        }
        return true;
    }

    bool queryLine(const std::string& line, std::string& replyOut, std::string* errorOut) override {
        if (!writeLine(line, errorOut)) {
            return false;
        }
        if (m_usingVisa) {
            uint8_t buf[4096];
            VisaApi::ViUInt32 retCount = 0;
            const VisaApi::ViStatus st = m_visa.viRead(
                m_visaInstr, buf, sizeof(buf), &retCount);
            if (st < 0) {
                setErr(errorOut, "VISA viRead failed (status=" + std::to_string(st) + ")");
                return false;
            }
            replyOut = trimCopy(std::string(reinterpret_cast<const char*>(buf), retCount));
            return true;
        }

        std::string fullReply;
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint8_t tag = nextBTag();
            auto req = buildUsbtmcReqDevDepMsgIn(tag, 4096, '\n', false);
            ULONG outLen = 0;
            if (!WinUsb_WritePipe(m_winusbHandle, m_bulkOutPipe, req.data(),
                                  static_cast<ULONG>(req.size()), &outLen, nullptr) ||
                outLen != req.size()) {
                setErr(errorOut, "WinUSB USBTMC REQUEST_IN failed: " + formatWinError(GetLastError()));
                return false;
            }
            uint8_t rxBuf[4128];
            ULONG inLen = 0;
            if (!WinUsb_ReadPipe(m_winusbHandle, m_bulkInPipe, rxBuf,
                                 sizeof(rxBuf), &inLen, nullptr)) {
                setErr(errorOut, "WinUSB USBTMC Bulk-IN failed: " + formatWinError(GetLastError()));
                return false;
            }
            std::string chunk;
            bool eom = false;
            if (!parseUsbtmcDevDepMsgIn(rxBuf, static_cast<size_t>(inLen), tag, chunk, eom, errorOut)) {
                return false;
            }
            fullReply += chunk;
            if (eom || fullReply.find('\n') != std::string::npos) {
                break;
            }
        }
        const size_t nl = fullReply.find('\n');
        replyOut = trimCopy(nl == std::string::npos ? fullReply : fullReply.substr(0, nl));
        if (replyOut.empty()) {
            setErr(errorOut, "Empty WinUSB USBTMC reply for " + line);
            return false;
        }
        return true;
    }

private:
    bool tryConnectVisa(std::string* errorOut) {
        if (!m_visa.load()) {
            setErr(errorOut, "visa64.dll not installed");
            return false;
        }
        if (m_visa.viOpenDefaultRM(&m_visaRm) < 0 || m_visaRm == 0) {
            setErr(errorOut, "viOpenDefaultRM failed");
            return false;
        }

        std::string rsrcToOpen;
        if (containsCaseInsensitive(m_targetSpec, "::INSTR")) {
            rsrcToOpen = m_targetSpec;
        } else {
            VisaApi::ViFindList findList = 0;
            VisaApi::ViUInt32 count = 0;
            char desc[512] = {};
            const VisaApi::ViStatus st = m_visa.viFindRsrc(
                m_visaRm, "USB?*::INSTR", &findList, &count, desc);
            if (st < 0 || count == 0) {
                setErr(errorOut, "no USB?*::INSTR VISA resources found");
                close();
                return false;
            }
            std::vector<std::string> rsrcs;
            rsrcs.emplace_back(desc);
            for (VisaApi::ViUInt32 i = 1; i < count; ++i) {
                if (m_visa.viFindNext(findList, desc) >= 0) {
                    rsrcs.emplace_back(desc);
                }
            }
            m_visa.viClose(findList);

            std::string hexFilter = toLowerCopy(m_targetSpec);
            const size_t colon = hexFilter.find(':');
            for (const auto& r : rsrcs) {
                if (m_targetSpec != "auto" && m_targetSpec != "usb" && colon != std::string::npos) {
                    const std::string vid = hexFilter.substr(0, colon);
                    const std::string pid = hexFilter.substr(colon + 1);
                    if (containsCaseInsensitive(r, vid) && containsCaseInsensitive(r, pid)) {
                        rsrcToOpen = r;
                        break;
                    }
                } else if (containsCaseInsensitive(r, "049F") ||
                           containsCaseInsensitive(r, "2474") ||
                           containsCaseInsensitive(r, "Hantek")) {
                    rsrcToOpen = r;
                    break;
                }
            }
            if (rsrcToOpen.empty() && (m_targetSpec == "auto" || m_targetSpec == "usb")) {
                rsrcToOpen = rsrcs.front();
            }
        }

        if (rsrcToOpen.empty()) {
            setErr(errorOut, "no matching VISA USB resource");
            close();
            return false;
        }
        if (m_visa.viOpen(m_visaRm, rsrcToOpen.c_str(), 0,
                          static_cast<VisaApi::ViUInt32>(m_timeoutMs), &m_visaInstr) < 0 ||
            m_visaInstr == 0) {
            setErr(errorOut, "viOpen failed for " + rsrcToOpen);
            close();
            return false;
        }
        m_visa.viSetAttribute(m_visaInstr, VisaApi::VI_ATTR_TMO_VALUE,
                              static_cast<uint64_t>(m_timeoutMs));
        m_usingVisa = true;
        m_activeUri = "usbtmc://" + rsrcToOpen;
        return true;
    }

    bool tryConnectWinUsb(std::string* errorOut) {
        std::string devPath;
        if (m_targetSpec.rfind("\\\\?\\", 0) == 0) {
            devPath = m_targetSpec;
        } else {
            const std::string filter =
                (m_targetSpec != "auto" && m_targetSpec != "usb" &&
                 m_targetSpec.find(':') != std::string::npos)
                    ? m_targetSpec
                    : std::string();
            const auto matches = enumerateWinUsbCandidates(filter);
            if (matches.empty()) {
                setErr(errorOut, filter.empty()
                                     ? "no WinUSB USBTMC interface found"
                                     : ("no WinUSB interface matching " + filter));
                return false;
            }
            devPath = matches.front().devicePath;
        }

        HANDLE fh = CreateFileA(
            devPath.c_str(),
            GENERIC_WRITE | GENERIC_READ,
            FILE_SHARE_WRITE | FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (fh == INVALID_HANDLE_VALUE) {
            setErr(errorOut, "CreateFile WinUSB failed: " + formatWinError(GetLastError()));
            return false;
        }

        WINUSB_INTERFACE_HANDLE wu = nullptr;
        if (!WinUsb_Initialize(fh, &wu)) {
            setErr(errorOut, "WinUsb_Initialize failed: " + formatWinError(GetLastError()));
            CloseHandle(fh);
            return false;
        }

        USB_INTERFACE_DESCRIPTOR ifDesc{};
        if (!WinUsb_QueryInterfaceSettings(wu, 0, &ifDesc)) {
            setErr(errorOut, "WinUsb_QueryInterfaceSettings failed: " + formatWinError(GetLastError()));
            WinUsb_Free(wu);
            CloseHandle(fh);
            return false;
        }

        UCHAR inPipe = 0;
        UCHAR outPipe = 0;
        bool hasIn = false;
        bool hasOut = false;
        for (UCHAR i = 0; i < ifDesc.bNumEndpoints; ++i) {
            WINUSB_PIPE_INFORMATION pipe{};
            if (WinUsb_QueryPipe(wu, 0, i, &pipe) && pipe.PipeType == UsbdPipeTypeBulk) {
                if (USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) {
                    inPipe = pipe.PipeId;
                    hasIn = true;
                } else {
                    outPipe = pipe.PipeId;
                    hasOut = true;
                }
            }
        }
        if (!hasIn || !hasOut) {
            setErr(errorOut, "WinUSB device missing Bulk IN/OUT pipes");
            WinUsb_Free(wu);
            CloseHandle(fh);
            return false;
        }

        ULONG tmo = static_cast<ULONG>(m_timeoutMs);
        WinUsb_SetPipePolicy(wu, inPipe, PIPE_TRANSFER_TIMEOUT, sizeof(tmo), &tmo);
        WinUsb_SetPipePolicy(wu, outPipe, PIPE_TRANSFER_TIMEOUT, sizeof(tmo), &tmo);
        WinUsb_FlushPipe(wu, inPipe);

        m_fileHandle = fh;
        m_winusbHandle = wu;
        m_bulkInPipe = inPipe;
        m_bulkOutPipe = outPipe;
        const std::string vp = extractVidPidFromPath(devPath);
        m_activeUri = vp.empty() ? ("usbtmc://" + devPath) : ("usbtmc://" + vp);
        return true;
    }

    uint8_t nextBTag() noexcept {
        m_bTag = static_cast<uint8_t>((m_bTag % 127) + 1);
        return m_bTag;
    }

    std::string m_targetSpec;
    std::string m_activeUri;
    int m_timeoutMs = 5000;

    VisaApi m_visa;
    bool m_usingVisa = false;
    VisaApi::ViSession m_visaRm = 0;
    VisaApi::ViSession m_visaInstr = 0;

    HANDLE m_fileHandle = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE m_winusbHandle = nullptr;
    UCHAR m_bulkInPipe = 0;
    UCHAR m_bulkOutPipe = 0;
    uint8_t m_bTag = 0;
};

#endif

// ---------------------------------------------------------------------------
// Manual operator entry DMM backend
// ---------------------------------------------------------------------------
class ManualDmmClient final : public IDmmClient {
public:
    explicit ManualDmmClient(ManualDmmReadFn readFn)
        : m_readFn(std::move(readFn)) {}

    DmmTransportKind transportKind() const override { return DmmTransportKind::Manual; }
    std::string uri() const override { return "manual"; }

    bool connect(std::string* errorOut = nullptr) override {
        if (!m_readFn) {
            setErr(errorOut, "ManualDmmClient requires a valid operator read callback");
            return false;
        }
        m_connected = true;
        return true;
    }

    void close() override { m_connected = false; }
    bool isConnected() const override { return m_connected; }

    bool queryIdn(std::string& idnOut, std::string* errorOut = nullptr) override {
        (void)errorOut;
        idnOut = "Manual Operator Entry";
        return true;
    }

    bool configureDcVolts(double rangeV, double nplc, std::string* errorOut = nullptr) override {
        (void)rangeV;
        (void)nplc;
        (void)errorOut;
        return true;
    }

    bool readDcVolts(double& voltsOut, std::string* errorOut = nullptr) override {
        if (!m_connected) {
            setErr(errorOut, "Manual DMM not connected");
            return false;
        }
        if (!m_readFn) {
            setErr(errorOut, "Manual DMM read callback is unset");
            return false;
        }
        return m_readFn(voltsOut, errorOut);
    }

private:
    ManualDmmReadFn m_readFn;
    bool m_connected = false;
};

} // namespace

// ---------------------------------------------------------------------------
// ScpiDmmClientBase
// ---------------------------------------------------------------------------
ScpiDmmClientBase::ScpiDmmClientBase(int writeSettleMs)
    : m_writeSettleMs(std::max(0, writeSettleMs)) {}

bool ScpiDmmClientBase::checkScpiErr(const char* context, std::string* errorOut) {
    std::string errReply;
    if (!queryLine("SYST:ERR?", errReply, errorOut)) {
        return false;
    }
    if (!isScpiNoError(errReply)) {
        setErr(errorOut, std::string("DMM SCPI error after ") + context + ": " + errReply);
        return false;
    }
    return true;
}

bool ScpiDmmClientBase::queryIdn(std::string& idnOut, std::string* errorOut) {
    if (!m_cachedIdn.empty()) {
        idnOut = m_cachedIdn;
        return true;
    }
    std::string reply;
    if (!queryLine("*IDN?", reply, errorOut)) {
        return false;
    }
    m_cachedIdn = trimCopy(reply);
    idnOut = m_cachedIdn;
    return true;
}

bool ScpiDmmClientBase::configureDcVolts(double rangeV, double nplc, std::string* errorOut) {
    if (!std::isfinite(rangeV) || rangeV <= 0.0 || !std::isfinite(nplc) || nplc <= 0.0) {
        setErr(errorOut, "Invalid DCV configuration range or NPLC");
        return false;
    }
    auto sleepSettle = [&]() {
        if (m_writeSettleMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_writeSettleMs));
        }
    };

    if (!writeLine("*CLS", errorOut)) return false;
    sleepSettle();

    const std::string confCmd = "CONF:VOLT:DC " + formatCompactDouble(rangeV);
    if (!writeLine(confCmd, errorOut)) return false;
    sleepSettle();
    if (!checkScpiErr(confCmd.c_str(), errorOut)) return false;

    const std::string nplcCmd = "VOLT:DC:NPLC " + formatCompactDouble(nplc);
    if (!writeLine(nplcCmd, errorOut)) return false;
    sleepSettle();
    if (!checkScpiErr(nplcCmd.c_str(), errorOut)) return false;

    // HDM3065_2000V_50A firmware quirk: CONF? reports +1.000000E+03 even when
    // genuinely set to 2000 V. Always verify SENS:VOLT:DC:RANG? instead.
    std::string rangeReply;
    if (!queryLine("SENS:VOLT:DC:RANG?", rangeReply, errorOut)) {
        return false;
    }
    double actualRange = 0.0;
    if (!parseDoubleStrict(rangeReply, actualRange)) {
        setErr(errorOut, "Unparseable SENS:VOLT:DC:RANG? response: " + rangeReply);
        return false;
    }
    if (actualRange < rangeV * 0.99) {
        setErr(errorOut, "DMM failed to enter " + formatCompactDouble(rangeV) +
                             " V range (SENS:VOLT:DC:RANG? returned " + rangeReply + ")");
        return false;
    }
    return true;
}

bool ScpiDmmClientBase::readDcVolts(double& voltsOut, std::string* errorOut) {
    std::string reply;
    if (!queryLine("READ?", reply, errorOut)) {
        return false;
    }
    double val = 0.0;
    if (!parseDoubleStrict(reply, val)) {
        setErr(errorOut, "Unparseable DMM READ? response: " + reply);
        return false;
    }
    if (std::abs(val) > 1e8) {
        setErr(errorOut, "DMM overload / out-of-range reading: " + reply);
        return false;
    }
    voltsOut = val;
    return true;
}

// ---------------------------------------------------------------------------
// IVI-6.2 USBTMC packet framing helpers
// ---------------------------------------------------------------------------
std::vector<uint8_t> buildUsbtmcDevDepMsgOut(uint8_t bTag, const std::string& payload) {
    const uint32_t transferSize = static_cast<uint32_t>(payload.size());
    const size_t unpadded = 12 + payload.size();
    const size_t padded = (unpadded + 3u) & ~size_t{3};
    std::vector<uint8_t> pkt(padded, 0x00);

    pkt[0] = 0x01; // DEV_DEP_MSG_OUT
    pkt[1] = bTag;
    pkt[2] = static_cast<uint8_t>(~bTag);
    pkt[3] = 0x00;
    pkt[4] = static_cast<uint8_t>(transferSize & 0xFFu);
    pkt[5] = static_cast<uint8_t>((transferSize >> 8) & 0xFFu);
    pkt[6] = static_cast<uint8_t>((transferSize >> 16) & 0xFFu);
    pkt[7] = static_cast<uint8_t>((transferSize >> 24) & 0xFFu);
    pkt[8] = 0x01; // EOM
    std::memcpy(pkt.data() + 12, payload.data(), payload.size());
    return pkt;
}

std::vector<uint8_t> buildUsbtmcReqDevDepMsgIn(uint8_t bTag,
                                                uint32_t maxTransferSize,
                                                char termChar,
                                                bool useTermChar) {
    std::vector<uint8_t> pkt(12, 0x00);
    pkt[0] = 0x02; // REQUEST_DEV_DEP_MSG_IN
    pkt[1] = bTag;
    pkt[2] = static_cast<uint8_t>(~bTag);
    pkt[3] = 0x00;
    pkt[4] = static_cast<uint8_t>(maxTransferSize & 0xFFu);
    pkt[5] = static_cast<uint8_t>((maxTransferSize >> 8) & 0xFFu);
    pkt[6] = static_cast<uint8_t>((maxTransferSize >> 16) & 0xFFu);
    pkt[7] = static_cast<uint8_t>((maxTransferSize >> 24) & 0xFFu);
    pkt[8] = useTermChar ? 0x02 : 0x00;
    pkt[9] = useTermChar ? static_cast<uint8_t>(termChar) : 0x00;
    return pkt;
}

bool parseUsbtmcDevDepMsgIn(const uint8_t* data,
                            size_t len,
                            uint8_t expectedBTag,
                            std::string& chunkOut,
                            bool& eomOut,
                            std::string* errorOut) {
    chunkOut.clear();
    eomOut = false;
    if (!data || len < 12) {
        setErr(errorOut, "Truncated USBTMC DEV_DEP_MSG_IN header (< 12 bytes)");
        return false;
    }
    if (data[0] != 0x02) {
        setErr(errorOut, "Unexpected USBTMC MsgID in Bulk-IN packet: " + std::to_string(data[0]));
        return false;
    }
    if (data[1] != expectedBTag || data[2] != static_cast<uint8_t>(~expectedBTag)) {
        setErr(errorOut, "USBTMC bTag/bTagInverse mismatch in Bulk-IN packet");
        return false;
    }
    const uint32_t transferSize =
        static_cast<uint32_t>(data[4]) |
        (static_cast<uint32_t>(data[5]) << 8) |
        (static_cast<uint32_t>(data[6]) << 16) |
        (static_cast<uint32_t>(data[7]) << 24);
    if (static_cast<uint64_t>(transferSize) > static_cast<uint64_t>(len - 12)) {
        setErr(errorOut, "USBTMC DEV_DEP_MSG_IN TransferSize exceeds received byte count");
        return false;
    }
    eomOut = (data[8] & 0x01u) != 0;
    chunkOut.assign(reinterpret_cast<const char*>(data + 12), transferSize);
    return true;
}

// ---------------------------------------------------------------------------
// Factory & USB discovery
// ---------------------------------------------------------------------------
std::unique_ptr<IDmmClient> createDmmClient(const std::string& uriSpec,
                                            const DmmClientConfig& cfg,
                                            ManualDmmReadFn manualReadFn,
                                            std::string* errorOut) {
    const std::string trimmed = trimCopy(uriSpec);
    const std::string lower = toLowerCopy(trimmed);
    if (trimmed.empty() || lower == "manual") {
        return std::make_unique<ManualDmmClient>(std::move(manualReadFn));
    }

    if (lower == "usb" || lower == "usbtmc") {
#if defined(_WIN32)
        return std::make_unique<WindowsUsbDmmClient>("auto", cfg);
#else
        return std::make_unique<LinuxUsbtmcDmmClient>("auto", cfg);
#endif
    }

    const size_t schemePos = trimmed.find("://");
    if (schemePos == std::string::npos) {
        setErr(errorOut, "Unsupported --dmm spec '" + trimmed +
                             "'. Expected scpi://<ip>[:5025], usb, usbtmc://..., serial://..., or manual.");
        return nullptr;
    }

    const std::string scheme = toLowerCopy(trimmed.substr(0, schemePos));
    const std::string rest = trimmed.substr(schemePos + 3);

    if (scheme == "scpi" || scheme == "tcp") {
        if (rest.empty()) {
            setErr(errorOut, "Missing host in SCPI TCP URI: " + trimmed);
            return nullptr;
        }
        std::string host = rest;
        uint16_t port = 5025;
        const size_t slashPos = host.find('/');
        if (slashPos != std::string::npos) {
            host = host.substr(0, slashPos);
        }
        if (!host.empty() && host.front() == '[') {
            const size_t rb = host.find(']');
            if (rb == std::string::npos) {
                setErr(errorOut, "Malformed IPv6 host in URI: " + trimmed);
                return nullptr;
            }
            std::string portPart = host.substr(rb + 1);
            host = host.substr(1, rb - 1);
            if (!portPart.empty()) {
                if (portPart[0] != ':') {
                    setErr(errorOut, "Malformed port in URI: " + trimmed);
                    return nullptr;
                }
                const long p = std::strtol(portPart.c_str() + 1, nullptr, 10);
                if (p <= 0 || p > 65535) {
                    setErr(errorOut, "Invalid TCP port in URI: " + trimmed);
                    return nullptr;
                }
                port = static_cast<uint16_t>(p);
            }
        } else {
            const size_t colonPos = host.rfind(':');
            if (colonPos != std::string::npos) {
                const std::string portStr = host.substr(colonPos + 1);
                host = host.substr(0, colonPos);
                const long p = std::strtol(portStr.c_str(), nullptr, 10);
                if (p <= 0 || p > 65535) {
                    setErr(errorOut, "Invalid TCP port in URI: " + trimmed);
                    return nullptr;
                }
                port = static_cast<uint16_t>(p);
            }
        }
        if (host.empty()) {
            setErr(errorOut, "Missing host in SCPI TCP URI: " + trimmed);
            return nullptr;
        }
        return std::make_unique<ScpiTcpDmmClient>(host, port, cfg);
    }

    if (scheme == "usbtmc") {
        const std::string spec = rest.empty() ? "auto" : rest;
#if defined(_WIN32)
        return std::make_unique<WindowsUsbDmmClient>(spec, cfg);
#else
        return std::make_unique<LinuxUsbtmcDmmClient>(spec, cfg);
#endif
    }

    if (scheme == "serial") {
        std::string portPath = rest;
        int baud = cfg.defaultSerialBaud;
        const size_t qPos = rest.find('?');
        if (qPos != std::string::npos) {
            portPath = rest.substr(0, qPos);
            const std::string query = rest.substr(qPos + 1);
            const size_t bPos = toLowerCopy(query).find("baud=");
            if (bPos != std::string::npos) {
                const long b = std::strtol(query.c_str() + bPos + 5, nullptr, 10);
                if (b <= 0) {
                    setErr(errorOut, "Invalid baud query parameter in URI: " + trimmed);
                    return nullptr;
                }
                baud = static_cast<int>(b);
            }
        }
        if (portPath.empty()) {
            setErr(errorOut, "Missing serial port path in URI: " + trimmed);
            return nullptr;
        }
        return std::make_unique<ScpiSerialDmmClient>(portPath, baud, cfg);
    }

    setErr(errorOut, "Unsupported --dmm scheme '" + scheme + "' in " + trimmed);
    return nullptr;
}

std::vector<UsbDmmDeviceInfo> discoverUsbDmmDevices(int timeoutMs) {
    (void)timeoutMs;
#if !defined(_WIN32)
    return discoverLinuxUsbtmcDevices();
#else
    std::vector<UsbDmmDeviceInfo> found;
    VisaApi visa;
    if (visa.load()) {
        VisaApi::ViSession rm = 0;
        if (visa.viOpenDefaultRM(&rm) >= 0 && rm != 0) {
            VisaApi::ViFindList fl = 0;
            VisaApi::ViUInt32 cnt = 0;
            char desc[512] = {};
            if (visa.viFindRsrc(rm, "USB?*::INSTR", &fl, &cnt, desc) >= 0 && cnt > 0) {
                auto appendVisa = [&](const char* r) {
                    UsbDmmDeviceInfo info;
                    info.uri = std::string("usbtmc://") + r;
                    info.backend = "win-visa";
                    info.description = r;
                    info.looksLikeHantek = containsCaseInsensitive(info.description, "049F") ||
                                           containsCaseInsensitive(info.description, "2474") ||
                                           containsCaseInsensitive(info.description, "Hantek");
                    found.push_back(std::move(info));
                };
                appendVisa(desc);
                for (VisaApi::ViUInt32 i = 1; i < cnt; ++i) {
                    if (visa.viFindNext(fl, desc) >= 0) {
                        appendVisa(desc);
                    }
                }
                visa.viClose(fl);
            }
            visa.viClose(rm);
        }
    }
    const auto winusbList = enumerateWinUsbCandidates({});
    for (const auto& m : winusbList) {
        UsbDmmDeviceInfo info;
        info.uri = m.vidPid.empty() ? ("usbtmc://" + m.devicePath) : ("usbtmc://" + m.vidPid);
        info.backend = "win-winusb";
        info.description = m.vidPid.empty() ? m.devicePath : ("WinUSB " + m.vidPid);
        info.looksLikeHantek = m.looksLikeHantek;
        found.push_back(std::move(info));
    }
    std::stable_sort(found.begin(), found.end(),
                     [](const UsbDmmDeviceInfo& a, const UsbDmmDeviceInfo& b) {
                         return a.looksLikeHantek && !b.looksLikeHantek;
                     });
    return found;
#endif
}

const char* dmmTransportKindName(DmmTransportKind kind) noexcept {
    switch (kind) {
        case DmmTransportKind::TcpScpi:    return "SCPI TCP";
        case DmmTransportKind::Usbtmc:     return "USB (USBTMC)";
        case DmmTransportKind::SerialScpi: return "Serial SCPI";
        case DmmTransportKind::Manual:     return "Manual Entry";
    }
    return "Unknown";
}

} // namespace psb::cal
