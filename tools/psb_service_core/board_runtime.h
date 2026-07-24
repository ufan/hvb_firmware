#pragma once

#include "service_event.h"
#include "service_snapshot.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace psb {
class PsbModbusClient;
}

namespace psb::svc {

using BoardEventSink = std::function<void(ServiceEventKind, const std::string&, const std::string&)>;

class BoardRuntime {
public:
    explicit BoardRuntime(TopologyBoardSnapshot topology);
    ~BoardRuntime();

    std::string boardId() const;
    BoardSnapshot snapshot() const;
    void markConnecting();
    void markOffline(std::string error);
    bool connect(int timeoutMs);
    void setEventSink(BoardEventSink sink);
    void startPolling(int pollIntervalMs);
    void pollOnce();
    void stop();

private:
    TopologyBoardSnapshot m_topology;
    mutable std::mutex m_mutex;
    BoardSnapshot m_snapshot;
    std::unique_ptr<psb::PsbModbusClient> m_client;
    std::thread m_pollThread;
    std::atomic<bool> m_polling{false};
    BoardEventSink m_eventSink;
};

} // namespace psb::svc
