#include "gateway_event_relay.h"

#include "gateway_json.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <utility>

namespace psb::gateway {

std::string formatSseEvents(const std::vector<psb::service::v1::ServiceEvent>& events) {
    std::ostringstream out;
    for (const auto& event : events) {
        out << "id: " << event.sequence() << "\n";
        out << "event: psb\n";
        out << "data: " << eventToJson(event) << "\n\n";
    }
    if (events.empty()) {
        out << ": keepalive\n\n";
    }
    return out.str();
}

GatewayEventRelay::GatewayEventRelay(std::shared_ptr<psb::svc::GrpcClient> client)
    : m_client(std::move(client)) {}

GatewayEventRelay::~GatewayEventRelay() {
    stop();
}

void GatewayEventRelay::start() {
    if (m_started) {
        return;
    }
    m_stopping.store(false, std::memory_order_relaxed);
    m_started = true;
    m_subThread = std::thread([this]() { runSubscriptionLoop(); });
    m_keepaliveThread = std::thread([this]() { runKeepaliveLoop(); });
}

void GatewayEventRelay::stop() {
    if (!m_started) {
        return;
    }
    m_stopping.store(true, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_ctxMutex);
        if (m_activeCtx != nullptr) {
            m_activeCtx->TryCancel();
        }
    }
    m_stopCv.notify_all();

    if (m_subThread.joinable()) {
        m_subThread.join();
    }
    if (m_keepaliveThread.joinable()) {
        m_keepaliveThread.join();
    }

    std::vector<Subscriber> remaining;
    {
        std::lock_guard<std::mutex> lock(m_subMutex);
        remaining.swap(m_subscribers);
    }
    for (auto& sub : remaining) {
        if (sub.stream) {
            sub.stream->close();
        }
    }
    m_started = false;
}

void GatewayEventRelay::addSubscriber(drogon::ResponseStreamPtr stream,
                                      uint64_t lastSequence,
                                      const std::string& initialPayload) {
    if (!stream || m_stopping.load(std::memory_order_relaxed)) {
        if (stream) {
            stream->close();
        }
        return;
    }
    auto sharedStream = std::shared_ptr<drogon::ResponseStream>(std::move(stream));
    std::lock_guard<std::mutex> lock(m_subMutex);
    if (m_stopping.load(std::memory_order_relaxed)) {
        sharedStream->close();
        return;
    }
    if (!sharedStream->send(initialPayload)) {
        sharedStream->close();
        return;
    }
    m_subscribers.push_back(Subscriber{std::move(sharedStream), lastSequence});
}

void GatewayEventRelay::broadcastEvent(const psb::service::v1::ServiceEvent& event) {
    const std::string frame = formatSseEvents({event});
    std::lock_guard<std::mutex> lock(m_subMutex);
    m_subscribers.erase(
        std::remove_if(m_subscribers.begin(),
                       m_subscribers.end(),
                       [&](Subscriber& sub) {
                           if (!sub.stream) {
                               return true;
                           }
                           if (event.sequence() <= sub.lastSequence) {
                               return false;
                           }
                           if (!sub.stream->send(frame)) {
                               sub.stream->close();
                               return true;
                           }
                           sub.lastSequence = event.sequence();
                           return false;
                       }),
        m_subscribers.end());
}

void GatewayEventRelay::broadcastKeepalive() {
    static const std::string kKeepalive = ": keepalive\n\n";
    std::lock_guard<std::mutex> lock(m_subMutex);
    m_subscribers.erase(
        std::remove_if(m_subscribers.begin(),
                       m_subscribers.end(),
                       [](Subscriber& sub) {
                           if (!sub.stream) {
                               return true;
                           }
                           if (!sub.stream->send(kKeepalive)) {
                               sub.stream->close();
                               return true;
                           }
                           return false;
                       }),
        m_subscribers.end());
}

void GatewayEventRelay::runSubscriptionLoop() {
    uint64_t cursor = 0;
    bool seeded = false;

    while (!m_stopping.load(std::memory_order_relaxed)) {
        try {
            if (!seeded) {
                const auto health = m_client->health();
                cursor = health.event_sequence();
                seeded = true;
            }

            grpc::ClientContext ctx;
            {
                std::lock_guard<std::mutex> lock(m_ctxMutex);
                if (m_stopping.load(std::memory_order_relaxed)) {
                    break;
                }
                m_activeCtx = &ctx;
            }

            struct ClearActiveCtx {
                std::mutex& mutex;
                grpc::ClientContext*& slot;
                ~ClearActiveCtx() {
                    std::lock_guard<std::mutex> lock(mutex);
                    slot = nullptr;
                }
            } guard{m_ctxMutex, m_activeCtx};

            m_client->subscribeEvents(ctx, cursor, [this, &cursor](const psb::service::v1::ServiceEvent& ev) {
                if (m_stopping.load(std::memory_order_relaxed)) {
                    return false;
                }
                if (ev.sequence() > cursor) {
                    cursor = ev.sequence();
                }
                broadcastEvent(ev);
                return !m_stopping.load(std::memory_order_relaxed);
            });
        } catch (const psb::svc::GrpcCommandError& err) {
            if (err.code() == grpc::StatusCode::OUT_OF_RANGE) {
                seeded = false;
            }
        } catch (const std::exception&) {
            seeded = false;
        }

        if (m_stopping.load(std::memory_order_relaxed)) {
            break;
        }
        std::unique_lock<std::mutex> lock(m_ctxMutex);
        m_stopCv.wait_for(lock, std::chrono::milliseconds(200), [this]() {
            return m_stopping.load(std::memory_order_relaxed);
        });
    }
}

void GatewayEventRelay::runKeepaliveLoop() {
    while (!m_stopping.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lock(m_ctxMutex);
        m_stopCv.wait_for(lock, std::chrono::seconds(15), [this]() {
            return m_stopping.load(std::memory_order_relaxed);
        });
        if (m_stopping.load(std::memory_order_relaxed)) {
            break;
        }
        broadcastKeepalive();
    }
}

} // namespace psb::gateway
