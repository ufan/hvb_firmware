#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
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
                               std::chrono::milliseconds ttl);
    WriteLeaseDecision renew(const OperatorLeaseIdentity& owner,
                             const std::string& participantId,
                             const std::string& expectedLeaseId,
                             std::chrono::system_clock::time_point now,
                             std::chrono::milliseconds ttl);
    WriteLeaseDecision release(const OperatorLeaseIdentity& owner,
                               std::chrono::system_clock::time_point now);
    WriteLeaseDecision closeParticipant(const OperatorLeaseIdentity& owner,
                                        const std::string& participantId,
                                        std::chrono::system_clock::time_point now);
    WriteLeaseDecision forceRelease(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    const std::string& reason = {});
    WriteLeaseDecision forceAcquire(const OperatorLeaseIdentity& admin,
                                    std::chrono::system_clock::time_point now,
                                    std::chrono::milliseconds ttl,
                                    const std::string& reason = {});
    WriteLeaseDecision checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                         const std::string& expectedLeaseId,
                                         std::chrono::system_clock::time_point now);
    WriteLeaseState status(std::chrono::system_clock::time_point now);

private:
    WriteLeaseState m_state;
    std::set<std::string> m_participants;
    uint64_t m_generation = 0;

    void expireIfNeeded(std::chrono::system_clock::time_point now);
    std::string nextLeaseId();
};

} // namespace psb::svc
