#include "grpc_client.h"

#include <grpcpp/grpcpp.h>

#include <iostream>
#include <stdexcept>

namespace psb::svc {

GrpcClient::GrpcClient(const std::string& socketPath) {
    auto channel = grpc::CreateChannel("unix:" + socketPath, grpc::InsecureChannelCredentials());
    m_stub = psb::service::v1::PsbService::NewStub(channel);
}

psb::service::v1::HealthResponse GrpcClient::health() {
    grpc::ClientContext ctx;
    psb::service::v1::HealthRequest req;
    psb::service::v1::HealthResponse resp;
    auto status = m_stub->Health(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::TopologySnapshot GrpcClient::topology() {
    grpc::ClientContext ctx;
    psb::service::v1::GetTopologyRequest req;
    psb::service::v1::TopologySnapshot resp;
    auto status = m_stub->GetTopology(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceSnapshot GrpcClient::snapshot() {
    grpc::ClientContext ctx;
    psb::service::v1::GetSnapshotRequest req;
    psb::service::v1::ServiceSnapshot resp;
    auto status = m_stub->GetSnapshot(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceCommandResponse GrpcClient::disconnectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::DisconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->DisconnectBoard(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceCommandResponse GrpcClient::connectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::ConnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ConnectBoard(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

psb::service::v1::ServiceCommandResponse GrpcClient::reconnectBoard(const std::string& boardId) {
    grpc::ClientContext ctx;
    psb::service::v1::ReconnectBoardRequest req;
    req.set_board_id(boardId);
    psb::service::v1::ServiceCommandResponse resp;
    auto status = m_stub->ReconnectBoard(&ctx, req, &resp);
    if (!status.ok()) {
        throw std::runtime_error(status.error_message());
    }
    return resp;
}

int GrpcClient::watch(uint64_t afterSequence) {
    grpc::ClientContext ctx;
    psb::service::v1::SubscribeEventsRequest req;
    req.set_after_sequence(afterSequence);
    auto reader = m_stub->SubscribeEvents(&ctx, req);
    psb::service::v1::ServiceEvent event;
    while (reader->Read(&event)) {
        std::cout << event.sequence() << " " << event.source() << " " << event.text() << "\n";
    }
    auto status = reader->Finish();
    if (!status.ok()) {
        std::cerr << status.error_message() << "\n";
    }
    return status.ok() ? 0 : 1;
}

} // namespace psb::svc
