#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace psb::svc {

enum class ServiceEventKind {
    ServiceStarted,
    ServiceStopping,
    TopologyLoaded,
    BoardConnecting,
    BoardOnline,
    BoardOffline,
    BoardSnapshotUpdated,
    GroupSnapshotUpdated,
    MessageRecord,
    CommandAccepted,
    CommandFinished,
    BoardRenamed,
    GroupRenamed,
    GroupChannelRenamed,
};

struct ServiceEvent {
    uint64_t sequence = 0;
    ServiceEventKind kind = ServiceEventKind::ServiceStarted;
    std::string source;
    std::string text;
    std::chrono::system_clock::time_point timestamp{};
};

enum class EventReplayStatus {
    Ok,
    OutOfRange,
};

struct EventReplay {
    EventReplayStatus status = EventReplayStatus::Ok;
    std::vector<ServiceEvent> events;
};

using EventListener = std::function<void(const ServiceEvent&)>;

class EventRing {
public:
    explicit EventRing(size_t capacity);

    ServiceEvent append(ServiceEventKind kind, std::string source, std::string text);
    uint64_t subscribe(EventListener listener);
    void unsubscribe(uint64_t listenerId);
    EventReplay replayAfter(uint64_t afterSequence) const;
    EventReplay waitForEventsAfter(uint64_t afterSequence,
                                   std::chrono::milliseconds maxWait,
                                   const std::function<bool()>& stopRequested = {}) const;
    void notifyAll() const;
    uint64_t latestSequence() const;
    uint64_t oldestSequence() const;
    size_t capacity() const;

private:
    struct ListenerEntry {
        uint64_t id = 0;
        EventListener listener;
    };

    EventReplay replayAfterLocked(uint64_t afterSequence) const;

    size_t m_capacity;
    uint64_t m_nextSequence = 1;
    uint64_t m_nextListenerId = 1;
    std::vector<ServiceEvent> m_events;
    std::vector<ListenerEntry> m_listeners;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_cv;
};

} // namespace psb::svc
