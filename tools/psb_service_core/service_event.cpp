#include "service_event.h"

#include <algorithm>
#include <utility>

namespace psb::svc {

EventRing::EventRing(size_t capacity)
    : m_capacity(std::max<size_t>(1, capacity)) {}

ServiceEvent EventRing::append(ServiceEventKind kind, std::string source, std::string text) {
    ServiceEvent event;
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        event.sequence = m_nextSequence++;
        event.kind = kind;
        event.source = std::move(source);
        event.text = std::move(text);
        event.timestamp = std::chrono::system_clock::now();

        m_events.push_back(event);
        if (m_events.size() > m_capacity) {
            m_events.erase(m_events.begin());
        }
    }
    m_cv.notify_all();
    return event;
}

EventReplay EventRing::replayAfterLocked(uint64_t afterSequence) const {
    if (!m_events.empty() && afterSequence < m_events.front().sequence - 1) {
        return {EventReplayStatus::OutOfRange, {}};
    }

    EventReplay replay;
    for (const auto& event : m_events) {
        if (event.sequence > afterSequence) {
            replay.events.push_back(event);
        }
    }
    return replay;
}

EventReplay EventRing::replayAfter(uint64_t afterSequence) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return replayAfterLocked(afterSequence);
}

EventReplay EventRing::waitForEventsAfter(uint64_t afterSequence,
                                          std::chrono::milliseconds maxWait,
                                          const std::function<bool()>& stopRequested) const {
    std::unique_lock<std::mutex> lock(m_mutex);
    auto initial = replayAfterLocked(afterSequence);
    if (initial.status == EventReplayStatus::OutOfRange || !initial.events.empty()) {
        return initial;
    }
    if (maxWait.count() <= 0 || (stopRequested && stopRequested())) {
        return initial;
    }

    m_cv.wait_for(lock, maxWait, [&]() {
        if (stopRequested && stopRequested()) {
            return true;
        }
        if (!m_events.empty() && afterSequence < m_events.front().sequence - 1) {
            return true;
        }
        return (m_nextSequence - 1) > afterSequence;
    });
    return replayAfterLocked(afterSequence);
}

void EventRing::notifyAll() const {
    m_cv.notify_all();
}

uint64_t EventRing::latestSequence() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_nextSequence - 1;
}

uint64_t EventRing::oldestSequence() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_events.empty() ? 0 : m_events.front().sequence;
}

size_t EventRing::capacity() const {
    return m_capacity;
}

} // namespace psb::svc
