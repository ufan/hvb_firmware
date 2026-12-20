// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_server.h"

#include "grpc_mapping.h"
#include "influx_push_sink.h"
#include "psb_service.grpc.pb.h"
#include "service_api.h"
#include "telemetry_store.h"

#include <grpcpp/grpcpp.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace psb::svc {

namespace {

std::atomic<uint64_t> g_backupCounter{1};

bool readFileContents(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return !out.empty();
}

bool isLeasePreconditionFailure(const std::string& message) {
    return message == "lease precondition failed" ||
           message == "write lease required" ||
           message == "lease held by another operator";
}

grpc::Status writeCommandResponse(const ServiceCommandResult& result,
                                  psb::service::v1::ServiceCommandResponse* response) {
    switch (result.status) {
    case ServiceCommandStatus::Completed:
        response->set_status(psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED);
        response->set_accepted(result.accepted);
        response->set_completed(result.completed);
        response->set_message(result.message);
        return grpc::Status::OK;
    case ServiceCommandStatus::Rejected:
        if (isLeasePreconditionFailure(result.message)) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, result.message);
        }
        return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, result.message);
    case ServiceCommandStatus::NotFound:
        return grpc::Status(grpc::StatusCode::NOT_FOUND, result.message);
    case ServiceCommandStatus::Failed:
        return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, result.message);
    }
    return grpc::Status(grpc::StatusCode::UNKNOWN, "unknown command status");
}

std::string metadataValue(const grpc::ServerContext* context, const std::string& key) {
    if (!context) {
        return {};
    }
    const auto& metadata = context->client_metadata();
    const auto found = metadata.find(key);
    if (found == metadata.end()) {
        return {};
    }
    return std::string(found->second.data(), found->second.length());
}

std::vector<std::string> metadataValues(const grpc::ServerContext* context,
                                        const std::string& key) {
    std::vector<std::string> out;
    if (!context) {
        return out;
    }
    const auto& metadata = context->client_metadata();
    const auto range = metadata.equal_range(key);
    for (auto it = range.first; it != range.second; ++it) {
        out.emplace_back(it->second.data(), it->second.length());
    }
    return out;
}

ServiceRequestContext requestFromGatewayMetadata(const grpc::ServerContext* context,
                                                 bool requiresWrite) {
    ServiceRequestContext request{ServiceClientLocation::Remote,
                                  requiresWrite ? ServiceOperationKind::MutatingCommand
                                                : ServiceOperationKind::ReadSnapshot,
                                  context ? context->peer() : ""};
    request.clientKind = "gateway";
    request.operatorId = metadataValue(context, "x-psb-operator-id");
    request.operatorDisplayName = metadataValue(context, "x-psb-operator-display-name");
    request.credentialType = metadataValue(context, "x-psb-credential-type");
    request.roles = metadataValues(context, "x-psb-operator-role");
    request.expectedLeaseId = metadataValue(context, "x-psb-expected-lease-id");
    request.clientIdentity = "gateway:" + request.operatorId;
    return request;
}

ServiceRequestContext leaseRequestFromOperator(const psb::service::v1::OperatorContext& op) {
    ServiceRequestContext request{ServiceClientLocation::Remote,
                                  ServiceOperationKind::MutatingCommand,
                                  "gateway:" + op.operator_id()};
    request.clientKind = op.client_kind().empty() ? "gateway" : op.client_kind();
    request.operatorId = op.operator_id();
    request.operatorDisplayName = op.display_name();
    request.credentialType = op.credential_type();
    request.roles.assign(op.roles().begin(), op.roles().end());
    return request;
}

void mapLeaseDecision(const WriteLeaseDecision& decision,
                      psb::service::v1::WriteLeaseResponse* response) {
    *response = grpcmap::toProto(decision.state,
                                 decision.allowed,
                                 decision.allowed ? std::string{} : decision.reason);
}

class PsbServiceImpl final : public psb::service::v1::PsbService::Service {
public:
    PsbServiceImpl(ServiceRuntime& runtime, GrpcServerConfig config)
        : m_runtime(runtime),
          m_config(std::move(config)),
          m_store(m_config.store),
          m_influxSink(m_config.influxSink) {}

    void setStore(psb::store::TelemetryStore* store) {
        m_store.store(store, std::memory_order_release);
    }

    void setInfluxSink(psb::store::InfluxPushSink* influxSink) {
        m_influxSink.store(influxSink, std::memory_order_release);
    }

    void requestStop() {
        m_stopping.store(true, std::memory_order_relaxed);
        m_runtime.events().notifyAll();
    }

    void resetStop() { m_stopping.store(false, std::memory_order_relaxed); }

    grpc::Status Health(grpc::ServerContext* context,
                        const psb::service::v1::HealthRequest*,
                        psb::service::v1::HealthResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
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
        const auto version = serviceApiVersion();
        response->set_service_api_version(formatServiceApiVersion());
        response->set_service_api_major(version.major);
        response->set_service_api_minor(version.minor);
        response->set_service_api_patch(version.patch);
        response->set_service_api_experimental(version.stability == ServiceApiStability::Experimental);
        response->set_daemon_version(m_config.daemonVersion);
        response->set_instance_id(snapshot.serviceInstanceId);
        if (snapshot.startedAt != std::chrono::system_clock::time_point{}) {
            response->set_started_at_unix_ms(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    snapshot.startedAt.time_since_epoch())
                    .count());
        }
        return grpc::Status::OK;
    }

    grpc::Status GetAuthStatus(grpc::ServerContext* context,
                               const psb::service::v1::GetAuthStatusRequest*,
                               psb::service::v1::GetAuthStatusResponse* response) override {
        const std::string peer = context ? context->peer() : std::string();
        const bool isUnixPeer = (peer.rfind("unix:", 0) == 0);
        const std::string apiKey = metadataValue(context, "x-psb-api-key");

        response->set_peer_is_local(isUnixPeer);
        response->set_allow_local_mutations(m_config.accessPolicy.allowLocalMutatingOperations);
        response->set_allow_remote_mutations(m_config.accessPolicy.allowRemoteMutatingOperations);

        if (isUnixPeer && !m_config.requireLocalAuth && apiKey.empty()) {
            response->set_require_api_key(false);
            response->set_authenticated(true);
            auto* id = response->mutable_identity();
            id->set_id("local-uds");
            id->set_display_name("Local Unix Peer");
            id->set_credential_type("shared");
            id->add_roles("operator");
            id->add_roles("admin");
            id->set_can_read(true);
            id->set_can_write(m_config.accessPolicy.allowLocalMutatingOperations);
            id->set_can_force_lease(true);
            return grpc::Status::OK;
        }

        const OperatorAuthResult auth = authenticateApiKey(m_config.authPolicy, apiKey);
        response->set_require_api_key(m_config.authPolicy.requireApiKey);
        response->set_authenticated(auth.authenticated);
        response->set_reason(auth.reason);
        if (auth.authenticated) {
            auto* id = response->mutable_identity();
            id->set_id(auth.identity.id);
            id->set_display_name(auth.identity.displayName);
            id->set_credential_type(toString(auth.identity.credentialType));
            for (const auto role : auth.identity.roles) {
                id->add_roles(toString(role));
            }
            id->set_can_read(canRead(auth.identity));
            id->set_can_write(canWrite(auth.identity));
            id->set_can_force_lease(canForceLease(auth.identity));
        }
        return grpc::Status::OK;
    }

    grpc::Status GetTopology(grpc::ServerContext* context,
                             const psb::service::v1::GetTopologyRequest*,
                             psb::service::v1::TopologySnapshot* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        *response = grpcmap::toProto(m_runtime.snapshot().topology);
        return grpc::Status::OK;
    }

    grpc::Status GetSnapshot(grpc::ServerContext* context,
                             const psb::service::v1::GetSnapshotRequest*,
                             psb::service::v1::ServiceSnapshot* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        *response = grpcmap::toProto(m_runtime.snapshot());
        return grpc::Status::OK;
    }

    grpc::Status GetBoard(grpc::ServerContext* context,
                          const psb::service::v1::GetBoardRequest* request,
                          psb::service::v1::BoardSnapshot* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto snapshot = m_runtime.snapshot();
        for (const auto& board : snapshot.boards) {
            if (board.boardId == request->board_id()) {
                *response = grpcmap::toProto(board);
                for (const auto& tb : snapshot.topology.boards) {
                    if (tb.boardId == board.boardId) {
                        response->set_bus_name(tb.busName);
                        for (const auto& alias : tb.channelNames) {
                            response->add_channel_aliases(alias);
                        }
                        break;
                    }
                }
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "board not found");
    }

    grpc::Status GetGroup(grpc::ServerContext* context,
                          const psb::service::v1::GetGroupRequest* request,
                          psb::service::v1::GroupSnapshot* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto snapshot = m_runtime.snapshot();
        for (const auto& group : snapshot.topology.groups) {
            if (group.groupId == request->group_id()) {
                *response = grpcmap::toProto(group, snapshot);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "group not found");
    }

    grpc::Status GetEvents(grpc::ServerContext* context,
                           const psb::service::v1::GetEventsRequest* request,
                           psb::service::v1::GetEventsResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto replay = m_runtime.events().replayAfter(request->after_sequence());
        if (replay.status == EventReplayStatus::OutOfRange) {
            return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
        }
        const size_t limit = static_cast<size_t>(request->limit());
        const size_t count = (limit > 0 && replay.events.size() > limit) ? limit : replay.events.size();
        for (size_t i = 0; i < count; ++i) {
            *response->add_events() = grpcmap::toProto(replay.events[i]);
        }
        response->set_latest_sequence(m_runtime.events().latestSequence());
        return grpc::Status::OK;
    }

    grpc::Status SubscribeEvents(grpc::ServerContext* context,
                                 const psb::service::v1::SubscribeEventsRequest* request,
                                 grpc::ServerWriter<psb::service::v1::ServiceEvent>* writer) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }

        auto replay = m_runtime.events().replayAfter(request->after_sequence());
        if (replay.status == EventReplayStatus::OutOfRange) {
            return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
        }

        uint64_t last = request->after_sequence();
        for (const auto& event : replay.events) {
            if (!writer->Write(grpcmap::toProto(event))) {
                return grpc::Status::OK;
            }
            last = event.sequence;
        }

        const auto stopRequested = [this, context]() {
            return m_stopping.load(std::memory_order_relaxed) || (context && context->IsCancelled());
        };

        while (!stopRequested()) {
            auto newer = m_runtime.events().waitForEventsAfter(
                last, std::chrono::milliseconds(200), stopRequested);
            if (newer.status == EventReplayStatus::OutOfRange) {
                return grpc::Status(grpc::StatusCode::OUT_OF_RANGE, "event sequence no longer retained");
            }
            for (const auto& event : newer.events) {
                if (!writer->Write(grpcmap::toProto(event))) {
                    return grpc::Status::OK;
                }
                last = event.sequence;
            }
        }
        return grpc::Status::OK;
    }

    grpc::Status GetWriteLease(grpc::ServerContext* context,
                               const psb::service::v1::GetWriteLeaseRequest*,
                               psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        *response = grpcmap::toProto(m_runtime.writeLeaseStatus(), true);
        return grpc::Status::OK;
    }

    grpc::Status AcquireWriteLease(grpc::ServerContext* context,
                                   const psb::service::v1::AcquireWriteLeaseRequest* request,
                                   psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, false, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        const auto decision = m_runtime.acquireWriteLease(
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx),
            request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status RenewWriteLease(grpc::ServerContext* context,
                                 const psb::service::v1::RenewWriteLeaseRequest* request,
                                 psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, false, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        auto svcRequest =
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx);
        svcRequest.expectedLeaseId = request->expected_lease_id();
        const auto decision = m_runtime.renewWriteLease(svcRequest, request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ReleaseWriteLease(grpc::ServerContext* context,
                                   const psb::service::v1::ReleaseWriteLeaseRequest* request,
                                   psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, false, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        const auto decision = m_runtime.releaseWriteLease(
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx));
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status CloseWriteLeaseParticipant(
        grpc::ServerContext* context,
        const psb::service::v1::CloseWriteLeaseParticipantRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, false, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        const auto decision = m_runtime.closeWriteLeaseParticipant(
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx),
            request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ForceReleaseWriteLease(
        grpc::ServerContext* context,
        const psb::service::v1::ForceReleaseWriteLeaseRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, true, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        const auto decision = m_runtime.forceReleaseWriteLease(
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx),
            request->reason());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ForceAcquireWriteLease(
        grpc::ServerContext* context,
        const psb::service::v1::ForceAcquireWriteLeaseRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        ServiceRequestContext authCtx;
        bool allowGatewayDelegation = false;
        if (const auto st = authorizeCall(context, true, true, authCtx, &allowGatewayDelegation);
            !st.ok()) {
            return st;
        }
        const auto decision = m_runtime.forceAcquireWriteLease(
            resolveLeaseRequest(allowGatewayDelegation, request->operator_(), authCtx),
            request->reason());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ListSerialPorts(grpc::ServerContext* context,
                                 const psb::service::v1::ListSerialPortsRequest*,
                                 psb::service::v1::ListSerialPortsResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        for (const auto& entry : m_runtime.listSerialPorts()) {
            auto* out = response->add_ports();
            out->set_port(entry.port);
            out->set_in_use(entry.inUse);
            out->set_bus_name(entry.busName);
            out->set_baud_rate(entry.baudRate);
        }
        for (int baud : ServiceRuntime::availableBaudRates()) {
            response->add_available_baud_rates(baud);
        }
        return grpc::Status::OK;
    }

    grpc::Status ScanSerialPort(grpc::ServerContext* context,
                                const psb::service::v1::ScanSerialPortRequest* request,
                                psb::service::v1::ScanSerialPortResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto scan = m_runtime.scanSerialPort(m_config.accessPolicy,
                                                   reqCtx,
                                                   request->port(),
                                                   request->baud_rate(),
                                                   request->start_slave_id(),
                                                   request->end_slave_id());
        response->set_ok(scan.ok);
        response->set_error(scan.error);
        for (const auto& d : scan.discovered) {
            auto* out = response->add_discovered();
            out->set_slave_id(d.slaveId);
            out->set_variant_id(d.variantId);
            out->set_variant_name(d.variantName);
            out->set_hw_revision(d.hwRevision);
            out->set_hw_revision_label(d.hwRevisionLabel);
            out->set_fw_version(d.fwVersion);
            out->set_supported_channels(d.supportedChannels);
        }
        return grpc::Status::OK;
    }

    grpc::Status DisconnectBoard(grpc::ServerContext* context,
                                 const psb::service::v1::DisconnectBoardRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.disconnectBoard(m_config.accessPolicy, reqCtx, request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status ConnectBoard(grpc::ServerContext* context,
                              const psb::service::v1::ConnectBoardRequest* request,
                              psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.connectBoard(m_config.accessPolicy, reqCtx, request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status ReconnectBoard(grpc::ServerContext* context,
                                const psb::service::v1::ReconnectBoardRequest* request,
                                psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.reconnectBoard(m_config.accessPolicy, reqCtx, request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status SetOperatingMode(grpc::ServerContext* context,
                                  const psb::service::v1::SetOperatingModeRequest* request,
                                  psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto mode = grpcmap::fromProto(request->mode());
        const auto result = m_runtime.setOperatingMode(m_config.accessPolicy,
                                                       reqCtx,
                                                       request->board_id(),
                                                       mode.value_or(psb::OpMode::Normal));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetStartupChannelPolicy(
        grpc::ServerContext* context,
        const psb::service::v1::SetStartupChannelPolicyRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (request->startup_policy() > std::numeric_limits<uint16_t>::max()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "startup_policy must fit uint16");
        }
        const auto result = m_runtime.setStartupChannelPolicy(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            static_cast<uint16_t>(request->startup_policy()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetExtEnvPollInterval(grpc::ServerContext* context,
                                       const psb::service::v1::SetExtEnvPollIntervalRequest* request,
                                       psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (request->interval_sec() > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "ext env poll interval must be 0..3600 seconds");
        }
        const auto result = m_runtime.setExtEnvPollInterval(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            static_cast<uint16_t>(request->interval_sec()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetConfiguredTargetVoltage(
        grpc::ServerContext* context,
        const psb::service::v1::SetConfiguredTargetVoltageRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.setConfiguredTargetVoltage(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            request->channel_index(),
            request->target_voltage_raw());
        return writeCommandResponse(result, response);
    }

    grpc::Status SendOutputAction(grpc::ServerContext* context,
                                  const psb::service::v1::SendOutputActionRequest* request,
                                  psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto action = grpcmap::fromProtoCommand(request->action());
        if (!action.has_value() || !psb::isValidOutputAction(*action, psb::ActionContext::Host)) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "invalid output action for host context");
        }
        const auto result = m_runtime.sendOutputAction(
            m_config.accessPolicy, reqCtx, request->board_id(), request->channel_index(), *action);
        return writeCommandResponse(result, response);
    }

    grpc::Status SendChannelFaultCommand(
        grpc::ServerContext* context,
        const psb::service::v1::SendChannelFaultCommandRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto command = grpcmap::fromProto(request->command());
        if (command == psb::ChannelFaultCommand::None) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "fault command must be active or history");
        }
        const auto result = m_runtime.sendChannelFaultCommand(
            m_config.accessPolicy, reqCtx, request->board_id(), request->channel_index(), command);
        return writeCommandResponse(result, response);
    }

    grpc::Status SendParamAction(grpc::ServerContext* context,
                                 const psb::service::v1::SendParamActionRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        psb::ParamAction action = psb::ParamAction::None;
        switch (request->action()) {
        case psb::service::v1::PARAM_ACTION_SAVE:
            action = psb::ParamAction::Save;
            break;
        case psb::service::v1::PARAM_ACTION_LOAD:
            action = psb::ParamAction::Load;
            break;
        case psb::service::v1::PARAM_ACTION_FACTORY_RESET:
            action = psb::ParamAction::FactoryReset;
            break;
        default:
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "param action must be save, load, or factory-reset");
        }

        std::optional<int> channelIndex;
        if (request->scope() == psb::service::v1::PARAM_SCOPE_CHANNEL) {
            channelIndex = request->channel_index();
        } else if (request->scope() != psb::service::v1::PARAM_SCOPE_SYSTEM) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "param scope must be system or channel");
        }

        const auto result = m_runtime.sendParamAction(
            m_config.accessPolicy, reqCtx, request->board_id(), channelIndex, action);
        return writeCommandResponse(result, response);
    }

    grpc::Status SetChannelRampConfig(
        grpc::ServerContext* context,
        const psb::service::v1::SetChannelRampConfigRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (request->up_interval() > std::numeric_limits<uint16_t>::max() ||
            request->down_interval() > std::numeric_limits<uint16_t>::max()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "ramp interval values must fit uint16");
        }
        const auto result = m_runtime.setChannelRampConfig(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            request->channel_index(),
            request->up_step_raw(),
            static_cast<uint16_t>(request->up_interval()),
            request->down_step_raw(),
            static_cast<uint16_t>(request->down_interval()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetChannelCurrentProtection(
        grpc::ServerContext* context,
        const psb::service::v1::SetChannelCurrentProtectionRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (request->safe_band_pct() > std::numeric_limits<uint16_t>::max()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "current protection values out of range");
        }
        const auto result = m_runtime.setChannelCurrentProtection(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            request->channel_index(),
            grpcmap::fromProto(request->mode()),
            grpcmap::fromProtoConfig(request->output_action()),
            request->threshold_raw(),
            static_cast<uint16_t>(request->safe_band_pct()),
            request->derate_step_raw());
        return writeCommandResponse(result, response);
    }

    grpc::Status SetChannelRecovery(
        grpc::ServerContext* context,
        const psb::service::v1::SetChannelRecoveryRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (request->auto_retry_delay() > std::numeric_limits<uint16_t>::max() ||
            request->auto_retry_max_count() > std::numeric_limits<uint16_t>::max() ||
            request->auto_retry_window() > std::numeric_limits<uint16_t>::max()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "recovery parameters must fit uint16");
        }
        const auto result = m_runtime.setChannelRecovery(
            m_config.accessPolicy,
            reqCtx,
            request->board_id(),
            request->channel_index(),
            grpcmap::fromProto(request->policy()),
            static_cast<uint16_t>(request->auto_retry_delay()),
            static_cast<uint16_t>(request->auto_retry_max_count()),
            static_cast<uint16_t>(request->auto_retry_window()));
        return writeCommandResponse(result, response);
    }

    grpc::Status AllOutputsOff(grpc::ServerContext* context,
                               const psb::service::v1::AllOutputsOffRequest* request,
                               psb::service::v1::AllOutputsOffResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        // Lease-exempt safety path: clear any expectedLeaseId and let ServiceRuntime
        // execute without consulting WriteLease ownership.
        reqCtx.expectedLeaseId.clear();
        const auto items = m_runtime.allOutputsOff(m_config.accessPolicy,
                                                   reqCtx,
                                                   request->immediate(),
                                                   request->board_id_filter(),
                                                   request->group_id_filter());
        bool allOk = true;
        for (const auto& item : items) {
            auto* out = response->add_items();
            out->set_board_id(item.boardId);
            out->set_channel_index(item.channelIndex);
            *out->mutable_result() = grpcmap::toProto(item.result);
            if (!item.result.completed) {
                allOk = false;
            }
        }
        response->set_all_ok(allOk);
        return grpc::Status::OK;
    }

    grpc::Status ReplaceTopology(grpc::ServerContext* context,
                                 const psb::service::v1::ReplaceTopologyRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.replaceTopology(m_config.accessPolicy,
                                                      reqCtx,
                                                      grpcmap::fromProto(request->topology()),
                                                      request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status ReplaceTopologyToml(
        grpc::ServerContext* context,
        const psb::service::v1::ReplaceTopologyTomlRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        std::string parseErr;
        auto loaded = TopologyConfig::parseToml(request->toml(), &parseErr);
        if (!loaded.has_value()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                parseErr.empty() ? "invalid topology TOML" : parseErr);
        }
        const auto result =
            m_runtime.replaceTopology(m_config.accessPolicy, reqCtx, std::move(*loaded), request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status ExportTopologyToml(
        grpc::ServerContext* context,
        const psb::service::v1::ExportTopologyTomlRequest*,
        psb::service::v1::ExportTopologyTomlResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto snap = m_runtime.snapshot();
        const auto topo = m_runtime.topologyConfig();
        response->set_toml(topo.toTomlString());
        response->set_topology_path(snap.topologyPath);
        response->set_revision(snap.topologyRevision);
        return grpc::Status::OK;
    }

    grpc::Status RenameBoard(grpc::ServerContext* context,
                             const psb::service::v1::RenameBoardRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (auto* store = m_store.load(std::memory_order_acquire);
            store != nullptr && store->isOpen() &&
            request->previous_board_id() != request->next_board_id()) {
            std::string storeErr;
            if (!store->canRenameBoard(request->previous_board_id(),
                                       request->next_board_id(),
                                       storeErr)) {
                return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                    storeErr.empty() ? "store cannot rename board" : storeErr);
            }
        }
        const auto result = m_runtime.renameBoard(m_config.accessPolicy,
                                                  reqCtx,
                                                  request->previous_board_id(),
                                                  request->next_board_id(),
                                                  request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status SetBoardChannelAliases(
        grpc::ServerContext* context,
        const psb::service::v1::SetBoardChannelAliasesRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        std::vector<std::string> aliases(request->channel_aliases().begin(),
                                         request->channel_aliases().end());
        const auto result = m_runtime.setBoardChannelAliases(
            m_config.accessPolicy, reqCtx, request->board_id(), aliases, request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RenameGroup(grpc::ServerContext* context,
                             const psb::service::v1::RenameGroupRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.renameGroup(m_config.accessPolicy,
                                                  reqCtx,
                                                  request->previous_group_id(),
                                                  request->next_group_id(),
                                                  request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RenameGroupChannel(
        grpc::ServerContext* context,
        const psb::service::v1::RenameGroupChannelRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.renameGroupChannel(m_config.accessPolicy,
                                                         reqCtx,
                                                         request->group_id(),
                                                         request->previous_alias(),
                                                         request->next_alias(),
                                                         request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status AddGroup(grpc::ServerContext* context,
                          const psb::service::v1::AddGroupRequest* request,
                          psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.addGroup(
            m_config.accessPolicy, reqCtx, request->group_id(), request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status AddGroupChannel(grpc::ServerContext* context,
                                 const psb::service::v1::AddGroupChannelRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.addGroupChannel(m_config.accessPolicy,
                                                      reqCtx,
                                                      request->group_id(),
                                                      request->board_id(),
                                                      request->channel_index(),
                                                      request->alias(),
                                                      request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RemoveBoard(grpc::ServerContext* context,
                             const psb::service::v1::RemoveBoardRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.removeBoard(
            m_config.accessPolicy, reqCtx, request->board_id(), request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status AddBoard(grpc::ServerContext* context,
                          const psb::service::v1::AddBoardRequest* request,
                          psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.addBoard(m_config.accessPolicy,
                                               reqCtx,
                                               request->bus_name(),
                                               request->port(),
                                               request->baud_rate(),
                                               request->slave_id(),
                                               request->board_id(),
                                               request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RemoveGroup(grpc::ServerContext* context,
                             const psb::service::v1::RemoveGroupRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.removeGroup(
            m_config.accessPolicy, reqCtx, request->group_id(), request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RemoveGroupChannel(
        grpc::ServerContext* context,
        const psb::service::v1::RemoveGroupChannelRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.removeGroupChannel(m_config.accessPolicy,
                                                         reqCtx,
                                                         request->group_id(),
                                                         request->alias(),
                                                         request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status SaveTopology(grpc::ServerContext* context,
                              const psb::service::v1::SaveTopologyRequest*,
                              psb::service::v1::ServiceCommandResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        const auto result = m_runtime.saveTopology(m_config.accessPolicy, reqCtx);
        return writeCommandResponse(result, response);
    }

    grpc::Status GetStorageHealth(
        grpc::ServerContext* context,
        const psb::service::v1::GetStorageHealthRequest*,
        psb::service::v1::GetStorageHealthResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        if (auto* sink = m_influxSink.load(std::memory_order_acquire)) {
            *response->mutable_influx() = grpcmap::toProto(sink->status());
        }
        if (auto* store = m_store.load(std::memory_order_acquire); store != nullptr && store->isOpen()) {
            response->set_store_enabled(true);
            response->set_sample_count(store->totalSampleCount());
            response->set_db_size_bytes(store->dbFileSizeBytes());
            *response->mutable_retention() = grpcmap::toProto(store->getRetentionConfig());
            *response->mutable_last_prune() = grpcmap::toProto(store->lastPruneResult());
        } else {
            response->set_store_enabled(false);
        }
        return grpc::Status::OK;
    }

    grpc::Status QuerySeries(grpc::ServerContext* context,
                             const psb::service::v1::QuerySeriesRequest* request,
                             psb::service::v1::QuerySeriesResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            response->set_board_id(request->board_id());
            response->set_ch(request->ch());
            return grpc::Status::OK;
        }
        *response = grpcmap::toProto(store->querySeries(
            request->board_id(),
            request->ch(),
            request->from_ms(),
            request->to_ms(),
            request->max_buckets() > 0 ? request->max_buckets() : 1000));
        return grpc::Status::OK;
    }

    grpc::Status QueryHistogram(grpc::ServerContext* context,
                                const psb::service::v1::QueryHistogramRequest* request,
                                psb::service::v1::QueryHistogramResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            response->set_board_id(request->board_id());
            response->set_ch(request->ch());
            return grpc::Status::OK;
        }
        *response = grpcmap::toProto(store->queryHistogram(
            request->board_id(),
            request->ch(),
            request->from_ms(),
            request->to_ms(),
            request->bin_count() > 0 ? request->bin_count() : 40));
        return grpc::Status::OK;
    }

    grpc::Status SearchEpisodes(grpc::ServerContext* context,
                                const psb::service::v1::SearchEpisodesRequest* request,
                                psb::service::v1::SearchEpisodesResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            return grpc::Status::OK;
        }
        const auto eps = store->searchEpisodes(
            request->board_id(),
            request->ch(),
            request->kind(),
            request->from_ms(),
            request->to_ms(),
            request->i_threshold_raw() > 0 ? request->i_threshold_raw() : 50,
            request->v_err_threshold_raw() > 0 ? request->v_err_threshold_raw() : 20,
            request->text_query(),
            request->limit() > 0 ? request->limit() : 100);
        for (const auto& ep : eps) {
            *response->add_episodes() = grpcmap::toProto(ep);
        }
        return grpc::Status::OK;
    }

    grpc::Status QueryStoredEvents(
        grpc::ServerContext* context,
        const psb::service::v1::QueryStoredEventsRequest* request,
        psb::service::v1::QueryStoredEventsResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            return grpc::Status::OK;
        }
        const auto events = store->queryEvents(
            request->from_ms(),
            request->to_ms(),
            request->limit() > 0 ? request->limit() : 200);
        for (const auto& ev : events) {
            *response->add_events() = grpcmap::toProto(ev);
        }
        return grpc::Status::OK;
    }

    grpc::Status GetRetentionPolicy(
        grpc::ServerContext* context,
        const psb::service::v1::GetRetentionPolicyRequest*,
        psb::service::v1::RetentionPolicy* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            *response = grpcmap::toProto(psb::store::RetentionConfig{});
            return grpc::Status::OK;
        }
        *response = grpcmap::toProto(store->getRetentionConfig());
        return grpc::Status::OK;
    }

    grpc::Status SetRetentionPolicy(
        grpc::ServerContext* context,
        const psb::service::v1::SetRetentionPolicyRequest* request,
        psb::service::v1::RetentionPolicyResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (const auto st = checkStoreMutationAllowed(reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            response->set_ok(false);
            response->set_error("telemetry store not configured");
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "telemetry store not configured");
        }
        const auto next = grpcmap::fromProto(request->policy());
        std::string err;
        const bool ok = store->setRetentionConfig(next, err);
        response->set_ok(ok);
        response->set_error(ok ? std::string{} : err);
        *response->mutable_policy() = grpcmap::toProto(store->getRetentionConfig());
        return grpc::Status::OK;
    }

    grpc::Status PruneStorage(
        grpc::ServerContext* context,
        const psb::service::v1::PruneStorageRequest* request,
        psb::service::v1::PruneStorageResponse* response) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, true, false, reqCtx); !st.ok()) {
            return st;
        }
        if (const auto st = checkStoreMutationAllowed(reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            response->set_ok(false);
            response->set_error("telemetry store not configured");
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "telemetry store not configured");
        }
        const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        std::optional<int64_t> maxChId;
        std::optional<int64_t> maxBdId;
        if (auto* sink = m_influxSink.load(std::memory_order_acquire);
            sink != nullptr && sink->status().enabled) {
            const auto cur = store->getSinkCursor("influxdb_v2");
            maxChId = cur.lastSampleId;
            maxBdId = cur.lastBoardSampleId;
        }
        const auto prune = store->pruneOldData(nowMs, maxChId, maxBdId, request->compact());
        *response = grpcmap::toProto(prune, true);
        return grpc::Status::OK;
    }

    grpc::Status ExportCsv(grpc::ServerContext* context,
                           const psb::service::v1::ExportCsvRequest* request,
                           grpc::ServerWriter<psb::service::v1::ExportChunk>* writer) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "telemetry store not configured");
        }
        const std::string csv = store->exportCsv(
            request->board_id(), request->ch(), request->from_ms(), request->to_ms());
        return streamStringChunks(csv, writer);
    }

    grpc::Status ExportSqliteBackup(
        grpc::ServerContext* context,
        const psb::service::v1::ExportSqliteBackupRequest*,
        grpc::ServerWriter<psb::service::v1::ExportChunk>* writer) override {
        ServiceRequestContext reqCtx;
        if (const auto st = authorizeCall(context, false, false, reqCtx); !st.ok()) {
            return st;
        }
        auto* store = m_store.load(std::memory_order_acquire);
        if (!store || !store->isOpen()) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "telemetry store not configured");
        }
        const uint64_t seq = g_backupCounter.fetch_add(1, std::memory_order_relaxed);
        std::string dirTemplate =
            (std::filesystem::temp_directory_path() / "psb_grpc_backup_XXXXXX").string();
        std::vector<char> tmplBuf(dirTemplate.begin(), dirTemplate.end());
        tmplBuf.push_back('\0');
        char* createdDir = ::mkdtemp(tmplBuf.data());
        if (!createdDir) {
            return grpc::Status(grpc::StatusCode::INTERNAL,
                                "failed to create private backup temp directory");
        }
        const std::filesystem::path tmpDir(createdDir);
        (void)::chmod(tmpDir.c_str(), 0700);
        const std::filesystem::path tmpPath =
            tmpDir / ("backup_" + std::to_string(seq) + ".sqlite");
        struct TempCleanup {
            std::filesystem::path dir;
            std::filesystem::path path;
            ~TempCleanup() {
                std::error_code ec;
                std::filesystem::remove(path, ec);
                std::filesystem::remove(dir, ec);
            }
        } cleanup{tmpDir, tmpPath};

        std::string err;
        if (!store->createSnapshotBackup(tmpPath.string(), err)) {
            return grpc::Status(grpc::StatusCode::INTERNAL,
                                err.empty() ? "sqlite snapshot backup failed" : err);
        }
        (void)::chmod(tmpPath.c_str(), 0600);

        std::ifstream in(tmpPath, std::ios::binary);
        if (!in.is_open()) {
            return grpc::Status(grpc::StatusCode::INTERNAL, "failed to open backup file");
        }

        constexpr size_t kChunkBytes = 65536;
        std::string buffer(kChunkBytes, '\0');
        uint64_t offset = 0;
        while (in.good()) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize got = in.gcount();
            if (got <= 0) {
                break;
            }
            const bool isEof = (in.peek() == std::char_traits<char>::eof());
            psb::service::v1::ExportChunk chunk;
            chunk.set_data(buffer.data(), static_cast<size_t>(got));
            chunk.set_offset(offset);
            chunk.set_eof(isEof);
            if (!writer->Write(chunk)) {
                return grpc::Status::OK;
            }
            offset += static_cast<uint64_t>(got);
        }
        if (offset == 0) {
            psb::service::v1::ExportChunk chunk;
            chunk.set_offset(0);
            chunk.set_eof(true);
            (void)writer->Write(chunk);
        }
        return grpc::Status::OK;
    }

private:
    grpc::Status authorizeCall(grpc::ServerContext* context,
                               bool requiresWrite,
                               bool requiresAdmin,
                               ServiceRequestContext& outCtx,
                               bool* outAllowGatewayDelegation = nullptr) {
        const std::string peer = context ? context->peer() : std::string();
        const bool isUnixPeer = (peer.rfind("unix:", 0) == 0);
        const std::string clientKind = metadataValue(context, "x-psb-client-kind");
        if (outAllowGatewayDelegation != nullptr) {
            *outAllowGatewayDelegation = false;
        }

        if (isUnixPeer && !m_config.requireLocalAuth) {
            if (outAllowGatewayDelegation != nullptr) {
                *outAllowGatewayDelegation = true;
            }
            if (clientKind == "gateway") {
                outCtx = requestFromGatewayMetadata(context, requiresWrite);
            } else {
                outCtx = ServiceRequestContext{ServiceClientLocation::Local,
                                               requiresWrite ? ServiceOperationKind::MutatingCommand
                                                             : ServiceOperationKind::ReadSnapshot,
                                               peer};
            }
            return grpc::Status::OK;
        }

        const std::string apiKey = metadataValue(context, "x-psb-api-key");
        const OperatorAuthResult auth = authenticateApiKey(m_config.authPolicy, apiKey);
        if (!auth.authenticated) {
            return grpc::Status(grpc::StatusCode::UNAUTHENTICATED,
                                auth.reason.empty() ? "missing or invalid api key" : auth.reason);
        }
        if (requiresWrite && !canWrite(auth.identity)) {
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "write permission denied");
        }
        if (requiresAdmin && !canForceLease(auth.identity)) {
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "admin permission denied");
        }

        const bool canDelegateGateway = (clientKind == "gateway") && canForceLease(auth.identity);
        if (outAllowGatewayDelegation != nullptr) {
            *outAllowGatewayDelegation = canDelegateGateway;
        }
        if (canDelegateGateway) {
            outCtx = requestFromGatewayMetadata(context, requiresWrite);
            return grpc::Status::OK;
        }

        outCtx = ServiceRequestContext{
            isUnixPeer ? ServiceClientLocation::Local : ServiceClientLocation::Remote,
            requiresWrite ? ServiceOperationKind::MutatingCommand : ServiceOperationKind::ReadSnapshot,
            peer};
        outCtx.clientKind = (clientKind == "gateway") ? "gateway"
                                                      : (isUnixPeer ? "local-cli" : "remote-grpc");
        outCtx.operatorId = auth.identity.id;
        outCtx.operatorDisplayName = auth.identity.displayName;
        outCtx.credentialType = toString(auth.identity.credentialType);
        outCtx.roles.reserve(auth.identity.roles.size());
        for (const auto r : auth.identity.roles) {
            outCtx.roles.emplace_back(toString(r));
        }
        outCtx.clientIdentity = outCtx.clientKind + ":" + outCtx.operatorId;
        outCtx.expectedLeaseId = metadataValue(context, "x-psb-expected-lease-id");
        return grpc::Status::OK;
    }

    ServiceRequestContext resolveLeaseRequest(bool allowGatewayDelegation,
                                              const psb::service::v1::OperatorContext& protoOp,
                                              const ServiceRequestContext& authCtx) const {
        if (allowGatewayDelegation) {
            return leaseRequestFromOperator(protoOp);
        }
        return authCtx;
    }

    grpc::Status checkStoreMutationAllowed(const ServiceRequestContext& reqCtx) {
        const auto auth = authorizeServiceOperation(m_config.accessPolicy, reqCtx);
        if (!auth.allowed) {
            return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, auth.reason);
        }
        const auto lease = m_runtime.writeLeaseStatus();
        if (lease.held && lease.leaseId != reqCtx.expectedLeaseId) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "lease precondition failed");
        }
        if (!lease.held && reqCtx.clientKind == "gateway") {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION,
                                "write lease required");
        }
        return grpc::Status::OK;
    }

    static grpc::Status streamStringChunks(
        const std::string& payload,
        grpc::ServerWriter<psb::service::v1::ExportChunk>* writer) {
        constexpr size_t kChunkBytes = 65536;
        if (payload.empty()) {
            psb::service::v1::ExportChunk chunk;
            chunk.set_offset(0);
            chunk.set_eof(true);
            (void)writer->Write(chunk);
            return grpc::Status::OK;
        }
        size_t offset = 0;
        while (offset < payload.size()) {
            const size_t len = std::min(kChunkBytes, payload.size() - offset);
            const bool isEof = (offset + len >= payload.size());
            psb::service::v1::ExportChunk chunk;
            chunk.set_data(payload.data() + offset, len);
            chunk.set_offset(offset);
            chunk.set_eof(isEof);
            if (!writer->Write(chunk)) {
                return grpc::Status::OK;
            }
            offset += len;
        }
        return grpc::Status::OK;
    }

    ServiceRuntime& m_runtime;
    GrpcServerConfig m_config;
    std::atomic<psb::store::TelemetryStore*> m_store{nullptr};
    std::atomic<psb::store::InfluxPushSink*> m_influxSink{nullptr};
    std::atomic<bool> m_stopping{false};
};

} // namespace

struct GrpcServer::Impl {
    ServiceRuntime& runtime;
    GrpcServerConfig config;
    PsbServiceImpl service;
    std::unique_ptr<grpc::Server> server;
    int boundTcpPort = 0;

    Impl(ServiceRuntime& runtime_, GrpcServerConfig config_)
        : runtime(runtime_), config(std::move(config_)), service(runtime, config) {}
};

GrpcServer::GrpcServer(ServiceRuntime& runtime, GrpcServerConfig config)
    : m_impl(std::make_unique<Impl>(runtime, std::move(config))) {}

GrpcServer::GrpcServer(ServiceRuntime& runtime,
                       std::string socketPath,
                       ServiceAccessPolicy policy,
                       std::string daemonVersion)
    : m_impl(std::make_unique<Impl>(runtime, [&]() {
          GrpcServerConfig cfg;
          cfg.unixSocketPath = std::move(socketPath);
          cfg.accessPolicy = policy;
          cfg.daemonVersion = std::move(daemonVersion);
          return cfg;
      }())) {}

GrpcServer::~GrpcServer() { stop(); }

void GrpcServer::setStore(psb::store::TelemetryStore* store) {
    m_impl->config.store = store;
    m_impl->service.setStore(store);
}

void GrpcServer::setInfluxSink(psb::store::InfluxPushSink* influxSink) {
    m_impl->config.influxSink = influxSink;
    m_impl->service.setInfluxSink(influxSink);
}

bool GrpcServer::start() {
    m_impl->service.resetStop();
    m_impl->boundTcpPort = 0;

    const auto& cfg = m_impl->config;
    if (cfg.unixSocketPath.empty() && cfg.tcpListenAddress.empty()) {
        return false;
    }

    grpc::ServerBuilder builder;
    builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIME_MS, 10000);
    builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, 3000);
    builder.AddChannelArgument(GRPC_ARG_HTTP2_MIN_RECV_PING_INTERVAL_WITHOUT_DATA_MS, 5000);
    builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_PERMIT_WITHOUT_CALLS, 1);

    if (!cfg.unixSocketPath.empty()) {
        const std::filesystem::path sockPath(cfg.unixSocketPath);
        if (sockPath.has_parent_path() && !sockPath.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(sockPath.parent_path(), ec);
        }
        std::error_code ec;
        std::filesystem::remove(sockPath, ec);
        builder.AddListeningPort("unix:" + cfg.unixSocketPath, grpc::InsecureServerCredentials());
    }

    if (!cfg.tcpListenAddress.empty()) {
        std::shared_ptr<grpc::ServerCredentials> tcpCreds;
        if (!cfg.tlsCertPemPath.empty() || !cfg.tlsKeyPemPath.empty()) {
            std::string certPem;
            std::string keyPem;
            if (!readFileContents(cfg.tlsCertPemPath, certPem) ||
                !readFileContents(cfg.tlsKeyPemPath, keyPem)) {
                return false;
            }
            grpc::SslServerCredentialsOptions sslOpts;
            if (!cfg.tlsRootCertsPemPath.empty()) {
                std::string rootPem;
                if (!readFileContents(cfg.tlsRootCertsPemPath, rootPem)) {
                    return false;
                }
                sslOpts.pem_root_certs = std::move(rootPem);
                sslOpts.client_certificate_request =
                    GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY;
            } else {
                sslOpts.client_certificate_request = GRPC_SSL_DONT_REQUEST_CLIENT_CERTIFICATE;
            }
            sslOpts.pem_key_cert_pairs.push_back({std::move(keyPem), std::move(certPem)});
            tcpCreds = grpc::SslServerCredentials(sslOpts);
        } else if (cfg.allowInsecureTcp) {
            tcpCreds = grpc::InsecureServerCredentials();
        } else {
            return false;
        }
        builder.AddListeningPort(cfg.tcpListenAddress, tcpCreds, &m_impl->boundTcpPort);
    }

    builder.RegisterService(&m_impl->service);
    // Avoid a world-accessible window between UDS bind() and chmod().
    const bool hasUds = !cfg.unixSocketPath.empty();
    mode_t savedUmask = 0;
    if (hasUds) {
        savedUmask = ::umask(0077);
    }
    m_impl->server = builder.BuildAndStart();
    if (hasUds) {
        (void)::umask(savedUmask);
    }
    if (!m_impl->server) {
        return false;
    }

    if (hasUds && cfg.socketPermissions > 0) {
        (void)::chmod(cfg.unixSocketPath.c_str(), static_cast<mode_t>(cfg.socketPermissions));
    }
    return true;
}

void GrpcServer::wait() {
    if (m_impl->server) {
        m_impl->server->Wait();
    }
}

void GrpcServer::stop() {
    m_impl->service.requestStop();
    if (m_impl->server) {
        m_impl->server->Shutdown(std::chrono::system_clock::now() + std::chrono::milliseconds(500));
    }
}

int GrpcServer::boundTcpPort() const { return m_impl->boundTcpPort; }

} // namespace psb::svc
