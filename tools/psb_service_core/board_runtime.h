#pragma once

#include "service_snapshot.h"

#include <mutex>
#include <string>

namespace psb::svc {

class BoardRuntime {
public:
    explicit BoardRuntime(TopologyBoardSnapshot topology);

    std::string boardId() const;
    BoardSnapshot snapshot() const;
    void markConnecting();
    void markOffline(std::string error);

private:
    mutable std::mutex m_mutex;
    BoardSnapshot m_snapshot;
};

} // namespace psb::svc
