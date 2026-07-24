#include "board_runtime.h"

#include <utility>

namespace psb::svc {

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology) {
    m_snapshot.boardId = topology.boardId;
    m_snapshot.port = topology.port;
    m_snapshot.baudRate = topology.baudRate;
    m_snapshot.slaveId = topology.slaveId;
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

std::string BoardRuntime::boardId() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot.boardId;
}

BoardSnapshot BoardRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void BoardRuntime::markConnecting() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Connecting;
    m_snapshot.lastError.clear();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::markOffline(std::string error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.lastError = std::move(error);
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

} // namespace psb::svc
