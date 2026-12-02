#pragma once

#include "psb_service.pb.h"
#include "service_event.h"
#include "service_snapshot.h"
#include "topology_config.h"

namespace psb::svc::grpcmap {

psb::service::v1::ServiceEventKind toProto(ServiceEventKind kind);
psb::service::v1::BoardConnectionState toProto(BoardConnectionState state);
psb::service::v1::TopologySnapshot toProto(const TopologySnapshot& snapshot);
psb::service::v1::ChannelSnapshot toProto(const ChannelSnapshot& snapshot);
psb::service::v1::BoardSnapshot toProto(const BoardSnapshot& snapshot);
psb::service::v1::GroupSnapshot toProto(const TopologyGroupSnapshot& snapshot,
                                        const ServiceSnapshot& serviceSnapshot);
psb::service::v1::ServiceSnapshot toProto(const ServiceSnapshot& snapshot);
psb::service::v1::ServiceEvent toProto(const ServiceEvent& event);
TopologyConfig fromProto(const psb::service::v1::TopologyConfigInput& input);

} // namespace psb::svc::grpcmap
