#include "grpc_server.h"

#include "grpc_mapping.h"
#include "psb_service.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>
#include <utility>

namespace psb::svc {

namespace {

class PsbServiceImpl final : public psb::service::v1::PsbService::Service {
public:
    explicit PsbServiceImpl(ServiceRuntime& runtime) : m_runtime(runtime) {}

    grpc::Status Health(grpc::ServerContext*,
                        const psb::service::v1::HealthRequest*,
                        psb::service::v1::HealthResponse* response) override {
        auto snapshot = m_runtime.snapshot();
        uint32_t online = 0;
        for (const auto& board : snapshot.boards) {
            if (board.state == BoardConnectionState::Online) {
                ++online;
            }
        }
        response->set_status("ok");
        response->set_event_sequence(snapshot.eventSequence);
        response->set_topology_revision(snapshot.topologyRevision);
        response->set_board_count(static_cast<uint32_t>(snapshot.boards.size()));
        response->set_online_board_count(online);
        return grpc::Status::OK;
    }

    grpc::Status GetTopology(grpc::ServerContext*,
                             const psb::service::v1::GetTopologyRequest*,
                             psb::service::v1::TopologySnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot().topology);
        return grpc::Status::OK;
    }

    grpc::Status GetSnapshot(grpc::ServerContext*,
                             const psb::service::v1::GetSnapshotRequest*,
                             psb::service::v1::ServiceSnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot());
        return grpc::Status::OK;
    }

    grpc::Status GetBoard(grpc::ServerContext*,
                          const psb::service::v1::GetBoardRequest* request,
                          psb::service::v1::BoardSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& board : snapshot.boards) {
            if (board.boardId == request->board_id()) {
                *response = grpcmap::toProto(board);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "board not found");
    }

    grpc::Status GetGroup(grpc::ServerContext*,
                          const psb::service::v1::GetGroupRequest* request,
                          psb::service::v1::GroupSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& group : snapshot.topology.groups) {
            if (group.groupId == request->group_id()) {
                *response = grpcmap::toProto(group, snapshot);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "group not found");
    }

    grpc::Status SubscribeEvents(grpc::ServerContext* context,
                                 const psb::service::v1::SubscribeEventsRequest* request,
                                 grpc::ServerWriter<psb::service::v1::ServiceEvent>* writer) override {
        auto replay = m_runtime.events().replayAfter(request->after_sequence());
        if (replay.status == EventReplayStatus::OutOfRange) {
            return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
        }

        uint64_t last = request->after_sequence();
        for (const auto& event : replay.events) {
            writer->Write(grpcmap::toProto(event));
            last = event.sequence;
        }

        while (!context->IsCancelled()) {
            auto newer = m_runtime.events().replayAfter(last);
            if (newer.status == EventReplayStatus::OutOfRange) {
                return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
            }
            for (const auto& event : newer.events) {
                writer->Write(grpcmap::toProto(event));
                last = event.sequence;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        return grpc::Status::OK;
    }

private:
    ServiceRuntime& m_runtime;
};

} // namespace

struct GrpcServer::Impl {
    ServiceRuntime& runtime;
    std::string socketPath;
    PsbServiceImpl service;
    std::unique_ptr<grpc::Server> server;

    Impl(ServiceRuntime& runtime_, std::string socketPath_)
        : runtime(runtime_), socketPath(std::move(socketPath_)), service(runtime) {}
};

GrpcServer::GrpcServer(ServiceRuntime& runtime, std::string socketPath)
    : m_impl(std::make_unique<Impl>(runtime, std::move(socketPath))) {}

GrpcServer::~GrpcServer() = default;

bool GrpcServer::start() {
    std::filesystem::remove(m_impl->socketPath);
    grpc::ServerBuilder builder;
    builder.AddListeningPort("unix:" + m_impl->socketPath, grpc::InsecureServerCredentials());
    builder.RegisterService(&m_impl->service);
    m_impl->server = builder.BuildAndStart();
    return m_impl->server != nullptr;
}

void GrpcServer::wait() {
    if (m_impl->server) {
        m_impl->server->Wait();
    }
}

void GrpcServer::stop() {
    if (m_impl->server) {
        m_impl->server->Shutdown();
    }
}

} // namespace psb::svc
