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

void WriteLeaseManager::clearState() {
    m_state = {};
    m_hasSteadyExpiry = false;
    m_steadyExpiresAt = {};
    m_participants.clear();
}

void WriteLeaseManager::setExpiry(std::chrono::system_clock::time_point now,
                                  std::chrono::milliseconds ttl,
                                  std::chrono::steady_clock::time_point steadyNow) {
    m_state.ttl = ttl;
    m_state.expiresAt = now + ttl;
    if (steadyNow != std::chrono::steady_clock::time_point{}) {
        m_hasSteadyExpiry = true;
        m_steadyExpiresAt = steadyNow + ttl;
    } else {
        m_hasSteadyExpiry = false;
        m_steadyExpiresAt = {};
    }
}

void WriteLeaseManager::expireIfNeeded(std::chrono::system_clock::time_point now,
                                       std::chrono::steady_clock::time_point steadyNow) {
    if (!m_state.held) {
        return;
    }
    if (m_hasSteadyExpiry && steadyNow != std::chrono::steady_clock::time_point{}) {
        if (steadyNow >= m_steadyExpiresAt) {
            clearState();
        }
        return;
    }
    if (now >= m_state.expiresAt) {
        clearState();
    }
}

WriteLeaseState WriteLeaseManager::status(std::chrono::system_clock::time_point now,
                                          std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    WriteLeaseState out = m_state;
    out.participantCount = static_cast<int>(m_participants.size());
    if (out.held && m_hasSteadyExpiry && steadyNow != std::chrono::steady_clock::time_point{}) {
        const auto rem = m_steadyExpiresAt - steadyNow;
        out.expiresAt = now + std::chrono::duration_cast<std::chrono::system_clock::duration>(rem);
    }
    return out;
}

WriteLeaseDecision WriteLeaseManager::acquire(const OperatorLeaseIdentity& owner,
                                              const std::string& participantId,
                                              std::chrono::system_clock::time_point now,
                                              std::chrono::milliseconds ttl,
                                              std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now, steadyNow)};
    }
    if (m_state.held && m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now, steadyNow)};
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
    setExpiry(now, ttl, steadyNow);
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::renew(const OperatorLeaseIdentity& owner,
                                            const std::string& participantId,
                                            const std::string& expectedLeaseId,
                                            std::chrono::system_clock::time_point now,
                                            std::chrono::milliseconds ttl,
                                            std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now, steadyNow)};
    }

    auto check = checkGatewayWrite(owner, expectedLeaseId, now, steadyNow);
    if (!check.allowed) {
        return check;
    }

    if (!participantId.empty()) {
        m_participants.insert(participantId);
    }
    setExpiry(now, ttl, steadyNow);
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::release(const OperatorLeaseIdentity& owner,
                                              std::chrono::system_clock::time_point now,
                                              std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (!m_state.held) {
        return {true, {}, status(now, steadyNow)};
    }
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now, steadyNow)};
    }

    clearState();
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::closeParticipant(const OperatorLeaseIdentity& owner,
                                                       const std::string& participantId,
                                                       std::chrono::system_clock::time_point now,
                                                       std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (!m_state.held || m_state.ownerId != owner.operatorId) {
        return {true, {}, status(now, steadyNow)};
    }

    m_participants.erase(participantId);
    if (!m_state.forceAcquired && m_participants.empty()) {
        clearState();
    }
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::forceRelease(const OperatorLeaseIdentity&,
                                                   std::chrono::system_clock::time_point now,
                                                   const std::string&,
                                                   std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    clearState();
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::forceAcquire(const OperatorLeaseIdentity& admin,
                                                   std::chrono::system_clock::time_point now,
                                                   std::chrono::milliseconds ttl,
                                                   const std::string&,
                                                   std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (isInvalidTtl(ttl)) {
        return {false, "invalid lease ttl", status(now, steadyNow)};
    }

    m_participants.clear();
    m_state.held = true;
    m_state.leaseId = nextLeaseId();
    m_state.ownerId = admin.operatorId;
    m_state.ownerDisplayName = admin.displayName;
    m_state.credentialType = admin.credentialType;
    m_state.scope = "service_instance";
    m_state.forceAcquired = true;
    setExpiry(now, ttl, steadyNow);
    return {true, {}, status(now, steadyNow)};
}

WriteLeaseDecision WriteLeaseManager::checkGatewayWrite(const OperatorLeaseIdentity& owner,
                                                        const std::string& expectedLeaseId,
                                                        std::chrono::system_clock::time_point now,
                                                        std::chrono::steady_clock::time_point steadyNow) {
    expireIfNeeded(now, steadyNow);
    if (!m_state.held) {
        return {false, "write lease required", status(now, steadyNow)};
    }
    if (expectedLeaseId.empty() || m_state.leaseId != expectedLeaseId) {
        return {false, "lease precondition failed", status(now, steadyNow)};
    }
    if (m_state.ownerId != owner.operatorId) {
        return {false, "lease held by another operator", status(now, steadyNow)};
    }
    return {true, {}, status(now, steadyNow)};
}

} // namespace psb::svc
