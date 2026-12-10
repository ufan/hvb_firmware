#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "psb_service.pb.h"
#include "service_command.h"
#include "service_event.h"
#include "service_snapshot.h"
#include "telemetry_store.h"
#include "topology_config.h"
#include "write_lease.h"

#include <optional>

namespace psb::svc::grpcmap {

psb::service::v1::ServiceEventKind toProto(ServiceEventKind kind);
ServiceEventKind fromProto(psb::service::v1::ServiceEventKind kind);

psb::service::v1::BoardConnectionState toProto(BoardConnectionState state);
BoardConnectionState fromProto(psb::service::v1::BoardConnectionState state);

psb::service::v1::OperatingMode toProto(psb::OpMode mode);
std::optional<psb::OpMode> fromProto(psb::service::v1::OperatingMode mode);

psb::service::v1::OutputAction toProto(psb::OutputAction action);
psb::OutputAction fromProtoConfig(psb::service::v1::OutputAction action);
std::optional<psb::OutputAction> fromProtoCommand(psb::service::v1::OutputAction action);

psb::service::v1::ChannelFaultCommand toProto(psb::ChannelFaultCommand cmd);
psb::ChannelFaultCommand fromProto(psb::service::v1::ChannelFaultCommand cmd);

psb::service::v1::ProtectionMode toProto(psb::ProtectionMode mode);
psb::ProtectionMode fromProto(psb::service::v1::ProtectionMode mode);

psb::service::v1::RecoveryPolicy toProto(psb::RecoveryPolicy policy);
psb::RecoveryPolicy fromProto(psb::service::v1::RecoveryPolicy policy);

psb::service::v1::ServiceCommandStatus toProto(ServiceCommandStatus status);
ServiceCommandStatus fromProto(psb::service::v1::ServiceCommandStatus status);

psb::service::v1::ServiceCommandResponse toProto(const ServiceCommandResult& result);
ServiceCommandResult fromProto(const psb::service::v1::ServiceCommandResponse& response);

psb::service::v1::WriteLeaseResponse toProto(const WriteLeaseState& state,
                                             bool ok = true,
                                             const std::string& error = {});
WriteLeaseState fromProto(const psb::service::v1::WriteLeaseResponse& response);

psb::service::v1::TopologySnapshot toProto(const TopologySnapshot& snapshot);
TopologySnapshot fromProto(const psb::service::v1::TopologySnapshot& snapshot);

psb::service::v1::ChannelSnapshot toProto(const ChannelSnapshot& snapshot);
ChannelSnapshot fromProto(const psb::service::v1::ChannelSnapshot& snapshot);

psb::service::v1::BoardSnapshot toProto(const BoardSnapshot& snapshot);
BoardSnapshot fromProto(const psb::service::v1::BoardSnapshot& snapshot);

psb::service::v1::GroupSnapshot toProto(const TopologyGroupSnapshot& snapshot,
                                        const ServiceSnapshot& serviceSnapshot);

psb::service::v1::ServiceSnapshot toProto(const ServiceSnapshot& snapshot);
ServiceSnapshot fromProto(const psb::service::v1::ServiceSnapshot& snapshot);

psb::service::v1::ServiceEvent toProto(const ServiceEvent& event);
ServiceEvent fromProto(const psb::service::v1::ServiceEvent& event);

psb::service::v1::TopologyConfigInput toTopologyInputProto(const TopologyConfig& cfg);
TopologyConfig fromProto(const psb::service::v1::TopologyConfigInput& input);

// TelemetryStore / Influx value conversions
psb::service::v1::InfluxSinkStatus toProto(const psb::store::InfluxSinkStatus& status);
psb::store::InfluxSinkStatus fromProto(const psb::service::v1::InfluxSinkStatus& status);

psb::service::v1::RetentionPolicy toProto(const psb::store::RetentionConfig& cfg);
psb::store::RetentionConfig fromProto(const psb::service::v1::RetentionPolicy& policy);

psb::service::v1::PruneStorageResponse toProto(const psb::store::PruneResult& prune,
                                               bool ok = true,
                                               const std::string& error = {});
psb::store::PruneResult fromProto(const psb::service::v1::PruneStorageResponse& prune);

psb::service::v1::QuerySeriesResponse toProto(const psb::store::SeriesResult& series);
psb::store::SeriesResult fromProto(const psb::service::v1::QuerySeriesResponse& series);

psb::service::v1::QueryHistogramResponse toProto(const psb::store::HistogramResult& hist);
psb::store::HistogramResult fromProto(const psb::service::v1::QueryHistogramResponse& hist);

psb::service::v1::SearchEpisode toProto(const psb::store::SearchEpisode& ep);
psb::store::SearchEpisode fromProto(const psb::service::v1::SearchEpisode& ep);

psb::service::v1::StoredEvent toProto(const psb::store::StoredEvent& ev);
psb::store::StoredEvent fromProto(const psb::service::v1::StoredEvent& ev);

} // namespace psb::svc::grpcmap
