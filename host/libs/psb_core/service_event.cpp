#include "service_event.h"

#include <algorithm>
#include <utility>

namespace psb::svc {

EventRing::EventRing(size_t capacity)
    : m_capacity(std::max<size_t>(1, capacity)) {}

ServiceEvent EventRing::append(ServiceEventKind kind, std::string source, std::string text) {
    ServiceEvent event;
    std::vector<EventListener> listeners;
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

        listeners.reserve(m_listeners.size());
        for (const auto& entry : m_listeners) {
            if (entry.listener) {
                listeners.push_back(entry.listener);
            }
        }
    }
    m_cv.notify_all();
    for (const auto& listener : listeners) {
        listener(event);
    }
    return event;
}

uint64_t EventRing::subscribe(EventListener listener) {
    if (!listener) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint64_t id = m_nextListenerId++;
    m_listeners.push_back({id, std::move(listener)});
    return id;
}

void EventRing::unsubscribe(uint64_t listenerId) {
    if (listenerId == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.erase(
        std::remove_if(m_listeners.begin(),
                       m_listeners.end(),
                       [listenerId](const ListenerEntry& entry) { return entry.id == listenerId; }),
        m_listeners.end());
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
