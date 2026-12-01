#pragma once

#include "grpc_client.h"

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

std::string formatSseEvents(const std::vector<psb::service::v1::ServiceEvent>& events);

class GatewayEventRelay {
public:
    explicit GatewayEventRelay(std::shared_ptr<psb::svc::GrpcClient> client);
    ~GatewayEventRelay();

    void start();
    void stop();

    void addSubscriber(drogon::ResponseStreamPtr stream,
                       uint64_t lastSequence,
                       const std::string& initialPayload);

private:
    struct Subscriber {
        std::shared_ptr<drogon::ResponseStream> stream;
        uint64_t lastSequence = 0;
    };

    void runSubscriptionLoop();
    void runKeepaliveLoop();
    void broadcastEvent(const psb::service::v1::ServiceEvent& event);
    void broadcastKeepalive();

    std::shared_ptr<psb::svc::GrpcClient> m_client;
    std::atomic<bool> m_stopping{false};
    bool m_started = false;

    std::mutex m_ctxMutex;
    grpc::ClientContext* m_activeCtx = nullptr;
    std::condition_variable m_stopCv;

    std::mutex m_subMutex;
    std::vector<Subscriber> m_subscribers;

    std::thread m_subThread;
    std::thread m_keepaliveThread;
};

} // namespace psb::gateway
