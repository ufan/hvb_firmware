#include "write_lease.h"

#include <sstream>

namespace psb::svc {
namespace {
bool isInvalidTtl(std::chrono::milliseconds ttl) {
    return ttl.count() <= 0;
}
} // namespace

std::string WriteLeaseManager::nextLeaseId() {
    std::ostringstream out;
    out << "lease-" << ++m_generation;
    return out.str();
}

void WriteLeaseManager::expireIfNeeded(std::chrono::system_clock::time_point now) {
    if (m_state.held && now >= m_state.expiresAt) {
        m_state = {};
        m_participants.clear();
    }
}

WriteLeaseState WriteLeaseManager::status(std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    m_state.participantCount = static_cast<int>(m_participants.size());
    return m_state;
}

WriteLeaseDecision WriteLeaseManager::acquire(const OperatorLeaseIdentity& owner,
                                              const std::string& participantId,
                                              std::chrono::system_clock::time_point now,
                                              std::chrono::milliseconds ttl) {
    expireIfNeeded(now);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now)};
    }
    if (m_state.held && m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }

    if (!m_state.held) {
        m_state.held = true;
        m_state.leaseId = nextLeaseId();
        m_state.ownerId = owner.operatorId;
        m_state.ownerDisplayName = owner.displayName;
        m_state.credentialType = owner.credentialType;
        m_state.scope = "service_instance";
        m_state.forceAcquired = false;
    }

    if (!participantId.empty()) {
        m_participants.insert(participantId);
    }
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::renew(const OperatorLeaseIdentity& owner,
                                            const std::string& participantId,
                                            const std::string& expectedLeaseId,
                                            std::chrono::system_clock::time_point now,
                                            std::chrono::milliseconds ttl) {
    expireIfNeeded(now);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now)};
    }

    auto check = checkGatewayWrite(owner, expectedLeaseId, now);
    if (!check.allowed) {
        return check;
    }

    if (!participantId.empty()) {
        m_participants.insert(participantId);
    }
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::release(const OperatorLeaseIdentity& owner,
                                              std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held) {
        return {true, {}, status(now)};
    }
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }

    m_state = {};
    m_participants.clear();
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::closeParticipant(const OperatorLeaseIdentity& owner,
                                                       const std::string& participantId,
                                                       std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held || m_state.ownerId != owner.operatorId) {
        return {true, {}, status(now)};
    }

    m_participants.erase(participantId);
    if (!m_state.forceAcquired && m_participants.empty()) {
        m_state = {};
    }
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::forceRelease(const OperatorLeaseIdentity&,
                                                   std::chrono::system_clock::time_point now,
                                                   const std::string&) {
    expireIfNeeded(now);
    m_state = {};
    m_participants.clear();
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::forceAcquire(const OperatorLeaseIdentity& admin,
                                                   std::chrono::system_clock::time_point now,
                                                   std::chrono::milliseconds ttl,
                                                   const std::string&) {
    expireIfNeeded(now);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now)};
    }

    m_participants.clear();
    m_state.held = true;
    m_state.leaseId = nextLeaseId();
    m_state.ownerId = admin.operatorId;
    m_state.ownerDisplayName = admin.displayName;
    m_state.credentialType = admin.credentialType;
    m_state.scope = "service_instance";
    m_state.forceAcquired = true;
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    return {true, {}, status(now)};
}

WriteLeaseDecision WriteLeaseManager::checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                                        const std::string& expectedLeaseId,
                                                        std::chrono::system_clock::time_point now) {
    expireIfNeeded(now);
    if (!m_state.held) {
        return {false, "write lease required", status(now)};
    }
    if (expectedLeaseId.empty() || m_state.leaseId != expectedLeaseId) {
        return {false, "lease precondition failed", status(now)};
    }
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now)};
    }
    return {true, {}, status(now)};
}

} // namespace psb::svc
