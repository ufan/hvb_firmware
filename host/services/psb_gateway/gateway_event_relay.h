#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_client.h"
#include "topology_config.h"

#include <drogon/HttpResponse.h>
#include <grpcpp/client_context.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace psb::gateway {

enum class SseStreamMode {
    LegacyEvents,
    LiveBundle,
};

std::string formatSseEvents(const std::vector<psb::service::v1::ServiceEvent>& events);
std::string formatLiveServiceEvent(const psb::service::v1::ServiceEvent& event);
std::string formatLiveSnapshotFrame(psb::svc::GrpcClient& client);

class GatewayEventRelay {
public:
    static constexpr size_t kDefaultMaxSubscribers = 64;

    explicit GatewayEventRelay(std::shared_ptr<psb::svc::GrpcClient> client,
                               size_t maxSubscribers = kDefaultMaxSubscribers);
    ~GatewayEventRelay();

    void start();
    void stop();

    bool canAcceptSubscriber() const;
    size_t subscriberCount() const;
    std::string buildLiveSnapshotFrame();

    bool addSubscriber(drogon::ResponseStreamPtr stream,
                       uint64_t lastSequence,
                       const std::string& initialPayload,
                       SseStreamMode mode = SseStreamMode::LegacyEvents);

private:
    struct Subscriber {
        std::shared_ptr<drogon::ResponseStream> stream;
        uint64_t lastSequence = 0;
        SseStreamMode mode = SseStreamMode::LegacyEvents;
    };

    void runSubscriptionLoop();
    void runKeepaliveLoop();
    void runSnapshotLoop();
    void broadcastEvent(const psb::service::v1::ServiceEvent& event);
    void broadcastSnapshotFrame(const std::string& frame);
    void broadcastKeepalive();

    std::shared_ptr<psb::svc::GrpcClient> m_client;
    size_t m_maxSubscribers = kDefaultMaxSubscribers;
    std::atomic<bool> m_stopping{false};
    bool m_started = false;

    std::mutex m_ctxMutex;
    grpc::ClientContext* m_activeCtx = nullptr;
    std::condition_variable m_stopCv;

    mutable std::mutex m_subMutex;
    std::vector<Subscriber> m_subscribers;
    std::atomic<bool> m_hasLiveSubscribers{false};

    std::mutex m_topoMutex;
    bool m_hasCachedTopo = false;
    uint64_t m_cachedTopoRev = 0;
    psb::TopologyConfig m_cachedTopo;

    std::mutex m_snapMutex;
    std::condition_variable m_snapCv;
    bool m_snapshotDirty = false;

    std::thread m_subThread;
    std::thread m_keepaliveThread;
    std::thread m_snapshotThread;
};

} // namespace psb::gateway
