#include "grpc_server.h"

#include "grpc_mapping.h"
#include "psb_service.grpc.pb.h"
#include "service_api.h"

#include <grpcpp/grpcpp.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace psb::svc {

namespace {

psb::OpMode fromProto(psb::service::v1::OperatingMode mode) {
    switch (mode) {
    case psb::service::v1::OPERATING_MODE_NORMAL:
        return psb::OpMode::Normal;
    case psb::service::v1::OPERATING_MODE_AUTOMATIC:
        return psb::OpMode::Automatic;
    case psb::service::v1::OPERATING_MODE_CALIBRATION:
        return psb::OpMode::Calibration;
    case psb::service::v1::OPERATING_MODE_UNSPECIFIED:
        return psb::OpMode::Normal;
    default:
        return psb::OpMode::Normal;
    }
}

psb::OutputAction fromProto(psb::service::v1::OutputAction action) {
    switch (action) {
    case psb::service::v1::OUTPUT_ACTION_ENABLE:
        return psb::OutputAction::Enable;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_GRACEFUL:
        return psb::OutputAction::DisableGraceful;
    case psb::service::v1::OUTPUT_ACTION_DISABLE_IMMEDIATE:
        return psb::OutputAction::DisableImmediate;
    case psb::service::v1::OUTPUT_ACTION_FORCE_OUTPUT_ZERO:
        return psb::OutputAction::ForceOutputZero;
    case psb::service::v1::OUTPUT_ACTION_UNSPECIFIED:
        return psb::OutputAction::None;
    default:
        return psb::OutputAction::None;
    }
}

psb::ChannelFaultCommand fromProto(psb::service::v1::ChannelFaultCommand command) {
    switch (command) {
    case psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE:
        return psb::ChannelFaultCommand::ClearActiveFaultBlock;
    case psb::service::v1::CHANNEL_FAULT_COMMAND_CLEAR_HISTORY:
        return psb::ChannelFaultCommand::ClearFaultHistory;
    case psb::service::v1::CHANNEL_FAULT_COMMAND_UNSPECIFIED:
        return psb::ChannelFaultCommand::None;
    default:
        return psb::ChannelFaultCommand::None;
    }
}

psb::ParamAction fromProto(psb::service::v1::ParamAction action) {
    switch (action) {
    case psb::service::v1::PARAM_ACTION_SAVE:
        return psb::ParamAction::Save;
    case psb::service::v1::PARAM_ACTION_LOAD:
        return psb::ParamAction::Load;
    case psb::service::v1::PARAM_ACTION_FACTORY_RESET:
        return psb::ParamAction::FactoryReset;
    case psb::service::v1::PARAM_ACTION_SOFTWARE_RESET:
        return psb::ParamAction::SoftwareReset;
    case psb::service::v1::PARAM_ACTION_UNSPECIFIED:
        return psb::ParamAction::None;
    default:
        return psb::ParamAction::None;
    }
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

ServiceRequestContext mutatingRequestFromContext(const grpc::ServerContext* context) {
    ServiceRequestContext request{ServiceClientLocation::Local,
                                  ServiceOperationKind::MutatingCommand,
                                  context ? context->peer() : ""};

    const auto clientKind = metadataValue(context, "x-psb-client-kind");
    if (clientKind == "gateway") {
        request.location = ServiceClientLocation::Remote;
        request.clientKind = "gateway";
        request.operatorId = metadataValue(context, "x-psb-operator-id");
        request.operatorDisplayName = metadataValue(context, "x-psb-operator-display-name");
        request.credentialType = metadataValue(context, "x-psb-credential-type");
        request.roles = metadataValues(context, "x-psb-operator-role");
        request.expectedLeaseId = metadataValue(context, "x-psb-expected-lease-id");
        request.clientIdentity = "gateway:" + request.operatorId;
    }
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

void mapLeaseState(const WriteLeaseState& state,
                   psb::service::v1::WriteLeaseResponse* response) {
    response->set_held(state.held);
    response->set_lease_id(state.leaseId);
    response->set_owner_id(state.ownerId);
    response->set_owner_display_name(state.ownerDisplayName);
    response->set_credential_type(state.credentialType);
    response->set_scope(state.scope);
    response->set_participant_count(state.participantCount);
    response->set_force_acquired(state.forceAcquired);
    response->set_expires_at_unix_ms(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            state.expiresAt.time_since_epoch())
            .count());
    response->set_ttl_ms(static_cast<int32_t>(state.ttl.count()));
}

void mapLeaseDecision(const WriteLeaseDecision& decision,
                      psb::service::v1::WriteLeaseResponse* response) {
    response->set_ok(decision.allowed);
    response->set_error(decision.allowed ? "" : decision.reason);
    mapLeaseState(decision.state, response);
}

class PsbServiceImpl final : public psb::service::v1::PsbService::Service {
public:
    PsbServiceImpl(ServiceRuntime& runtime, ServiceAccessPolicy policy, std::string daemonVersion)
        : m_runtime(runtime), m_policy(policy), m_daemonVersion(std::move(daemonVersion)) {}

    grpc::Status Health(grpc::ServerContext*,
                        const psb::service::v1::HealthRequest*,
                        psb::service::v1::HealthResponse* response) override {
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
        response->set_daemon_version(m_daemonVersion);
        response->set_instance_id(snapshot.serviceInstanceId);
        return grpc::Status::OK;
    }

    grpc::Status GetTopology(grpc::ServerContext*,
                             const psb::service::v1::GetTopologyRequest*,
                             psb::service::v1::TopologySnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot().topology);
        return grpc::Status::OK;
    }

    grpc::Status GetSnapshot(grpc::ServerContext*,
                             const psb::service::v1::GetSnapshotRequest*,
                             psb::service::v1::ServiceSnapshot* response) override {
        *response = grpcmap::toProto(m_runtime.snapshot());
        return grpc::Status::OK;
    }

    grpc::Status GetBoard(grpc::ServerContext*,
                          const psb::service::v1::GetBoardRequest* request,
                          psb::service::v1::BoardSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& board : snapshot.boards) {
            if (board.boardId == request->board_id()) {
                *response = grpcmap::toProto(board);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "board not found");
    }

    grpc::Status GetGroup(grpc::ServerContext*,
                          const psb::service::v1::GetGroupRequest* request,
                          psb::service::v1::GroupSnapshot* response) override {
        auto snapshot = m_runtime.snapshot();
        for (const auto& group : snapshot.topology.groups) {
            if (group.groupId == request->group_id()) {
                *response = grpcmap::toProto(group, snapshot);
                return grpc::Status::OK;
            }
        }
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "group not found");
    }

    grpc::Status GetEvents(grpc::ServerContext*,
                           const psb::service::v1::GetEventsRequest* request,
                           psb::service::v1::GetEventsResponse* response) override {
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
            return m_stopping.load(std::memory_order_relaxed) || context->IsCancelled();
        };

        while (!stopRequested()) {
            auto newer = m_runtime.events().waitForEventsAfter(
                last, std::chrono::milliseconds(250), stopRequested);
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

    void requestStop() {
        m_stopping.store(true, std::memory_order_relaxed);
        m_runtime.events().notifyAll();
    }

    void resetStop() {
        m_stopping.store(false, std::memory_order_relaxed);
    }

    grpc::Status GetWriteLease(grpc::ServerContext*,
                               const psb::service::v1::GetWriteLeaseRequest*,
                               psb::service::v1::WriteLeaseResponse* response) override {
        response->set_ok(true);
        mapLeaseState(m_runtime.writeLeaseStatus(), response);
        return grpc::Status::OK;
    }

    grpc::Status AcquireWriteLease(grpc::ServerContext*,
                                   const psb::service::v1::AcquireWriteLeaseRequest* request,
                                   psb::service::v1::WriteLeaseResponse* response) override {
        const auto decision = m_runtime.acquireWriteLease(
            leaseRequestFromOperator(request->operator_()),
            request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status RenewWriteLease(grpc::ServerContext*,
                                 const psb::service::v1::RenewWriteLeaseRequest* request,
                                 psb::service::v1::WriteLeaseResponse* response) override {
        auto svcRequest = leaseRequestFromOperator(request->operator_());
        svcRequest.expectedLeaseId = request->expected_lease_id();
        const auto decision = m_runtime.renewWriteLease(svcRequest, request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ReleaseWriteLease(grpc::ServerContext*,
                                   const psb::service::v1::ReleaseWriteLeaseRequest* request,
                                   psb::service::v1::WriteLeaseResponse* response) override {
        const auto decision = m_runtime.releaseWriteLease(
            leaseRequestFromOperator(request->operator_()));
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status CloseWriteLeaseParticipant(
        grpc::ServerContext*,
        const psb::service::v1::CloseWriteLeaseParticipantRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        const auto decision = m_runtime.closeWriteLeaseParticipant(
            leaseRequestFromOperator(request->operator_()),
            request->participant_id());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ForceReleaseWriteLease(
        grpc::ServerContext*,
        const psb::service::v1::ForceReleaseWriteLeaseRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        const auto decision = m_runtime.forceReleaseWriteLease(
            leaseRequestFromOperator(request->operator_()),
            request->reason());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status ForceAcquireWriteLease(
        grpc::ServerContext*,
        const psb::service::v1::ForceAcquireWriteLeaseRequest* request,
        psb::service::v1::WriteLeaseResponse* response) override {
        const auto decision = m_runtime.forceAcquireWriteLease(
            leaseRequestFromOperator(request->operator_()),
            request->reason());
        mapLeaseDecision(decision, response);
        return grpc::Status::OK;
    }

    grpc::Status DisconnectBoard(grpc::ServerContext* context,
                                 const psb::service::v1::DisconnectBoardRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.disconnectBoard(m_policy,
                                                      mutatingRequestFromContext(context),
                                                      request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status ConnectBoard(grpc::ServerContext* context,
                              const psb::service::v1::ConnectBoardRequest* request,
                              psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.connectBoard(m_policy,
                                                   mutatingRequestFromContext(context),
                                                   request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status ReconnectBoard(grpc::ServerContext* context,
                                const psb::service::v1::ReconnectBoardRequest* request,
                                psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.reconnectBoard(m_policy,
                                                     mutatingRequestFromContext(context),
                                                     request->board_id());
        return writeCommandResponse(result, response);
    }

    grpc::Status SetOperatingMode(grpc::ServerContext* context,
                                  const psb::service::v1::SetOperatingModeRequest* request,
                                  psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.setOperatingMode(m_policy,
                                                       mutatingRequestFromContext(context),
                                                       request->board_id(),
                                                       fromProto(request->mode()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetExtEnvPollInterval(grpc::ServerContext* context,
                                       const psb::service::v1::SetExtEnvPollIntervalRequest* request,
                                       psb::service::v1::ServiceCommandResponse* response) override {
        if (request->interval_sec() > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "ext env poll interval must be 0..3600 seconds");
        }
        const auto result = m_runtime.setExtEnvPollInterval(m_policy,
                                                            mutatingRequestFromContext(context),
                                                            request->board_id(),
                                                            static_cast<uint16_t>(request->interval_sec()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SetConfiguredTargetVoltage(
        grpc::ServerContext* context,
        const psb::service::v1::SetConfiguredTargetVoltageRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        if (request->target_voltage_raw() < std::numeric_limits<int16_t>::min() ||
            request->target_voltage_raw() > std::numeric_limits<int16_t>::max()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "target voltage raw must fit int16");
        }
        const auto result = m_runtime.setConfiguredTargetVoltage(m_policy,
                                                                 mutatingRequestFromContext(context),
                                                                 request->board_id(),
                                                                 request->channel_index(),
                                                                 static_cast<int16_t>(request->target_voltage_raw()));
        return writeCommandResponse(result, response);
    }

    grpc::Status SendOutputAction(grpc::ServerContext* context,
                                  const psb::service::v1::SendOutputActionRequest* request,
                                  psb::service::v1::ServiceCommandResponse* response) override {
        const auto action = fromProto(request->action());
        if (!psb::isValidOutputAction(action, psb::ActionContext::Host)) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "invalid output action for host context");
        }
        const auto result = m_runtime.sendOutputAction(m_policy,
                                                       mutatingRequestFromContext(context),
                                                       request->board_id(),
                                                       request->channel_index(),
                                                       action);
        return writeCommandResponse(result, response);
    }

    grpc::Status SendChannelFaultCommand(
        grpc::ServerContext* context,
        const psb::service::v1::SendChannelFaultCommandRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        const auto command = fromProto(request->command());
        if (command == psb::ChannelFaultCommand::None) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "fault command must be active or history");
        }
        const auto result = m_runtime.sendChannelFaultCommand(m_policy,
                                                              mutatingRequestFromContext(context),
                                                              request->board_id(),
                                                              request->channel_index(),
                                                              command);
        return writeCommandResponse(result, response);
    }

    grpc::Status SendParamAction(grpc::ServerContext* context,
                                 const psb::service::v1::SendParamActionRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        const auto action = fromProto(request->action());
        if (action != psb::ParamAction::Save &&
            action != psb::ParamAction::Load &&
            action != psb::ParamAction::FactoryReset) {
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

        const auto result = m_runtime.sendParamAction(m_policy,
                                                      mutatingRequestFromContext(context),
                                                      request->board_id(),
                                                      channelIndex,
                                                      action);
        return writeCommandResponse(result, response);
    }

    grpc::Status ReplaceTopology(grpc::ServerContext* context,
                                 const psb::service::v1::ReplaceTopologyRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.replaceTopology(m_policy,
                                                      mutatingRequestFromContext(context),
                                                      grpcmap::fromProto(request->topology()),
                                                      request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RenameBoard(grpc::ServerContext* context,
                             const psb::service::v1::RenameBoardRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.renameBoard(m_policy,
                                                  mutatingRequestFromContext(context),
                                                  request->previous_board_id(),
                                                  request->next_board_id(),
                                                  request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RenameGroup(grpc::ServerContext* context,
                             const psb::service::v1::RenameGroupRequest* request,
                             psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.renameGroup(m_policy,
                                                  mutatingRequestFromContext(context),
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
        const auto result = m_runtime.renameGroupChannel(m_policy,
                                                         mutatingRequestFromContext(context),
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
        const auto result = m_runtime.addGroup(m_policy,
                                               mutatingRequestFromContext(context),
                                               request->group_id(),
                                               request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status AddGroupChannel(grpc::ServerContext* context,
                                 const psb::service::v1::AddGroupChannelRequest* request,
                                 psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.addGroupChannel(m_policy,
                                                      mutatingRequestFromContext(context),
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
        const auto result = m_runtime.removeBoard(m_policy,
                                                  mutatingRequestFromContext(context),
                                                  request->board_id(),
                                                  request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status AddBoard(grpc::ServerContext* context,
                          const psb::service::v1::AddBoardRequest* request,
                          psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.addBoard(m_policy,
                                               mutatingRequestFromContext(context),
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
        const auto result = m_runtime.removeGroup(m_policy,
                                                  mutatingRequestFromContext(context),
                                                  request->group_id(),
                                                  request->persist());
        if (result.status == ServiceCommandStatus::Failed && !result.accepted) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, result.message);
        }
        return writeCommandResponse(result, response);
    }

    grpc::Status RemoveGroupChannel(
        grpc::ServerContext* context,
        const psb::service::v1::RemoveGroupChannelRequest* request,
        psb::service::v1::ServiceCommandResponse* response) override {
        const auto result = m_runtime.removeGroupChannel(m_policy,
                                                         mutatingRequestFromContext(context),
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
        const auto result = m_runtime.saveTopology(m_policy, mutatingRequestFromContext(context));
        return writeCommandResponse(result, response);
    }

private:
    ServiceRuntime& m_runtime;
    ServiceAccessPolicy m_policy;
    std::string m_daemonVersion;
    std::atomic<bool> m_stopping{false};
};

} // namespace

struct GrpcServer::Impl {
    ServiceRuntime& runtime;
    std::string socketPath;
    ServiceAccessPolicy policy;
    std::string daemonVersion;
    PsbServiceImpl service;
    std::unique_ptr<grpc::Server> server;

    Impl(ServiceRuntime& runtime_,
         std::string socketPath_,
         ServiceAccessPolicy policy_,
         std::string daemonVersion_)
        : runtime(runtime_),
          socketPath(std::move(socketPath_)),
          policy(policy_),
          daemonVersion(std::move(daemonVersion_)),
          service(runtime, policy, daemonVersion) {}
};

GrpcServer::GrpcServer(ServiceRuntime& runtime,
                       std::string socketPath,
                       ServiceAccessPolicy policy,
                       std::string daemonVersion)
    : m_impl(std::make_unique<Impl>(runtime,
                                    std::move(socketPath),
                                    policy,
                                    std::move(daemonVersion))) {}

GrpcServer::~GrpcServer() = default;

bool GrpcServer::start() {
    m_impl->service.resetStop();
    std::filesystem::remove(m_impl->socketPath);
    grpc::ServerBuilder builder;
    builder.AddListeningPort("unix:" + m_impl->socketPath, grpc::InsecureServerCredentials());
    builder.RegisterService(&m_impl->service);
    m_impl->server = builder.BuildAndStart();
    return m_impl->server != nullptr;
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

} // namespace psb::svc
