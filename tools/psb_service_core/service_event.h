#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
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

class EventRing {
public:
    explicit EventRing(size_t capacity);

    ServiceEvent append(ServiceEventKind kind, std::string source, std::string text);
    EventReplay replayAfter(uint64_t afterSequence) const;
    uint64_t latestSequence() const;
    uint64_t oldestSequence() const;
    size_t capacity() const;

private:
    size_t m_capacity;
    uint64_t m_nextSequence = 1;
    std::vector<ServiceEvent> m_events;
    mutable std::mutex m_mutex;
};

} // namespace psb::svc
