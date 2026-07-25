#pragma once

#include "psb_service.grpc.pb.h"

#include <cstdint>
#include <memory>
#include <string>

namespace psb::svc {

class GrpcClient {
public:
    explicit GrpcClient(const std::string& socketPath);

    psb::service::v1::HealthResponse health();
    psb::service::v1::TopologySnapshot topology();
    psb::service::v1::ServiceSnapshot snapshot();
    psb::service::v1::ServiceCommandResponse connectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse reconnectBoard(const std::string& boardId);
    psb::service::v1::ServiceCommandResponse disconnectBoard(const std::string& boardId);
    int watch(uint64_t afterSequence);

private:
    std::unique_ptr<psb::service::v1::PsbService::Stub> m_stub;
};

} // namespace psb::svc
