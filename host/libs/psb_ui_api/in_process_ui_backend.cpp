// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "in_process_ui_backend.h"

#include "openmetrics_format.h"
#include "service_config.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace psb::ui {

namespace {

std::atomic<uint64_t> g_tempFileSeq{0};

int currentPid() {
#ifdef _WIN32
    return ::_getpid();
#else
    return static_cast<int>(::getpid());
#endif
}

int64_t nowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool isInMemoryDbPath(const std::string& path) {
    return path == ":memory:" || path.rfind("file::memory:", 0) == 0;
}

std::string makeUniqueTempPath(const char* prefix, const char* ext) {
    const auto seq = ++g_tempFileSeq;
    return (std::filesystem::temp_directory_path() /
            (std::string(prefix) + "_" + std::to_string(currentPid()) + "_" +
             std::to_string(seq) + "_" + std::to_string(nowEpochMs()) + ext))
        .string();
}

psb::svc::OperatorIdentity defaultLocalIdentity() {
    psb::svc::OperatorIdentity id;
    id.id = "local-operator";
    id.displayName = "PSB Monitor";
    id.credentialType = psb::svc::CredentialType::Individual;
    id.roles = {psb::svc::OperatorRole::Operator, psb::svc::OperatorRole::Admin};
    return id;
}

std::vector<std::string> roleStrings(const psb::svc::OperatorIdentity& identity) {
    std::vector<std::string> out;
    out.reserve(identity.roles.size());
    for (const auto role : identity.roles) {
        out.emplace_back(psb::svc::toString(role));
    }
    return out;
}

std::string trimSpaces(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

UiLeaseResult toLeaseResult(const psb::svc::WriteLeaseDecision& decision) {
    return {decision.allowed, decision.reason, decision.state};
}

} // namespace

InProcessUiConfig InProcessUiConfig::defaults() {
    return InProcessUiConfig{};
}

psb::TopologyConfig InProcessUiConfig::synthesizeSingleBoardTopology(const InProcessUiConfig& cfg) {
    const std::string name = cfg.boardName.empty() ? "jw_hvb" : cfg.boardName;
    return psb::TopologyConfig::singleBoard(cfg.port, cfg.baudRate, cfg.slaveId, name);
}

std::string InProcessUiConfig::resolveTopologyPath(const InProcessUiConfig& cfg) {
    if (!cfg.topologyPath.empty()) {
        return cfg.topologyPath;
    }
    if (cfg.ephemeral || isInMemoryDbPath(cfg.dbPath)) {
        return {};
    }
    const std::filesystem::path dbFs(cfg.dbPath.empty() ? "./psb_monitor.sqlite" : cfg.dbPath);
    std::filesystem::path dir = dbFs.parent_path();
    if (dir.empty()) {
        dir = ".";
    }
    const std::string stem = dbFs.stem().string();
    if (stem.empty() || stem == "psb_monitor") {
        return (dir / "topology.toml").string();
    }
    return (dir / (stem + ".topology.toml")).string();
}

InProcessUiBackend::~InProcessUiBackend() {
    stop();
    if (m_runtime && m_storeAttachment) {
        m_runtime->removeObserver(m_storeAttachment);
    }
    m_runtime.reset();
    m_influxSink.reset();
    m_storeAttachment.reset();
    if (m_store) {
        m_store->close();
        m_store.reset();
    }
    if (m_ownsTempTopologyFile && !m_resolvedTopologyPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(m_resolvedTopologyPath, ec);
        m_ownsTempTopologyFile = false;
    }
}

bool InProcessUiBackend::init(const InProcessUiConfig& cfg, std::string& errorOut) {
    stop();
    if (m_runtime && m_storeAttachment) {
        m_runtime->removeObserver(m_storeAttachment);
    }
    m_runtime.reset();
    m_influxSink.reset();
    m_storeAttachment.reset();
    if (m_store) {
        m_store->close();
        m_store.reset();
    }
    if (m_ownsTempTopologyFile && !m_resolvedTopologyPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(m_resolvedTopologyPath, ec);
        m_ownsTempTopologyFile = false;
    }

    m_config = cfg;
    m_started = false;
    m_startedAt = std::chrono::steady_clock::now();

    const std::string effectiveDbPath =
        (cfg.ephemeral || cfg.dbPath.empty()) ? std::string(":memory:") : cfg.dbPath;

    m_store = std::make_unique<psb::store::TelemetryStore>();
    if (!m_store->open(effectiveDbPath, errorOut)) {
        m_store.reset();
        return false;
    }
    m_store->initRetentionDefaults({cfg.rawRetentionDays, cfg.rollupRetentionDays});

    m_resolvedTopologyPath = InProcessUiConfig::resolveTopologyPath(cfg);
    if (m_resolvedTopologyPath.empty()) {
        m_resolvedTopologyPath = makeUniqueTempPath("psb_ui_topology", ".toml");
        m_ownsTempTopologyFile = true;
    }

    {
        std::error_code ec;
        const auto parent = std::filesystem::path(m_resolvedTopologyPath).parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
        }
    }

    if (cfg.topologyPath.empty() && !cfg.port.empty()) {
        if (!std::filesystem::exists(m_resolvedTopologyPath)) {
            const auto topo = InProcessUiConfig::synthesizeSingleBoardTopology(cfg);
            if (!topo.save(m_resolvedTopologyPath)) {
                errorOut = "failed to write synthesized single-board topology to " + m_resolvedTopologyPath;
                m_store->close();
                m_store.reset();
                return false;
            }
        }
    } else if (!std::filesystem::exists(m_resolvedTopologyPath)) {
        const psb::TopologyConfig emptyTopo;
        if (!emptyTopo.save(m_resolvedTopologyPath)) {
            errorOut = "failed to write default topology to " + m_resolvedTopologyPath;
            m_store->close();
            m_store.reset();
            return false;
        }
    }

    psb::svc::ServiceConfig svcCfg = psb::svc::ServiceConfig::defaults();
    svcCfg.instanceId = cfg.instanceId.empty() ? "psb-monitor" : cfg.instanceId;
    svcCfg.topologyPath = m_resolvedTopologyPath;
    svcCfg.pollIntervalMs = std::max(100, cfg.pollIntervalMs);
    svcCfg.pollFailureOfflineThreshold = std::max(1, cfg.pollFailureOfflineThreshold);
    svcCfg.connectTimeoutMs = std::max(100, cfg.connectTimeoutMs);
    svcCfg.reconnectInitialBackoffMs = std::max(50, cfg.reconnectInitialBackoffMs);
    svcCfg.reconnectMaxBackoffMs =
        std::max(svcCfg.reconnectInitialBackoffMs, cfg.reconnectMaxBackoffMs);
    svcCfg.eventRingCapacity = std::max<size_t>(1, cfg.eventRingCapacity);
    svcCfg.allowLocalMutatingOperations = true;
    svcCfg.allowRemoteMutatingOperations = cfg.allowRemoteWrites;
    svcCfg.authPolicy = cfg.authPolicy;
    svcCfg.authPolicy.requireApiKey = cfg.authRequired;

    auto created = psb::svc::ServiceRuntime::create(svcCfg);
    if (!created.has_value() || !(*created)) {
        errorOut = "failed to initialize ServiceRuntime from topology: " + svcCfg.topologyPath;
        m_store->close();
        m_store.reset();
        return false;
    }
    m_runtime = std::move(*created);

    m_influxEnabled = cfg.influxEnabled;
    m_influxConfig = cfg.influx;
    if (m_influxEnabled && !m_influxConfig.url.empty()) {
        m_influxSink = std::make_shared<psb::store::InfluxPushSink>(*m_store, m_influxConfig);
    } else {
        m_influxSink.reset();
    }
    m_storeAttachment = std::make_shared<psb::store::StoreRuntimeAttachment>(
        *m_store,
        nullptr,
        m_influxConfig.sinkName);
    m_storeAttachment->setSink(m_influxSink, m_influxConfig.sinkName);
    m_runtime->addObserver(m_storeAttachment);
    return true;
}

bool InProcessUiBackend::start() {
    if (!m_runtime || !m_store) {
        return false;
    }
    m_startedAt = std::chrono::steady_clock::now();
    m_started = true;
    if (m_storeAttachment) {
        m_runtime->addObserver(m_storeAttachment);
    }
    m_runtime->start();
    std::shared_ptr<psb::store::InfluxPushSink> sink;
    {
        std::lock_guard<std::mutex> lock(m_influxMutex);
        sink = m_influxSink;
    }
    if (sink) {
        sink->start();
    }
    if (m_storeAttachment) {
        m_storeAttachment->startPruneTimer(
            std::chrono::seconds(std::max(1, m_config.pruneIntervalSec)));
    }
    return true;
}

void InProcessUiBackend::stop() {
    m_started = false;
    if (m_storeAttachment) {
        m_storeAttachment->stopPruneTimer();
    }
    if (m_runtime) {
        m_runtime->stop();
    }
    std::shared_ptr<psb::store::InfluxPushSink> sink;
    {
        std::lock_guard<std::mutex> lock(m_influxMutex);
        sink = m_influxSink;
    }
    if (sink) {
        sink->stop();
    }
}

psb::svc::ServiceAccessPolicy InProcessUiBackend::accessPolicy() const {
    psb::svc::ServiceAccessPolicy policy;
    policy.allowLocalMutatingOperations = true;
    policy.allowRemoteMutatingOperations = m_config.allowRemoteWrites;
    return policy;
}

psb::svc::ServiceRequestContext InProcessUiBackend::makeMutatingContext(
    const UiMutationRequest& req) const {
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    const auto& id = req.operatorIdentity.has_value() ? *req.operatorIdentity : auth.operatorIdentity;

    psb::svc::ServiceRequestContext ctx;
    if (m_config.authRequired) {
        ctx.location = psb::svc::ServiceClientLocation::Remote;
        ctx.clientKind = "gateway";
    } else {
        ctx.location = psb::svc::ServiceClientLocation::Local;
        ctx.clientKind = "psb-ui";
    }
    ctx.operation = psb::svc::ServiceOperationKind::MutatingCommand;
    ctx.clientIdentity = req.clientIdentity.empty() ? ("ui:" + id.id) : req.clientIdentity;
    ctx.operatorId = id.id;
    ctx.operatorDisplayName = id.displayName;
    ctx.credentialType = psb::svc::toString(id.credentialType);
    ctx.roles = roleStrings(id);
    ctx.expectedLeaseId = req.expectedLeaseId;
    return ctx;
}

std::string InProcessUiBackend::effectiveParticipantId(
    const UiMutationRequest& req,
    const psb::svc::OperatorIdentity& identity) const {
    if (!req.participantId.empty()) {
        return req.participantId;
    }
    return identity.id.empty() ? std::string("local-operator") : identity.id;
}

UiHealthInfo InProcessUiBackend::health() const {
    UiHealthInfo info;
    if (!m_runtime) {
        info.ok = false;
        info.status = "uninitialized";
        return info;
    }

    const auto snap = m_runtime->snapshot();
    int online = 0;
    for (const auto& b : snap.boards) {
        if (b.state == psb::svc::BoardConnectionState::Online) {
            ++online;
        }
    }

    info.ok = true;
    info.status = "ok";
    info.instanceId = snap.serviceInstanceId;
    info.uptimeMs = m_started
        ? std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - m_startedAt)
              .count()
        : 0;
    info.boardsOnline = online;
    info.boardsTotal = static_cast<int>(snap.boards.size());
    info.topologyRevision = snap.topologyRevision;
    info.eventSequence = snap.eventSequence;
    info.influx = influxStatus();
    if (m_store) {
        info.sampleCount = m_store->totalSampleCount();
        info.dbSizeBytes = m_store->dbFileSizeBytes();
        info.retention = m_store->getRetentionConfig();
        info.lastPrune = m_store->lastPruneResult();
    }
    return info;
}

psb::svc::ServiceSnapshot InProcessUiBackend::snapshot() const {
    if (!m_runtime) {
        return {};
    }
    auto snap = m_runtime->snapshot();
    if (snap.topologyPath.empty()) {
        snap.topologyPath = m_resolvedTopologyPath;
    }
    return snap;
}

psb::store::InfluxSinkStatus InProcessUiBackend::influxStatus() const {
    std::shared_ptr<psb::store::InfluxPushSink> sink;
    {
        std::lock_guard<std::mutex> lock(m_influxMutex);
        sink = m_influxSink;
    }
    if (!sink) {
        return {};
    }
    return sink->status();
}

psb::TopologyConfig InProcessUiBackend::topologyConfig() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->topologyConfig();
}

std::string InProcessUiBackend::topologyPath() const {
    return m_resolvedTopologyPath;
}

psb::svc::EventReplay InProcessUiBackend::eventsAfter(uint64_t afterSequence) const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->events().replayAfter(afterSequence);
}

uint64_t InProcessUiBackend::latestEventSequence() const {
    if (!m_runtime) {
        return 0;
    }
    return m_runtime->events().latestSequence();
}

UiAuthStatus InProcessUiBackend::authStatus(const std::string& apiKey, bool peerIsLocal) const {
    UiAuthStatus out;
    const bool writesAllowedByHost = peerIsLocal || m_config.allowRemoteWrites;

    if (!m_config.authRequired) {
        out.authRequired = false;
        out.authenticated = true;
        out.allowWrites = writesAllowedByHost;
        out.allowSharedWriteLease = true;
        out.canRead = true;
        out.canWrite = writesAllowedByHost;
        out.canForceLease = writesAllowedByHost;
        out.operatorIdentity = defaultLocalIdentity();
        return out;
    }

    const auto authRes = psb::svc::authenticateApiKey(m_config.authPolicy, apiKey);
    out.authRequired = true;
    out.authenticated = authRes.authenticated;
    out.allowWrites = writesAllowedByHost;
    out.allowSharedWriteLease = m_config.allowSharedWriteLease;
    out.reason = authRes.reason;
    out.operatorIdentity = authRes.identity;
    if (authRes.authenticated) {
        out.canRead = psb::svc::canRead(authRes.identity);
        out.canWrite = writesAllowedByHost && psb::svc::canWrite(authRes.identity);
        out.canForceLease = writesAllowedByHost && psb::svc::canForceLease(authRes.identity);
    } else {
        out.canRead = false;
        out.canWrite = false;
        out.canForceLease = false;
    }
    return out;
}

psb::svc::WriteLeaseState InProcessUiBackend::writeLeaseStatus() {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->writeLeaseStatus();
}

UiLeaseResult InProcessUiBackend::acquireWriteLease(const UiMutationRequest& req) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired) {
        if (!auth.authenticated) {
            return {false, "unauthorized", m_runtime->writeLeaseStatus()};
        }
        if (!auth.canWrite) {
            return {false, "forbidden", m_runtime->writeLeaseStatus()};
        }
        if (auth.operatorIdentity.credentialType == psb::svc::CredentialType::Shared &&
            !auth.allowSharedWriteLease) {
            return {false,
                    "shared credentials cannot acquire or renew write leases",
                    m_runtime->writeLeaseStatus()};
        }
    }
    const auto ctx = makeMutatingContext(req);
    const auto& id = req.operatorIdentity.has_value() ? *req.operatorIdentity : auth.operatorIdentity;
    return toLeaseResult(m_runtime->acquireWriteLease(ctx, effectiveParticipantId(req, id)));
}

UiLeaseResult InProcessUiBackend::renewWriteLease(const UiMutationRequest& req) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired) {
        if (!auth.authenticated) {
            return {false, "unauthorized", m_runtime->writeLeaseStatus()};
        }
        if (!auth.canWrite) {
            return {false, "forbidden", m_runtime->writeLeaseStatus()};
        }
        if (auth.operatorIdentity.credentialType == psb::svc::CredentialType::Shared &&
            !auth.allowSharedWriteLease) {
            return {false,
                    "shared credentials cannot acquire or renew write leases",
                    m_runtime->writeLeaseStatus()};
        }
    }
    const auto ctx = makeMutatingContext(req);
    const auto& id = req.operatorIdentity.has_value() ? *req.operatorIdentity : auth.operatorIdentity;
    return toLeaseResult(m_runtime->renewWriteLease(ctx, effectiveParticipantId(req, id)));
}

UiLeaseResult InProcessUiBackend::releaseWriteLease(const UiMutationRequest& req) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired && (!auth.authenticated || !auth.canWrite)) {
        return {false, auth.authenticated ? "forbidden" : "unauthorized", m_runtime->writeLeaseStatus()};
    }
    return toLeaseResult(m_runtime->releaseWriteLease(makeMutatingContext(req)));
}

UiLeaseResult InProcessUiBackend::closeWriteLeaseParticipant(const UiMutationRequest& req) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired && (!auth.authenticated || !auth.canWrite)) {
        return {false, auth.authenticated ? "forbidden" : "unauthorized", m_runtime->writeLeaseStatus()};
    }
    const auto ctx = makeMutatingContext(req);
    const auto& id = req.operatorIdentity.has_value() ? *req.operatorIdentity : auth.operatorIdentity;
    return toLeaseResult(m_runtime->closeWriteLeaseParticipant(ctx, effectiveParticipantId(req, id)));
}

UiLeaseResult InProcessUiBackend::forceAcquireWriteLease(const UiMutationRequest& req,
                                                         const std::string& reason) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired && (!auth.authenticated || !auth.canForceLease)) {
        return {false,
                auth.authenticated ? "admin role required" : "unauthorized",
                m_runtime->writeLeaseStatus()};
    }
    return toLeaseResult(m_runtime->forceAcquireWriteLease(makeMutatingContext(req), reason));
}

UiLeaseResult InProcessUiBackend::forceReleaseWriteLease(const UiMutationRequest& req,
                                                         const std::string& reason) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    const auto auth = authStatus(req.apiKey, req.peerIsLocal);
    if (m_config.authRequired && (!auth.authenticated || !auth.canForceLease)) {
        return {false,
                auth.authenticated ? "admin role required" : "unauthorized",
                m_runtime->writeLeaseStatus()};
    }
    return toLeaseResult(m_runtime->forceReleaseWriteLease(makeMutatingContext(req), reason));
}

std::vector<psb::svc::SerialPortEntry> InProcessUiBackend::listSerialPorts() const {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->listSerialPorts();
}

std::vector<int> InProcessUiBackend::availableBaudRates() const {
    return psb::svc::ServiceRuntime::availableBaudRates();
}

psb::svc::SerialScanResult InProcessUiBackend::scanSerialPort(const std::string& port,
                                                              int baudRate,
                                                              int startSlaveId,
                                                              int endSlaveId,
                                                              const UiMutationRequest& req) {
    if (!m_runtime) {
        return {false, "backend not initialized", {}};
    }
    return m_runtime->scanSerialPort(
        accessPolicy(), makeMutatingContext(req), port, baudRate, startSlaveId, endSlaveId);
}

psb::svc::ServiceCommandResult InProcessUiBackend::replaceTopology(psb::TopologyConfig topology,
                                                                   bool persist,
                                                                   const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->replaceTopology(
        accessPolicy(), makeMutatingContext(req), std::move(topology), persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::saveTopology(const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->saveTopology(accessPolicy(), makeMutatingContext(req));
}

psb::svc::ServiceCommandResult InProcessUiBackend::addBoard(const std::string& busName,
                                                            const std::string& port,
                                                            int baudRate,
                                                            int slaveId,
                                                            const std::string& boardId,
                                                            bool persist,
                                                            const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addBoard(
        accessPolicy(), makeMutatingContext(req), busName, port, baudRate, slaveId, boardId, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::removeBoard(const std::string& boardId,
                                                               bool persist,
                                                               const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeBoard(accessPolicy(), makeMutatingContext(req), boardId, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::renameBoard(const std::string& previousBoardId,
                                                               const std::string& nextBoardId,
                                                               bool persist,
                                                               const UiMutationRequest& req) {
    if (!m_runtime || !m_store) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    std::string storeErr;
    if (!m_store->canRenameBoard(previousBoardId, nextBoardId, storeErr)) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, storeErr};
    }
    auto res = m_runtime->renameBoard(
        accessPolicy(), makeMutatingContext(req), previousBoardId, nextBoardId, persist);
    if (res.status == psb::svc::ServiceCommandStatus::Completed && res.completed) {
        // StoreRuntimeAttachment::onBoardRenamed handles Pass-2 renames automatically;
        // this fallback is idempotent if previousBoardId is already migrated.
        (void)m_store->renameBoard(previousBoardId, nextBoardId, storeErr);
    }
    return res;
}

psb::svc::ServiceCommandResult InProcessUiBackend::setBoardChannelAliases(
    const std::string& boardId,
    const std::vector<std::string>& channelAliases,
    bool persist,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setBoardChannelAliases(
        accessPolicy(), makeMutatingContext(req), boardId, channelAliases, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::addGroup(const std::string& groupId,
                                                            bool persist,
                                                            const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addGroup(accessPolicy(), makeMutatingContext(req), groupId, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::removeGroup(const std::string& groupId,
                                                               bool persist,
                                                               const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeGroup(accessPolicy(), makeMutatingContext(req), groupId, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::renameGroup(const std::string& previousGroupId,
                                                               const std::string& nextGroupId,
                                                               bool persist,
                                                               const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->renameGroup(
        accessPolicy(), makeMutatingContext(req), previousGroupId, nextGroupId, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::addGroupChannel(const std::string& groupId,
                                                                   const std::string& boardId,
                                                                   int channelIndex,
                                                                   const std::string& alias,
                                                                   bool persist,
                                                                   const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->addGroupChannel(
        accessPolicy(), makeMutatingContext(req), groupId, boardId, channelIndex, alias, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::removeGroupChannel(
    const std::string& groupId,
    const std::string& alias,
    bool persist,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->removeGroupChannel(
        accessPolicy(), makeMutatingContext(req), groupId, alias, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::renameGroupChannel(
    const std::string& groupId,
    const std::string& previousAlias,
    const std::string& nextAlias,
    bool persist,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->renameGroupChannel(
        accessPolicy(), makeMutatingContext(req), groupId, previousAlias, nextAlias, persist);
}

psb::svc::ServiceCommandResult InProcessUiBackend::connectBoard(const std::string& boardId,
                                                                const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->connectBoard(accessPolicy(), makeMutatingContext(req), boardId);
}

psb::svc::ServiceCommandResult InProcessUiBackend::reconnectBoard(const std::string& boardId,
                                                                  const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->reconnectBoard(accessPolicy(), makeMutatingContext(req), boardId);
}

psb::svc::ServiceCommandResult InProcessUiBackend::disconnectBoard(const std::string& boardId,
                                                                   const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->disconnectBoard(accessPolicy(), makeMutatingContext(req), boardId);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setOperatingMode(const std::string& boardId,
                                                                    psb::OpMode mode,
                                                                    const UiMutationRequest& req) {
    if (mode == psb::OpMode::Calibration) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false,
                "calibration mode is permanently disabled"};
    }
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setOperatingMode(accessPolicy(), makeMutatingContext(req), boardId, mode);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setStartupChannelPolicy(
    const std::string& boardId,
    uint16_t startupPolicy,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setStartupChannelPolicy(
        accessPolicy(), makeMutatingContext(req), boardId, startupPolicy);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setExtEnvPollInterval(
    const std::string& boardId,
    uint16_t seconds,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setExtEnvPollInterval(
        accessPolicy(), makeMutatingContext(req), boardId, seconds);
}

psb::svc::ServiceCommandResult InProcessUiBackend::sendParamAction(const std::string& boardId,
                                                                   std::optional<int> channelIndex,
                                                                   psb::ParamAction action,
                                                                   const UiMutationRequest& req) {
    if (action == psb::ParamAction::SoftwareReset) {
        return {psb::svc::ServiceCommandStatus::Rejected, false, false,
                "software reset is not permitted through UI API"};
    }
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendParamAction(
        accessPolicy(), makeMutatingContext(req), boardId, channelIndex, action);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setConfiguredTargetVoltage(
    const std::string& boardId,
    int channelIndex,
    int32_t raw,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setConfiguredTargetVoltage(
        accessPolicy(), makeMutatingContext(req), boardId, channelIndex, raw);
}

psb::svc::ServiceCommandResult InProcessUiBackend::sendOutputAction(const std::string& boardId,
                                                                    int channelIndex,
                                                                    psb::OutputAction action,
                                                                    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendOutputAction(
        accessPolicy(), makeMutatingContext(req), boardId, channelIndex, action);
}

psb::svc::ServiceCommandResult InProcessUiBackend::sendChannelFaultCommand(
    const std::string& boardId,
    int channelIndex,
    psb::ChannelFaultCommand command,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->sendChannelFaultCommand(
        accessPolicy(), makeMutatingContext(req), boardId, channelIndex, command);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setChannelRampConfig(
    const std::string& boardId,
    int channelIndex,
    uint32_t upStepRaw,
    uint16_t upInterval,
    uint32_t downStepRaw,
    uint16_t downInterval,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelRampConfig(accessPolicy(),
                                           makeMutatingContext(req),
                                           boardId,
                                           channelIndex,
                                           upStepRaw,
                                           upInterval,
                                           downStepRaw,
                                           downInterval);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setChannelCurrentProtection(
    const std::string& boardId,
    int channelIndex,
    psb::ProtectionMode mode,
    psb::OutputAction action,
    int32_t thresholdRaw,
    uint16_t safeBandPct,
    uint32_t derateStepRaw,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelCurrentProtection(accessPolicy(),
                                                  makeMutatingContext(req),
                                                  boardId,
                                                  channelIndex,
                                                  mode,
                                                  action,
                                                  thresholdRaw,
                                                  safeBandPct,
                                                  derateStepRaw);
}

psb::svc::ServiceCommandResult InProcessUiBackend::setChannelRecovery(
    const std::string& boardId,
    int channelIndex,
    psb::RecoveryPolicy recPolicy,
    uint16_t delay,
    uint16_t maxCount,
    uint16_t window,
    const UiMutationRequest& req) {
    if (!m_runtime) {
        return {psb::svc::ServiceCommandStatus::Failed, false, false, "backend not initialized"};
    }
    return m_runtime->setChannelRecovery(accessPolicy(),
                                         makeMutatingContext(req),
                                         boardId,
                                         channelIndex,
                                         recPolicy,
                                         delay,
                                         maxCount,
                                         window);
}

std::vector<psb::svc::AllOffItemResult> InProcessUiBackend::allOutputsOff(
    bool immediate,
    const std::string& boardId,
    const std::string& groupId,
    const psb::svc::ServiceRequestContext& ctx) {
    if (!m_runtime) {
        return {};
    }
    return m_runtime->allOutputsOff(accessPolicy(), ctx, immediate, boardId, groupId);
}

psb::store::SeriesResult InProcessUiBackend::querySeries(const std::string& boardId,
                                                         int ch,
                                                         int64_t fromMs,
                                                         int64_t toMs,
                                                         int maxBuckets) const {
    if (!m_store) {
        return {};
    }
    return m_store->querySeries(boardId, ch, fromMs, toMs, maxBuckets);
}

psb::store::HistogramResult InProcessUiBackend::queryHistogram(const std::string& boardId,
                                                               int ch,
                                                               int64_t fromMs,
                                                               int64_t toMs,
                                                               int binCount) const {
    if (!m_store) {
        return {};
    }
    return m_store->queryHistogram(boardId, ch, fromMs, toMs, binCount);
}

std::vector<psb::store::SearchEpisode> InProcessUiBackend::searchEpisodes(
    const std::string& boardId,
    int ch,
    const std::string& kind,
    int64_t fromMs,
    int64_t toMs,
    int iThresholdRaw,
    int vErrThresholdRaw,
    const std::string& textQuery,
    int limit) const {
    if (!m_store) {
        return {};
    }
    return m_store->searchEpisodes(
        boardId, ch, kind, fromMs, toMs, iThresholdRaw, vErrThresholdRaw, textQuery, limit);
}

std::vector<psb::store::StoredEvent> InProcessUiBackend::queryEvents(int64_t fromMs,
                                                                     int64_t toMs,
                                                                     int limit) const {
    if (!m_store) {
        return {};
    }
    return m_store->queryEvents(fromMs, toMs, limit);
}

psb::store::RetentionConfig InProcessUiBackend::getRetentionConfig() const {
    if (!m_store) {
        return {};
    }
    return m_store->getRetentionConfig();
}

psb::store::PruneResult InProcessUiBackend::lastPruneResult() const {
    if (!m_store) {
        return {};
    }
    return m_store->lastPruneResult();
}

bool InProcessUiBackend::setRetentionConfig(const psb::store::RetentionConfig& cfg,
                                            const UiMutationRequest& req,
                                            std::string& errorOut) {
    if (!m_store) {
        errorOut = "telemetry store not initialized";
        return false;
    }
    if (m_config.authRequired) {
        const auto auth = authStatus(req.apiKey, req.peerIsLocal);
        if (!auth.authenticated || !auth.canWrite) {
            errorOut = auth.authenticated ? "forbidden" : "unauthorized";
            return false;
        }
    }
    return m_store->setRetentionConfig(cfg, errorOut);
}

psb::store::PruneResult InProcessUiBackend::pruneStorageNow(const UiMutationRequest& req) {
    if (!m_store) {
        return {};
    }
    if (m_config.authRequired) {
        const auto auth = authStatus(req.apiKey, req.peerIsLocal);
        if (!auth.authenticated || !auth.canWrite) {
            return {};
        }
    }
    if (m_storeAttachment) {
        return m_storeAttachment->pruneNow();
    }
    return m_store->pruneOldData(nowEpochMs(), std::nullopt, std::nullopt, true);
}

UiInfluxConfig InProcessUiBackend::getInfluxConfig() const {
    std::lock_guard<std::mutex> lock(m_influxMutex);
    UiInfluxConfig out;
    out.editable = true;
    out.enabled = m_influxEnabled;
    out.url = m_influxConfig.url;
    out.org = m_influxConfig.org;
    out.bucket = m_influxConfig.bucket;
    out.hasToken = !m_influxConfig.token.empty();
    out.batchSize = m_influxConfig.batchSize;
    out.intervalMs = m_influxConfig.intervalMs;
    out.requestTimeoutSec = m_influxConfig.requestTimeoutSec;
    out.configPath = m_config.influxConfigPath;
    return out;
}

bool InProcessUiBackend::setInfluxConfig(const UiInfluxConfigUpdate& update,
                                         const UiMutationRequest& req,
                                         std::string& errorOut) {
    if (!m_store) {
        errorOut = "telemetry store not initialized";
        return false;
    }
    if (m_config.authRequired) {
        const auto auth = authStatus(req.apiKey, req.peerIsLocal);
        if (!auth.authenticated || !auth.canWrite) {
            errorOut = auth.authenticated ? "forbidden" : "unauthorized";
            return false;
        }
    }

    const std::string nextUrl = trimSpaces(update.url);
    const std::string nextOrg = trimSpaces(update.org);
    const std::string nextBucket = trimSpaces(update.bucket);
    if (update.enabled) {
        if (nextUrl.empty()) {
            errorOut = "InfluxDB URL is required when telemetry push is enabled";
            return false;
        }
        if (nextOrg.empty() || nextBucket.empty()) {
            errorOut = "InfluxDB org and bucket are required when telemetry push is enabled";
            return false;
        }
    }

    psb::store::InfluxSinkConfig nextCfg;
    std::string configPathCopy;
    {
        std::lock_guard<std::mutex> lock(m_influxMutex);
        nextCfg = m_influxConfig;
        configPathCopy = m_config.influxConfigPath;
    }

    nextCfg.url = nextUrl;
    if (!nextOrg.empty()) {
        nextCfg.org = nextOrg;
    }
    if (!nextBucket.empty()) {
        nextCfg.bucket = nextBucket;
    }
    if (update.updateToken) {
        nextCfg.token = update.token;
    }
    nextCfg.batchSize = std::clamp(update.batchSize, 1, 10000);
    nextCfg.intervalMs = std::clamp(update.intervalMs, 50, 300000);
    nextCfg.requestTimeoutSec = std::clamp(update.requestTimeoutSec, 1.0, 60.0);

    if (update.persist && !configPathCopy.empty()) {
        psb::svc::ServiceInfluxConfig fileCfg;
        fileCfg.enabled = update.enabled;
        fileCfg.url = nextCfg.url;
        fileCfg.org = nextCfg.org;
        fileCfg.bucket = nextCfg.bucket;
        fileCfg.token = nextCfg.token;
        fileCfg.batchSize = nextCfg.batchSize;
        fileCfg.intervalMs = nextCfg.intervalMs;
        fileCfg.requestTimeoutSec =
            std::max(1, static_cast<int>(std::lround(nextCfg.requestTimeoutSec)));
        if (!fileCfg.save(configPathCopy, &errorOut)) {
            return false;
        }
    }

    std::shared_ptr<psb::store::InfluxPushSink> newSink;
    if (update.enabled && !nextCfg.url.empty()) {
        newSink = std::make_shared<psb::store::InfluxPushSink>(*m_store, nextCfg);
    }

    std::shared_ptr<psb::store::InfluxPushSink> oldSink;
    {
        std::lock_guard<std::mutex> lock(m_influxMutex);
        oldSink = std::move(m_influxSink);
        m_influxEnabled = update.enabled;
        m_influxConfig = nextCfg;
        m_config.influxEnabled = update.enabled;
        m_config.influx = nextCfg;
        m_influxSink = newSink;
    }

    if (m_storeAttachment) {
        m_storeAttachment->setSink(newSink, nextCfg.sinkName);
    }
    if (oldSink) {
        oldSink->stop();
    }
    if (m_started && newSink) {
        newSink->start();
    }
    return true;
}

std::string InProcessUiBackend::exportCsv(const std::string& boardId,
                                          int ch,
                                          int64_t fromMs,
                                          int64_t toMs) const {
    if (!m_store) {
        return {};
    }
    return m_store->exportCsv(boardId, ch, fromMs, toMs);
}

bool InProcessUiBackend::exportSqliteSnapshot(std::string& bytesOut, std::string& errorOut) {
    bytesOut.clear();
    if (!m_store || !m_store->isOpen()) {
        errorOut = "telemetry store not initialized";
        return false;
    }

    const std::string tmpPath = makeUniqueTempPath("psb_ui_export", ".sqlite");
    if (!m_store->createSnapshotBackup(tmpPath, errorOut)) {
        std::error_code ec;
        std::filesystem::remove(tmpPath, ec);
        return false;
    }

    {
        std::ifstream ifs(tmpPath, std::ios::binary);
        if (!ifs) {
            std::error_code ec;
            std::filesystem::remove(tmpPath, ec);
            errorOut = "failed to read SQLite snapshot backup";
            return false;
        }
        std::ostringstream oss;
        oss << ifs.rdbuf();
        bytesOut = oss.str();
    }

    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    return true;
}

std::string InProcessUiBackend::formatMetrics() const {
    const auto snap = snapshot();
    const auto influx = influxStatus();
    const int64_t totalSamples = m_store ? m_store->totalSampleCount() : 0;
    const int64_t dbBytes = m_store ? m_store->dbFileSizeBytes() : 0;
    return psb::store::formatOpenMetrics(snap, influx, totalSamples, dbBytes);
}

} // namespace psb::ui
