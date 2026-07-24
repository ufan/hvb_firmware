#pragma once

#include "service_runtime.h"

#include <memory>
#include <string>

namespace psb::svc {

class GrpcServer {
public:
    GrpcServer(ServiceRuntime& runtime, std::string socketPath);
    ~GrpcServer();

    bool start();
    void wait();
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace psb::svc
