// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_event_relay.h"

#include "grpc_mapping.h"
#include "ui_json.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <utility>

namespace psb::gateway {

namespace {

int64_t nowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool isSnapshotTriggerEvent(psb::service::v1::ServiceEventKind kind) {
    switch (kind) {
    case psb::service::v1::SERVICE_EVENT_KIND_TOPOLOGY_LOADED:
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_CONNECTING:
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_ONLINE:
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_OFFLINE:
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_SNAPSHOT_UPDATED:
    case psb::service::v1::SERVICE_EVENT_KIND_GROUP_SNAPSHOT_UPDATED:
    case psb::service::v1::SERVICE_EVENT_KIND_BOARD_RENAMED:
        return true;
    default:
        return false;
    }
}

} // namespace

std::string formatSseEvents(const std::vector<psb::service::v1::ServiceEvent>& events) {
    std::ostringstream out;
    for (const auto& event : events) {
        const auto mapped = psb::svc::grpcmap::fromProto(event);
        out << "id: " << event.sequence() << "\n";
        out << "event: psb\n";
        out << "data: " << psb::ui::serviceEventToJson(mapped) << "\n\n";
    }
    if (events.empty()) {
        out << ": keepalive\n\n";
    }
    return out.str();
}

std::string formatLiveServiceEvent(const psb::service::v1::ServiceEvent& event) {
    const auto mapped = psb::svc::grpcmap::fromProto(event);
    std::ostringstream out;
    out << "id: " << event.sequence() << "\n";
    out << "event: service_event\n";
    out << "data: " << psb::ui::serviceEventToJson(mapped) << "\n\n";
    return out.str();
}

std::string formatLiveSnapshotFrame(psb::svc::GrpcClient& client) {
    const auto protoSnap = client.snapshot();
    const auto snap = psb::svc::grpcmap::fromProto(protoSnap);
    psb::store::InfluxSinkStatus influx;
    try {
        influx = psb::svc::grpcmap::fromProto(client.getStorageHealth().influx());
    } catch (const std::exception&) {
    }
    psb::TopologyConfig topo;
    bool hasTopo = false;
    try {
        if (auto parsed = psb::TopologyConfig::parseToml(client.exportTopologyToml().toml())) {
            topo = std::move(*parsed);
            hasTopo = true;
        }
    } catch (const std::exception&) {
    }
    const std::string json =
        psb::ui::snapshotToJson(snap, nowEpochMs(), influx, hasTopo ? &topo : nullptr);
    return "event: snapshot\ndata: " + json + "\n\n";
}

GatewayEventRelay::GatewayEventRelay(std::shared_ptr<psb::svc::GrpcClient> client,
                                     size_t maxSubscribers)
    : m_client(std::move(client)),
      m_maxSubscribers(maxSubscribers > 0 ? maxSubscribers : 1) {}

bool GatewayEventRelay::canAcceptSubscriber() const {
    std::lock_guard<std::mutex> lock(m_subMutex);
    return m_subscribers.size() < m_maxSubscribers;
}

size_t GatewayEventRelay::subscriberCount() const {
    std::lock_guard<std::mutex> lock(m_subMutex);
    return m_subscribers.size();
}

std::string GatewayEventRelay::buildLiveSnapshotFrame() {
    const auto protoSnap = m_client->snapshot();
    const auto snap = psb::svc::grpcmap::fromProto(protoSnap);
    psb::store::InfluxSinkStatus influx;
    try {
        influx = psb::svc::grpcmap::fromProto(m_client->getStorageHealth().influx());
    } catch (const std::exception&) {
    }
    psb::TopologyConfig topoCopy;
    bool hasTopo = false;
    {
        std::lock_guard<std::mutex> lock(m_topoMutex);
        if (m_hasCachedTopo && m_cachedTopoRev == snap.topologyRevision) {
            topoCopy = m_cachedTopo;
            hasTopo = true;
        }
    }
    if (!hasTopo) {
        try {
            if (auto parsed = psb::TopologyConfig::parseToml(m_client->exportTopologyToml().toml())) {
                std::lock_guard<std::mutex> lock(m_topoMutex);
                m_cachedTopo = *parsed;
                m_cachedTopoRev = snap.topologyRevision;
                m_hasCachedTopo = true;
                topoCopy = std::move(*parsed);
                hasTopo = true;
            }
        } catch (const std::exception&) {
        }
    }
    const std::string json =
        psb::ui::snapshotToJson(snap, nowEpochMs(), influx, hasTopo ? &topoCopy : nullptr);
    return "event: snapshot\ndata: " + json + "\n\n";
}

GatewayEventRelay::~GatewayEventRelay() { stop(); }

void GatewayEventRelay::start() {
    if (m_started) {
        return;
    }
    m_stopping.store(false, std::memory_order_relaxed);
    m_started = true;
    m_subThread = std::thread([this]() { runSubscriptionLoop(); });
    m_keepaliveThread = std::thread([this]() { runKeepaliveLoop(); });
    m_snapshotThread = std::thread([this]() { runSnapshotLoop(); });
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
    m_snapCv.notify_all();

    if (m_subThread.joinable()) {
        m_subThread.join();
    }
    if (m_keepaliveThread.joinable()) {
        m_keepaliveThread.join();
    }
    if (m_snapshotThread.joinable()) {
        m_snapshotThread.join();
    }

    std::vector<Subscriber> remaining;
    {
        std::lock_guard<std::mutex> lock(m_subMutex);
        remaining.swap(m_subscribers);
        m_hasLiveSubscribers.store(false, std::memory_order_relaxed);
    }
    for (auto& sub : remaining) {
        if (sub.stream) {
            sub.stream->close();
        }
    }
    m_started = false;
}

bool GatewayEventRelay::addSubscriber(drogon::ResponseStreamPtr stream,
                                      uint64_t lastSequence,
                                      const std::string& initialPayload,
                                      SseStreamMode mode) {
    if (!stream || m_stopping.load(std::memory_order_relaxed)) {
        if (stream) {
            stream->close();
        }
        return false;
    }
    auto sharedStream = std::shared_ptr<drogon::ResponseStream>(std::move(stream));
    std::lock_guard<std::mutex> lock(m_subMutex);
    if (m_stopping.load(std::memory_order_relaxed) || m_subscribers.size() >= m_maxSubscribers) {
        sharedStream->close();
        return false;
    }
    if (!initialPayload.empty() && !sharedStream->send(initialPayload)) {
        sharedStream->close();
        return false;
    }
    m_subscribers.push_back(Subscriber{std::move(sharedStream), lastSequence, mode});
    if (mode == SseStreamMode::LiveBundle) {
        m_hasLiveSubscribers.store(true, std::memory_order_relaxed);
    }
    return true;
}

void GatewayEventRelay::broadcastEvent(const psb::service::v1::ServiceEvent& event) {
    const std::string legacyFrame = formatSseEvents({event});
    const std::string liveFrame = formatLiveServiceEvent(event);
    bool anyLive = false;
    {
        std::lock_guard<std::mutex> lock(m_subMutex);
        m_subscribers.erase(
            std::remove_if(m_subscribers.begin(),
                           m_subscribers.end(),
                           [&](Subscriber& sub) {
                               if (!sub.stream) {
                                   return true;
                               }
                               if (sub.mode == SseStreamMode::LiveBundle) {
                                   anyLive = true;
                               }
                               if (event.sequence() <= sub.lastSequence) {
                                   return false;
                               }
                               const std::string& payload =
                                   (sub.mode == SseStreamMode::LiveBundle) ? liveFrame : legacyFrame;
                               if (!sub.stream->send(payload)) {
                                   sub.stream->close();
                                   return true;
                               }
                               sub.lastSequence = event.sequence();
                               return false;
                           }),
            m_subscribers.end());
        m_hasLiveSubscribers.store(anyLive, std::memory_order_relaxed);
    }

    if (anyLive && isSnapshotTriggerEvent(event.kind())) {
        {
            std::lock_guard<std::mutex> lock(m_snapMutex);
            m_snapshotDirty = true;
        }
        m_snapCv.notify_one();
    }
}

void GatewayEventRelay::broadcastSnapshotFrame(const std::string& frame) {
    std::lock_guard<std::mutex> lock(m_subMutex);
    bool anyLive = false;
    m_subscribers.erase(
        std::remove_if(m_subscribers.begin(),
                       m_subscribers.end(),
                       [&](Subscriber& sub) {
                           if (!sub.stream) {
                               return true;
                           }
                           if (sub.mode != SseStreamMode::LiveBundle) {
                               return false;
                           }
                           if (!sub.stream->send(frame)) {
                               sub.stream->close();
                               return true;
                           }
                           anyLive = true;
                           return false;
                       }),
        m_subscribers.end());
    m_hasLiveSubscribers.store(anyLive, std::memory_order_relaxed);
}

void GatewayEventRelay::broadcastKeepalive() {
    static const std::string kKeepalive = ": keepalive\n\n";
    std::lock_guard<std::mutex> lock(m_subMutex);
    bool anyLive = false;
    m_subscribers.erase(
        std::remove_if(m_subscribers.begin(),
                       m_subscribers.end(),
                       [&](Subscriber& sub) {
                           if (!sub.stream) {
                               return true;
                           }
                           if (!sub.stream->send(kKeepalive)) {
                               sub.stream->close();
                               return true;
                           }
                           if (sub.mode == SseStreamMode::LiveBundle) {
                               anyLive = true;
                           }
                           return false;
                       }),
        m_subscribers.end());
    m_hasLiveSubscribers.store(anyLive, std::memory_order_relaxed);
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

            m_client->subscribeEvents(
                ctx, cursor, [this, &cursor](const psb::service::v1::ServiceEvent& ev) {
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

void GatewayEventRelay::runSnapshotLoop() {
    auto lastPush = std::chrono::steady_clock::now();
    while (!m_stopping.load(std::memory_order_relaxed)) {
        bool shouldPush = false;
        {
            std::unique_lock<std::mutex> lock(m_snapMutex);
            m_snapCv.wait_for(lock, std::chrono::milliseconds(1000), [this]() {
                return m_stopping.load(std::memory_order_relaxed) || m_snapshotDirty;
            });
            if (m_stopping.load(std::memory_order_relaxed)) {
                break;
            }
            if (m_hasLiveSubscribers.load(std::memory_order_relaxed)) {
                const auto elapsed = std::chrono::steady_clock::now() - lastPush;
                if (m_snapshotDirty || elapsed >= std::chrono::milliseconds(1000)) {
                    m_snapshotDirty = false;
                    shouldPush = true;
                }
            } else {
                m_snapshotDirty = false;
            }
        }
        if (shouldPush) {
            try {
                const std::string frame = buildLiveSnapshotFrame();
                broadcastSnapshotFrame(frame);
                lastPush = std::chrono::steady_clock::now();
            } catch (const std::exception&) {
            }
            std::unique_lock<std::mutex> lock(m_snapMutex);
            m_snapCv.wait_for(lock, std::chrono::milliseconds(200), [this]() {
                return m_stopping.load(std::memory_order_relaxed);
            });
        }
    }
}

} // namespace psb::gateway
