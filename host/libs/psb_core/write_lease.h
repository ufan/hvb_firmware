#pragma once

#include <chrono>
#include <cstdint>
#include <set>
#include <string>

namespace psb::svc {

struct OperatorLeaseIdentity {
    std::string operatorId;
    std::string displayName;
    std::string credentialType;
};

struct WriteLeaseState {
    bool held = false;
    std::string leaseId;
    std::string ownerId;
    std::string ownerDisplayName;
    std::string credentialType;
    std::string scope = "service_instance";
    int participantCount = 0;
    bool forceAcquired = false;
    std::chrono::system_clock::time_point expiresAt{};
    std::chrono::milliseconds ttl{30000};
};

struct WriteLeaseDecision {
    bool allowed = false;
    std::string reason;
    WriteLeaseState state;
};

class WriteLeaseManager {
public:
    WriteLeaseDecision acquire(const OperatorLeaseIdentity& owner,
                               const std::string& participantId,
                               std::chrono::system_clock::time_point now,
                               std::chrono::milliseconds ttl,
                               std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision renew(const OperatorLeaseIdentity& owner,
                             const std::string& participantId,
                             const std::string& expectedLeaseId,
                             std::chrono::system_clock::time_point now,
                             std::chrono::milliseconds ttl,
                             std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision release(const OperatorLeaseIdentity& owner,
                               std::chrono::system_clock::time_point now,
                               std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision closeParticipant(const OperatorLeaseIdentity& owner,
                                        const std::string& participantId,
                                        std::chrono::system_clock::time_point now,
                                        std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision forceRelease(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    const std::string& reason = {},
                                    std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision forceAcquire(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    std::chrono::milliseconds ttl,
                                    const std::string& reason = {},
                                    std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseDecision checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                         const std::string& expectedLeaseId,
                                         std::chrono::system_clock::time_point now,
                                         std::chrono::steady_clock::time_point steadyNow = {});
    WriteLeaseState status(std::chrono::system_clock::time_point now,
                           std::chrono::steady_clock::time_point steadyNow = {});

private:
    WriteLeaseState m_state;
    bool m_hasSteadyExpiry = false;
    std::chrono::steady_clock::time_point m_steadyExpiresAt{};
    std::set<std::string> m_participants;
    uint64_t m_generation = 0;

    void clearState();
    void setExpiry(std::chrono::system_clock::time_point now,
                   std::chrono::milliseconds ttl,
                   std::chrono::steady_clock::time_point steadyNow);
    void expireIfNeeded(std::chrono::system_clock::time_point now,
                        std::chrono::steady_clock::time_point steadyNow);
    std::string nextLeaseId();
};

} // namespace psb::svc
