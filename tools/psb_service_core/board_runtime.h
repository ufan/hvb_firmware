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
class PsbBoardSession;
class PsbSerialBus;
}

namespace psb::svc {

using BoardEventSink = std::function<void(ServiceEventKind, const std::string&, const std::string&)>;

class BoardRuntime {
public:
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::shared_ptr<psb::PsbSerialBus> bus,
                 std::shared_ptr<std::mutex> busMutex);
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
    std::shared_ptr<psb::PsbSerialBus> m_bus;
    std::shared_ptr<std::mutex> m_busMutex;
    mutable std::mutex m_mutex;
    BoardSnapshot m_snapshot;
    std::unique_ptr<psb::PsbBoardSession> m_session;
    std::thread m_pollThread;
    std::atomic<bool> m_polling{false};
    BoardEventSink m_eventSink;
};

} // namespace psb::svc
