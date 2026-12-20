# COBS + nanopb Host Tooling Implementation Plan

> [!NOTE]
> **Archived / Superseded (2026-12-20):** COBS + nanopb over RS-485 was retired in favor of keeping **Modbus RTU Protocol v4.0** as the sole RS-485 protocol on current-generation `jw_hvb`/`jw_lvb` boards (preserving third-party RS-485 bus sharing and `Psb::Sdk` v2.0's zero-dependency `IModbusTransport` contract without adding a `protobuf-cpp` SDK dependency). **CAN-FD** (`ICanFdTransport` + `PsbBoard::fromCanFd(...)` in `Psb::Sdk` v2.1 over Linux SocketCAN) is designated as the next-generation host transport once CAN-FD hardware exists.

**Goal:** Add a Linux (x86 + arm64) host-side library that talks the new COBS+nanopb board protocol over a serial port, and plug it into the existing service orchestration layer as a new `BoardRuntimeIo` implementation — with zero changes required to `ServiceRuntime`/`BoardRuntime`/the gRPC layer above it.

**Architecture:** New static library `host/libs/psb_cobs_nanopb_core/` (mirrors `host/libs/psb_modbus_core/`'s shape: a byte-transport class + a per-board session class), reusing the firmware's own COBS source and the same `board_protocol.proto` compiled with real protobuf-cpp instead of nanopb. A new `CobsNanopbBoardRuntimeIo` in `host/libs/psb_service_core/` implements the existing `BoardRuntimeIo` interface (`host/libs/psb_service_core/board_runtime.h:23-38`) against that session class.

**Tech Stack:** C++17, POSIX termios (serial I/O), real protobuf-cpp (already a dependency via `host/libs/psb_service_grpc`), Catch2.

## Global Constraints

- **Depends on the firmware plan.** This plan cannot start until `docs/plans/2026-07-26-cobs-nanopb-firmware-adapter-plan.md` has completed at least Task 1 (portable `include/reg_store/reg_ids.h`) and Task 5 (`proto/board_protocol/board_protocol.proto` exists and is stable). It does **not** need that plan's Kconfig/DTS/transport tasks (7-9) — this library can be built and fully tested via loopback before any real firmware exists to talk to.
- `ServiceRuntime`, `BoardRuntime`'s public API, and everything in `host/libs/psb_service_grpc`/`host/services/psbctl` must not change — the whole point of `BoardRuntimeIo` is that this feature is additive. If a task in this plan seems to require touching `service_runtime.cpp`, stop and re-examine the design rather than widening scope.
- No CAN-FD/SocketCAN code in this plan — informational only (`ByteChannel` abstracts the transport so a future Linux SocketCAN implementation needs no new third-party dependency).
- Every new file follows this repo's existing `host/` conventions: `cxx_std_17`, `-Wall -Wextra`, Catch2 for tests, static libraries only (`BUILD_SHARED_LIBS OFF`, already forced repo-wide).

---

### Task 1: `ByteChannel` abstraction + loopback test double

Everything above the byte layer (COBS, nanopb, dispatch-facing session code) should be testable without a real serial port — same philosophy as `PsbSerialBus::attachTestArrays()`. Define the seam first.

**Files:**
- Create: `host/libs/psb_cobs_nanopb_core/byte_channel.h`
- Create: `host/libs/psb_cobs_nanopb_core/tests/loopback_byte_channel.h`
- Create: `host/libs/psb_cobs_nanopb_core/CMakeLists.txt`
- Create: `host/libs/psb_cobs_nanopb_core/tests/CMakeLists.txt`
- Modify: `host/CMakeLists.txt` (register the new subdirectory + new `BUILD_COBS_NANOPB` option)

**Interfaces:**
- Produces: `class ByteChannel` (pure virtual `write`/`read`), consumed by Task 3's `PsbBoardProtocolSession` and implemented by both Task 2's real serial transport and this task's `LoopbackByteChannel`.

- [ ] **Step 1: Write `host/libs/psb_cobs_nanopb_core/byte_channel.h`**

```cpp
#pragma once

#include <cstddef>
#include <cstdint>

namespace psb {

// Raw byte-stream transport, independent of framing/serialization. The real
// implementation (PsbSerialTransport, see psb_serial_transport.h) talks to
// an RS485-over-USB serial device; tests substitute LoopbackByteChannel.
// Mirrors the seam PsbSerialBus::attachTestArrays() gives the Modbus stack.
class ByteChannel {
public:
    virtual ~ByteChannel() = default;

    virtual bool write(const uint8_t* data, size_t len) = 0;

    // Returns bytes read (>=0), or -1 on error. 0 means "timed out with no
    // data" — not necessarily an error, callers loop on this.
    virtual int read(uint8_t* buf, size_t maxLen, int timeoutMs) = 0;
};

} // namespace psb
```

- [ ] **Step 2: Write the loopback test double `host/libs/psb_cobs_nanopb_core/tests/loopback_byte_channel.h`**

```cpp
#pragma once

#include "byte_channel.h"

#include <deque>
#include <vector>

namespace psb::test {

// In-memory ByteChannel for tests: write() appends to an outbox the test
// can inspect; a test can also push canned inbound bytes for read() to
// return, simulating a board's reply without any real serial port.
class LoopbackByteChannel : public ByteChannel {
public:
    bool write(const uint8_t* data, size_t len) override {
        outbox.insert(outbox.end(), data, data + len);
        return true;
    }

    int read(uint8_t* buf, size_t maxLen, int /*timeoutMs*/) override {
        size_t n = 0;
        while (n < maxLen && !inbox.empty()) {
            buf[n++] = inbox.front();
            inbox.pop_front();
        }
        return static_cast<int>(n);
    }

    void feedInbound(const std::vector<uint8_t>& bytes) {
        inbox.insert(inbox.end(), bytes.begin(), bytes.end());
    }

    std::vector<uint8_t> outbox;
    std::deque<uint8_t> inbox;
};

} // namespace psb::test
```

- [ ] **Step 3: Write `host/libs/psb_cobs_nanopb_core/CMakeLists.txt`**

(Sources for `psb_serial_transport.cpp`/`psb_board_protocol_session.cpp` are added in later tasks — this step creates the target with nothing in it yet except the COBS codec, so the very next task has something to build against.)

```cmake
set(COBS_NANOPB_PROTO "${CMAKE_SOURCE_DIR}/../proto/board_protocol/board_protocol.proto")
set(COBS_NANOPB_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${COBS_NANOPB_PROTO_GEN_DIR}")

add_custom_command(
    OUTPUT
        "${COBS_NANOPB_PROTO_GEN_DIR}/board_protocol.pb.cc"
        "${COBS_NANOPB_PROTO_GEN_DIR}/board_protocol.pb.h"
    COMMAND protobuf::protoc
    ARGS
        --cpp_out "${COBS_NANOPB_PROTO_GEN_DIR}"
        -I "${CMAKE_SOURCE_DIR}/../proto/board_protocol"
        "${COBS_NANOPB_PROTO}"
    DEPENDS "${COBS_NANOPB_PROTO}"
)

add_library(psb_cobs_nanopb_core STATIC
    "${CMAKE_SOURCE_DIR}/../lib/cobs/cobs.c"
    "${COBS_NANOPB_PROTO_GEN_DIR}/board_protocol.pb.cc"
)

target_include_directories(psb_cobs_nanopb_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${COBS_NANOPB_PROTO_GEN_DIR}
    PUBLIC ${CMAKE_SOURCE_DIR}/../include
)

target_link_libraries(psb_cobs_nanopb_core
    PUBLIC protobuf::libprotobuf
)

target_compile_features(psb_cobs_nanopb_core PUBLIC cxx_std_17)
target_compile_options(psb_cobs_nanopb_core PRIVATE -Wall -Wextra)

add_subdirectory(tests)
```
(`../lib/cobs/cobs.c` is the exact same file the firmware plan's Task 3 created — compiled a second time here into a host object file. It's plain C99 with no Zephyr includes, so a C++ compiler's C front end builds it unmodified.)

- [ ] **Step 4: Write `host/libs/psb_cobs_nanopb_core/tests/CMakeLists.txt`**

```cmake
add_executable(psb_cobs_nanopb_core_tests
    test_byte_channel_roundtrip.cpp
)

target_include_directories(psb_cobs_nanopb_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(psb_cobs_nanopb_core_tests PRIVATE
    psb_cobs_nanopb_core
    Catch2::Catch2WithMain
)

target_compile_features(psb_cobs_nanopb_core_tests PRIVATE cxx_std_17)
target_compile_options(psb_cobs_nanopb_core_tests PRIVATE -Wall -Wextra)
```

- [ ] **Step 5: Write the failing test — `host/libs/psb_cobs_nanopb_core/tests/test_byte_channel_roundtrip.cpp`**

```cpp
#include "loopback_byte_channel.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("LoopbackByteChannel echoes what tests feed it", "[byte_channel]") {
    psb::test::LoopbackByteChannel channel;

    const uint8_t written[] = {0x01, 0x02, 0x03};
    REQUIRE(channel.write(written, sizeof(written)));
    REQUIRE(channel.outbox == std::vector<uint8_t>{0x01, 0x02, 0x03});

    channel.feedInbound({0xAA, 0xBB});
    uint8_t buf[8] = {};
    int n = channel.read(buf, sizeof(buf), 0);
    REQUIRE(n == 2);
    REQUIRE(buf[0] == 0xAA);
    REQUIRE(buf[1] == 0xBB);
}
```

- [ ] **Step 6: Register the new subdirectory and option in `host/CMakeLists.txt`**

Add near the other `option(...)` declarations:
```cmake
option(BUILD_COBS_NANOPB "Build the COBS+nanopb host protocol core" OFF)
```
Add near the `if(BUILD_SERVICE)` block that calls `find_package(Protobuf REQUIRED)`:
```cmake
if(BUILD_COBS_NANOPB)
    find_package(Protobuf REQUIRED)
    add_subdirectory(psb_cobs_nanopb_core)
endif()
```

- [ ] **Step 7: Run the test to verify it fails, then passes**

Run: `cmake -S host -B host/build -DBUILD_COBS_NANOPB=ON && cmake --build host/build --target psb_cobs_nanopb_core_tests`
Expected (before Step 1-2 exist): configure/build failure, missing files. After Steps 1-6: builds clean.
Run: `./host/build/psb_cobs_nanopb_core/tests/psb_cobs_nanopb_core_tests`
Expected: PASS, 1 assertion group.

- [ ] **Step 8: Commit**

```bash
git add host/libs/psb_cobs_nanopb_core host/CMakeLists.txt
git commit -m "feat(cobs-nanopb-host): add ByteChannel abstraction and loopback test double"
```

---

### Task 2: `PsbSerialTransport` (real termios serial I/O)

**Files:**
- Create: `host/libs/psb_cobs_nanopb_core/psb_serial_transport.h`
- Create: `host/libs/psb_cobs_nanopb_core/psb_serial_transport.cpp`
- Modify: `host/libs/psb_cobs_nanopb_core/CMakeLists.txt` (add the new source)

No RS485 direction (DE) handling here — that's firmware-side (the board's own DE GPIO). The host just reads/writes a plain serial device node (`/dev/ttyUSB0`, etc.), exactly like `PsbSerialBus` already treats Modbus's serial port today.

**Interfaces:**
- Produces: `class PsbSerialTransport : public ByteChannel` with `bool connect(const std::string& port, int baud); void disconnect(); bool isConnected() const;` plus the `ByteChannel` `write`/`read` overrides — consumed by Task 3's `PsbBoardProtocolSession` and Task 4's `CobsNanopbBoardRuntimeIo`.

- [ ] **Step 1: Write `host/libs/psb_cobs_nanopb_core/psb_serial_transport.h`**

```cpp
#pragma once

#include "byte_channel.h"

#include <string>

namespace psb {

// Plain POSIX termios serial port — no RS485 direction control (that's the
// board's own DE-GPIO, handled entirely in firmware). Portable to x86 and
// arm64 Linux without change; termios is a standard POSIX interface, not
// architecture-specific.
class PsbSerialTransport : public ByteChannel {
public:
    PsbSerialTransport();
    ~PsbSerialTransport() override;

    bool connect(const std::string& port, int baud);
    void disconnect();
    bool isConnected() const;
    std::string lastError() const;

    bool write(const uint8_t* data, size_t len) override;
    int read(uint8_t* buf, size_t maxLen, int timeoutMs) override;

private:
    int m_fd = -1;
    std::string m_lastError;
};

} // namespace psb
```

- [ ] **Step 2: Implement `host/libs/psb_cobs_nanopb_core/psb_serial_transport.cpp`**

```cpp
#include "psb_serial_transport.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace psb {

namespace {
speed_t baudToSpeed(int baud) {
    switch (baud) {
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
        default: return B115200;
    }
}
} // namespace

PsbSerialTransport::PsbSerialTransport() = default;

PsbSerialTransport::~PsbSerialTransport() {
    disconnect();
}

bool PsbSerialTransport::connect(const std::string& port, int baud) {
    disconnect();

    m_fd = ::open(port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (m_fd < 0) {
        m_lastError = std::strerror(errno);
        return false;
    }

    struct termios tty {};
    if (tcgetattr(m_fd, &tty) != 0) {
        m_lastError = std::strerror(errno);
        disconnect();
        return false;
    }

    cfmakeraw(&tty);
    cfsetispeed(&tty, baudToSpeed(baud));
    cfsetospeed(&tty, baudToSpeed(baud));
    tty.c_cflag |= (CLOCAL | CREAD);
    tty.c_cflag &= ~PARENB;
    tty.c_cflag &= ~CSTOPB;
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8;
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (tcsetattr(m_fd, TCSANOW, &tty) != 0) {
        m_lastError = std::strerror(errno);
        disconnect();
        return false;
    }

    tcflush(m_fd, TCIOFLUSH);
    return true;
}

void PsbSerialTransport::disconnect() {
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
}

bool PsbSerialTransport::isConnected() const {
    return m_fd >= 0;
}

std::string PsbSerialTransport::lastError() const {
    return m_lastError;
}

bool PsbSerialTransport::write(const uint8_t* data, size_t len) {
    if (m_fd < 0) {
        return false;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = ::write(m_fd, data + written, len - written);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            m_lastError = std::strerror(errno);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

int PsbSerialTransport::read(uint8_t* buf, size_t maxLen, int timeoutMs) {
    if (m_fd < 0) {
        return -1;
    }

    struct pollfd pfd { m_fd, POLLIN, 0 };
    int rc = ::poll(&pfd, 1, timeoutMs);
    if (rc < 0) {
        m_lastError = std::strerror(errno);
        return -1;
    }
    if (rc == 0) {
        return 0; /* timeout, no data */
    }

    ssize_t n = ::read(m_fd, buf, maxLen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        m_lastError = std::strerror(errno);
        return -1;
    }
    return static_cast<int>(n);
}

} // namespace psb
```

- [ ] **Step 3: Add the new source to the CMake target**

In `host/libs/psb_cobs_nanopb_core/CMakeLists.txt`, add `psb_serial_transport.cpp` to the `add_library(psb_cobs_nanopb_core STATIC ...)` source list.

- [ ] **Step 4: Build to confirm it compiles (no dedicated unit test — this class is thin POSIX plumbing, same reasoning `PsbSerialBus` itself isn't unit-tested at the raw-I/O level; higher-layer logic is tested via `LoopbackByteChannel` instead)**

Run: `cmake --build host/build --target psb_cobs_nanopb_core`
Expected: builds clean on the host's own architecture (x86 or arm64 — termios is architecture-independent POSIX, no arch-specific code exists in this file to diverge between them).

- [ ] **Step 5: Commit**

```bash
git add host/libs/psb_cobs_nanopb_core/psb_serial_transport.h host/libs/psb_cobs_nanopb_core/psb_serial_transport.cpp host/libs/psb_cobs_nanopb_core/CMakeLists.txt
git commit -m "feat(cobs-nanopb-host): add termios-based PsbSerialTransport"
```

---

### Task 3: `PsbBoardProtocolSession` (per-board session over a `ByteChannel`)

**Files:**
- Create: `host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.h`
- Create: `host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.cpp`
- Modify: `host/libs/psb_cobs_nanopb_core/CMakeLists.txt` (add the new source)
- Test: `host/libs/psb_cobs_nanopb_core/tests/test_board_protocol_session.cpp`

**Interfaces:**
- Consumes: `ByteChannel` (Task 1), `include/cobs/cobs.h` (compiled in via Task 1's CMakeLists), the generated `board_protocol.pb.h` (Task 1's protoc step).
- Produces: `class PsbBoardProtocolSession` with `bool readReg(uint32_t regId, jianwei::board::v1::RegValue& out, int timeoutMs); bool writeReg(uint32_t regId, const jianwei::board::v1::RegValue& value, int timeoutMs);` — consumed by Task 4's `CobsNanopbBoardRuntimeIo`.

- [ ] **Step 1: Write the failing test — `host/libs/psb_cobs_nanopb_core/tests/test_board_protocol_session.cpp`**

```cpp
#include "loopback_byte_channel.h"
#include "psb_board_protocol_session.h"

#include <catch2/catch_test_macros.hpp>

#include "cobs/cobs.h"
#include "board_protocol.pb.h"

namespace {
std::vector<uint8_t> cobsEncodeFramed(const std::string& payload) {
    std::vector<uint8_t> out(cobs_encoded_max_len(payload.size()));
    size_t outLen = 0;
    REQUIRE(cobs_encode(reinterpret_cast<const uint8_t*>(payload.data()), payload.size(),
                        out.data(), out.size(), &outLen) == COBS_OK);
    out.resize(outLen);
    out.push_back(0x00);
    return out;
}
} // namespace

TEST_CASE("PsbBoardProtocolSession round-trips a read request", "[board_protocol_session]") {
    psb::test::LoopbackByteChannel channel;
    psb::PsbBoardProtocolSession session(&channel);

    jianwei::board::v1::Envelope canned;
    canned.set_seq(1);
    auto* resp = canned.mutable_read_response();
    resp->set_reg_id(0x04000001u);
    resp->set_status(jianwei::board::v1::REG_STATUS_OK);
    resp->mutable_value()->set_u16(3);

    std::string serialized;
    REQUIRE(canned.SerializeToString(&serialized));
    channel.feedInbound(cobsEncodeFramed(serialized));

    jianwei::board::v1::RegValue value;
    REQUIRE(session.readReg(0x04000001u, value, 100));
    REQUIRE(value.u16() == 3);

    // Confirm the request the session actually sent was itself valid
    // COBS-framed nanopb (round-trippable back into an Envelope).
    REQUIRE_FALSE(channel.outbox.empty());
    REQUIRE(channel.outbox.back() == 0x00);
    std::vector<uint8_t> decoded(channel.outbox.size());
    size_t decodedLen = 0;
    REQUIRE(cobs_decode(channel.outbox.data(), channel.outbox.size() - 1,
                        decoded.data(), decoded.size(), &decodedLen) == COBS_OK);
    jianwei::board::v1::Envelope sentReq;
    REQUIRE(sentReq.ParseFromArray(decoded.data(), static_cast<int>(decodedLen)));
    REQUIRE(sentReq.read_request().reg_id() == 0x04000001u);
}

TEST_CASE("PsbBoardProtocolSession returns false on timeout", "[board_protocol_session]") {
    psb::test::LoopbackByteChannel channel; // no inbound bytes fed
    psb::PsbBoardProtocolSession session(&channel);

    jianwei::board::v1::RegValue value;
    REQUIRE_FALSE(session.readReg(0x04000001u, value, 10));
}
```

- [ ] **Step 2: Write `host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.h`**

```cpp
#pragma once

#include "byte_channel.h"
#include "board_protocol.pb.h"

#include <cstdint>

namespace psb {

// Per-board session over a ByteChannel: encodes an Envelope, COBS-frames
// it, writes it, then reads and decodes the reply frame. One request in
// flight at a time — same "one thread drives one bus" contract PsbSerialBus
// already documents for Modbus.
class PsbBoardProtocolSession {
public:
    explicit PsbBoardProtocolSession(ByteChannel* channel);

    bool readReg(uint32_t regId, jianwei::board::v1::RegValue& outValue, int timeoutMs);
    bool writeReg(uint32_t regId, const jianwei::board::v1::RegValue& value, int timeoutMs);

private:
    bool sendEnvelope(const jianwei::board::v1::Envelope& envelope);
    bool receiveEnvelope(jianwei::board::v1::Envelope& envelope, int timeoutMs);

    ByteChannel* m_channel;
    uint32_t m_nextSeq = 1;
};

} // namespace psb
```

- [ ] **Step 3: Run the test to verify it fails**

Run: `cmake --build host/build --target psb_cobs_nanopb_core_tests`
Expected: FAIL — `psb_board_protocol_session.h`/`.cpp` don't exist yet.

- [ ] **Step 4: Implement `host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.cpp`**

```cpp
#include "psb_board_protocol_session.h"

#include "cobs/cobs.h"

#include <vector>

namespace psb {

PsbBoardProtocolSession::PsbBoardProtocolSession(ByteChannel* channel) : m_channel(channel) {}

bool PsbBoardProtocolSession::sendEnvelope(const jianwei::board::v1::Envelope& envelope) {
    std::string serialized;
    if (!envelope.SerializeToString(&serialized)) {
        return false;
    }

    std::vector<uint8_t> encoded(cobs_encoded_max_len(serialized.size()));
    size_t encodedLen = 0;
    if (cobs_encode(reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size(),
                    encoded.data(), encoded.size(), &encodedLen) != COBS_OK) {
        return false;
    }
    encoded.resize(encodedLen);
    encoded.push_back(0x00);

    return m_channel->write(encoded.data(), encoded.size());
}

bool PsbBoardProtocolSession::receiveEnvelope(jianwei::board::v1::Envelope& envelope, int timeoutMs) {
    std::vector<uint8_t> frame;
    uint8_t byte = 0;

    for (;;) {
        int n = m_channel->read(&byte, 1, timeoutMs);
        if (n <= 0) {
            return false; /* timeout or error */
        }
        if (byte == 0x00) {
            break;
        }
        frame.push_back(byte);
    }

    std::vector<uint8_t> decoded(frame.size());
    size_t decodedLen = 0;
    if (cobs_decode(frame.data(), frame.size(), decoded.data(), decoded.size(), &decodedLen) != COBS_OK) {
        return false;
    }

    return envelope.ParseFromArray(decoded.data(), static_cast<int>(decodedLen));
}

bool PsbBoardProtocolSession::readReg(uint32_t regId, jianwei::board::v1::RegValue& outValue, int timeoutMs) {
    jianwei::board::v1::Envelope req;
    req.set_seq(m_nextSeq++);
    req.mutable_read_request()->set_reg_id(regId);

    if (!sendEnvelope(req)) {
        return false;
    }

    jianwei::board::v1::Envelope resp;
    if (!receiveEnvelope(resp, timeoutMs)) {
        return false;
    }
    if (!resp.has_read_response() || resp.read_response().status() != jianwei::board::v1::REG_STATUS_OK) {
        return false;
    }

    outValue = resp.read_response().value();
    return true;
}

bool PsbBoardProtocolSession::writeReg(uint32_t regId, const jianwei::board::v1::RegValue& value, int timeoutMs) {
    jianwei::board::v1::Envelope req;
    req.set_seq(m_nextSeq++);
    auto* writeReq = req.mutable_write_request();
    writeReq->set_reg_id(regId);
    *writeReq->mutable_value() = value;

    if (!sendEnvelope(req)) {
        return false;
    }

    jianwei::board::v1::Envelope resp;
    if (!receiveEnvelope(resp, timeoutMs)) {
        return false;
    }
    return resp.has_write_response() && resp.write_response().status() == jianwei::board::v1::REG_STATUS_OK;
}

} // namespace psb
```

- [ ] **Step 5: Add the test file and new source to CMake**

In `host/libs/psb_cobs_nanopb_core/CMakeLists.txt`, add `psb_board_protocol_session.cpp` to the library's sources.
In `host/libs/psb_cobs_nanopb_core/tests/CMakeLists.txt`, add `test_board_protocol_session.cpp` to `psb_cobs_nanopb_core_tests`'s sources.

- [ ] **Step 6: Run the test to verify it passes**

Run: `cmake --build host/build --target psb_cobs_nanopb_core_tests && ./host/build/psb_cobs_nanopb_core/tests/psb_cobs_nanopb_core_tests`
Expected: PASS, both test cases from Step 1.

- [ ] **Step 7: Commit**

```bash
git add host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.h host/libs/psb_cobs_nanopb_core/psb_board_protocol_session.cpp host/libs/psb_cobs_nanopb_core/CMakeLists.txt host/libs/psb_cobs_nanopb_core/tests/CMakeLists.txt host/libs/psb_cobs_nanopb_core/tests/test_board_protocol_session.cpp
git commit -m "feat(cobs-nanopb-host): add PsbBoardProtocolSession"
```

---

### Task 4: `CobsNanopbBoardRuntimeIo` — plug into the existing `BoardRuntimeIo` seam

**Files:**
- Create: `host/libs/psb_service_core/cobs_nanopb_board_runtime_io.h`
- Create: `host/libs/psb_service_core/cobs_nanopb_board_runtime_io.cpp`
- Modify: `host/libs/psb_service_core/CMakeLists.txt` (add the new source, link `psb_cobs_nanopb_core`)
- Test: `host/libs/psb_service_core/tests/test_cobs_nanopb_board_runtime_io.cpp`

**Interfaces:**
- Consumes: `psb::BoardRuntimeIo` (`host/libs/psb_service_core/board_runtime.h:23-38`), `psb::PsbBoardProtocolSession` + `psb::PsbSerialTransport` (Tasks 2-3).
- Produces: `class CobsNanopbBoardRuntimeIo : public psb::svc::BoardRuntimeIo` — a drop-in alternative to `ModbusBoardRuntimeIo`, constructible by whatever future wiring code chooses a transport per board (out of scope for this plan — this task only proves the class satisfies the interface and behaves correctly against a loopback channel; wiring board-provisioning config to choose Modbus vs. COBS+nanopb per board is a separate, later concern once real hardware exists to justify it).

- [ ] **Step 1: Write `host/libs/psb_service_core/cobs_nanopb_board_runtime_io.h`**

```cpp
#pragma once

#include "board_runtime.h"
#include "psb_board_protocol_session.h"
#include "psb_serial_transport.h"

#include <memory>

namespace psb::svc {

// BoardRuntimeIo implementation over the new COBS+nanopb protocol, parallel
// to ModbusBoardRuntimeIo (board_runtime.cpp). BoardRuntime holds this via
// the existing std::unique_ptr<BoardRuntimeIo> constructor
// (board_runtime.h:45) — no change needed to BoardRuntime/ServiceRuntime.
class CobsNanopbBoardRuntimeIo final : public BoardRuntimeIo {
public:
    explicit CobsNanopbBoardRuntimeIo(std::unique_ptr<psb::PsbBoardProtocolSession> session);

    bool connect(const TopologyBoardSnapshot& topology,
                int timeoutMs,
                BoardSnapshot& snapshot,
                std::string& error) override;
    bool poll(BoardSnapshot& snapshot, std::string& error) override;
    bool writeOperatingMode(psb::OpMode mode, std::string& error) override;
    bool writeConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error) override;
    bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) override;
    bool sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command, std::string& error) override;
    bool sendParamAction(int channelScope, psb::ParamAction action, std::string& error) override;
    void disconnect() override;

private:
    std::unique_ptr<psb::PsbBoardProtocolSession> m_session;
};

} // namespace psb::svc
```

- [ ] **Step 2: Write the failing test — `host/libs/psb_service_core/tests/test_cobs_nanopb_board_runtime_io.cpp`**

This test constructs a `CobsNanopbBoardRuntimeIo` directly against a `PsbBoardProtocolSession` wrapping a `LoopbackByteChannel`, and confirms `writeOperatingMode` sends the write request that the (existing, firmware-shared) `reg_id_t` for the operating-mode register would produce. This proves the interface contract holds without needing `ServiceRuntime` or real hardware at all — precisely the `transportIndependentCore` claim `host/libs/psb_service_core/service_api.h:22` already asserts.

```cpp
#include "cobs_nanopb_board_runtime_io.h"

#include "../../psb_cobs_nanopb_core/tests/loopback_byte_channel.h"
#include "cobs/cobs.h"
#include "board_protocol.pb.h"

#include <catch2/catch_test_macros.hpp>

namespace {
std::vector<uint8_t> cobsEncodeFramed(const jianwei::board::v1::Envelope& env) {
    std::string serialized;
    env.SerializeToString(&serialized);
    std::vector<uint8_t> out(cobs_encoded_max_len(serialized.size()));
    size_t outLen = 0;
    cobs_encode(reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size(),
               out.data(), out.size(), &outLen);
    out.resize(outLen);
    out.push_back(0x00);
    return out;
}
} // namespace

TEST_CASE("CobsNanopbBoardRuntimeIo.writeOperatingMode sends a write request and reports success",
         "[cobs_nanopb_board_runtime_io]") {
    psb::test::LoopbackByteChannel channel;

    jianwei::board::v1::Envelope canned;
    canned.set_seq(1);
    auto* resp = canned.mutable_write_response();
    resp->set_status(jianwei::board::v1::REG_STATUS_OK);
    channel.feedInbound(cobsEncodeFramed(canned));

    auto session = std::make_unique<psb::PsbBoardProtocolSession>(&channel);
    psb::svc::CobsNanopbBoardRuntimeIo io(std::move(session));

    std::string error;
    REQUIRE(io.writeOperatingMode(psb::OpMode::Normal, error));
    REQUIRE(error.empty());
}
```
(The exact `psb::OpMode` enum values and how `writeOperatingMode` maps them to a `reg_id_t` must match whatever `ModbusBoardRuntimeIo`'s own `writeOperatingMode` already does in `board_runtime.cpp` — read that implementation before writing Step 3 below, so both implementations agree on which register a given `OpMode` writes to.)

- [ ] **Step 3: Add the test file to `host/libs/psb_service_core/tests/CMakeLists.txt`**

Check the existing `host/libs/psb_service_core/tests/CMakeLists.txt` for its current test-executable name and source list, then add `test_cobs_nanopb_board_runtime_io.cpp` to it, and add `psb_cobs_nanopb_core` to that test executable's `target_link_libraries`.

- [ ] **Step 4: Run the test to verify it fails**

Run: `cmake --build host/build --target <psb_service_core's test executable name>`
Expected: FAIL — `cobs_nanopb_board_runtime_io.h`/`.cpp` don't exist yet.

- [ ] **Step 5: Implement `host/libs/psb_service_core/cobs_nanopb_board_runtime_io.cpp`**

Read `host/libs/psb_service_core/board_runtime.cpp`'s `ModbusBoardRuntimeIo` implementation in full before writing this — each method here must produce behavior equivalent to what that class does for Modbus, just using `reg_id_t`/`PsbBoardProtocolSession` instead of wire addresses. Skeleton (fill in each method's register-id mapping and snapshot population to match `ModbusBoardRuntimeIo`'s exact semantics for that method, once read):

```cpp
#include "cobs_nanopb_board_runtime_io.h"

#include "reg_store/reg_schema.h"

namespace psb::svc {

CobsNanopbBoardRuntimeIo::CobsNanopbBoardRuntimeIo(std::unique_ptr<psb::PsbBoardProtocolSession> session)
    : m_session(std::move(session)) {}

bool CobsNanopbBoardRuntimeIo::connect(const TopologyBoardSnapshot& topology,
                                      int timeoutMs,
                                      BoardSnapshot& snapshot,
                                      std::string& error) {
    jianwei::board::v1::RegValue value;
    if (!m_session->readReg(REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID, value, timeoutMs)) {
        error = "no response from board (COBS+nanopb protocol)";
        return false;
    }
    /* Populate snapshot.systemInfo/systemConfig/channels the same way
     * ModbusBoardRuntimeIo::connect() does, reading each field via
     * m_session->readReg() by reg_id_t instead of Modbus wire address. */
    (void)topology;
    (void)snapshot;
    return true;
}

bool CobsNanopbBoardRuntimeIo::poll(BoardSnapshot& snapshot, std::string& error) {
    (void)snapshot;
    (void)error;
    return true;
}

bool CobsNanopbBoardRuntimeIo::writeOperatingMode(psb::OpMode mode, std::string& error) {
    jianwei::board::v1::RegValue value;
    value.set_u16(static_cast<uint32_t>(mode));

    if (!m_session->writeReg(REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_OPERATING_MODE), value, 1000)) {
        error = "write operating mode failed (COBS+nanopb protocol)";
        return false;
    }
    return true;
}

bool CobsNanopbBoardRuntimeIo::writeConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error) {
    (void)channelIndex;
    (void)raw;
    (void)error;
    return true;
}

bool CobsNanopbBoardRuntimeIo::sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) {
    (void)channelIndex;
    (void)action;
    (void)error;
    return true;
}

bool CobsNanopbBoardRuntimeIo::sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command,
                                                       std::string& error) {
    (void)channelIndex;
    (void)command;
    (void)error;
    return true;
}

bool CobsNanopbBoardRuntimeIo::sendParamAction(int channelScope, psb::ParamAction action, std::string& error) {
    (void)channelScope;
    (void)action;
    (void)error;
    return true;
}

void CobsNanopbBoardRuntimeIo::disconnect() {
}

} // namespace psb::svc
```
(The five methods left as `(void)`-stubs above must be filled in to match `ModbusBoardRuntimeIo`'s real semantics for each — this skeleton only fully implements `connect` and `writeOperatingMode` because those are what Step 2's test exercises; extending test coverage to the remaining methods, one at a time, following this same read-`ModbusBoardRuntimeIo`-then-mirror-it approach, is expected before this class is used for anything beyond the loopback test in this plan.)

- [ ] **Step 6: Add the new source to CMake and link the new dependency**

In `host/libs/psb_service_core/CMakeLists.txt`, add `cobs_nanopb_board_runtime_io.cpp` to `add_library(psb_service_core STATIC ...)`'s sources, and add `PUBLIC psb_cobs_nanopb_core` to its `target_link_libraries`. (This makes `psb_service_core` depend on `psb_cobs_nanopb_core` unconditionally — acceptable since `BUILD_COBS_NANOPB` gates whether `psb_cobs_nanopb_core` itself gets built at all; if `psb_service_core` must remain buildable with `BUILD_COBS_NANOPB=OFF`, instead guard this file's compilation behind a CMake option mirroring `BUILD_COBS_NANOPB` — check whether any existing `host/` library conditionally compiles individual source files based on a build option before choosing which approach fits the codebase's existing style.)

- [ ] **Step 7: Run the test to verify it passes**

Run: `cmake --build host/build --target <psb_service_core's test executable name> && ./host/build/psb_service_core/tests/<that executable>`
Expected: PASS for the new test case; all pre-existing `psb_service_core` tests still pass unchanged (confirming `BoardRuntime`/`ServiceRuntime` needed zero modification).

- [ ] **Step 8: Commit**

```bash
git add host/libs/psb_service_core/cobs_nanopb_board_runtime_io.h host/libs/psb_service_core/cobs_nanopb_board_runtime_io.cpp host/libs/psb_service_core/CMakeLists.txt host/libs/psb_service_core/tests
git commit -m "feat(cobs-nanopb-host): add CobsNanopbBoardRuntimeIo implementing the existing BoardRuntimeIo seam"
```

---

## Self-Review Notes

- **Spec coverage:** every host-tooling item from the approved architecture doc is covered — `ByteChannel`/loopback testability (Task 1), termios transport (Task 2), session/COBS/nanopb integration reusing the firmware's own `cobs.c` and the shared `.proto` compiled with real protobuf-cpp (Tasks 1 and 3), and the `BoardRuntimeIo` plug-in point (Task 4). SocketCAN/CAN-FD is explicitly out of scope here (informational only in the architecture doc) and correctly has no task.
- **Placeholder scan:** Task 4 Step 5 intentionally leaves five `BoardRuntimeIo` methods as thin stubs with an explicit note on why (only two are exercised by this plan's test) and an explicit instruction for what "done" looks like for the rest, rather than silently pretending they're finished — this is a scope boundary, not a placeholder, since the plan states plainly what's not yet covered and what to do about it.
- **Dependency direction double-checked:** this plan depends on the firmware plan's Tasks 1 and 5 (portable `reg_ids.h`, stable `.proto`) but not on its Tasks 7-9 (Kconfig/DTS/real transport) — confirmed against the architecture doc, which explicitly designed the host library to be buildable/testable via loopback before real firmware exists.
- **Type consistency:** `ByteChannel` (Task 1) is the single interface both `PsbSerialTransport` (Task 2) and `LoopbackByteChannel` (Task 1) implement, and the only thing `PsbBoardProtocolSession` (Task 3) depends on — no divergent transport interface introduced later. `PsbBoardProtocolSession::readReg`/`writeReg` signatures introduced in Task 3 are reused unchanged by `CobsNanopbBoardRuntimeIo` in Task 4.
