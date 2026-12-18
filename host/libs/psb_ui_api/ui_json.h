#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "ui_backend.h"

#include <json/json.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace psb::ui {

std::string serializeJson(const Json::Value& value);
bool parseJsonObject(std::string_view text, Json::Value& out, std::string* errorOut = nullptr);
bool parseStringArray(const Json::Value& val, std::vector<std::string>& out);

std::string chooseBusNameForPort(const psb::TopologyConfig& topo,
                                 const std::string& requestedName,
                                 const std::string& port);

bool parseTopologyFromJson(const Json::Value& body,
                           psb::TopologyConfig& out,
                           std::string& errorOut);

Json::Value errorToJsonValue(const std::string& msg);
std::string errorToJson(const std::string& msg);

Json::Value commandResultToJsonValue(const psb::svc::ServiceCommandResult& res);
std::string commandResultToJson(const psb::svc::ServiceCommandResult& res);

Json::Value influxStatusToJsonValue(const psb::store::InfluxSinkStatus& s);
Json::Value influxConfigToJsonValue(const UiInfluxConfig& cfg);
Json::Value retentionStatusToJsonValue(const psb::store::RetentionConfig& cfg,
                                       const psb::store::PruneResult& lastPrune);
Json::Value pruneResultToJsonValue(const psb::store::PruneResult& res,
                                   int64_t dbSizeBytes,
                                   int64_t sampleCount);

Json::Value healthToJsonValue(const UiHealthInfo& health);
std::string healthToJson(const UiHealthInfo& health);

Json::Value operatorIdentityToJsonValue(const psb::svc::OperatorIdentity& identity);
std::string meToJson(const psb::svc::OperatorIdentity& identity);

Json::Value writeLeaseSummaryToJsonValue(const psb::svc::WriteLeaseState& state);
Json::Value writeLeaseToJsonValue(bool ok,
                                  const std::string& error,
                                  const psb::svc::WriteLeaseState& state);
std::string writeLeaseToJson(const psb::svc::WriteLeaseState& state);
std::string writeLeaseToJson(const UiLeaseResult& result);

Json::Value authStatusToJsonValue(const UiAuthStatus& auth,
                                  const psb::svc::WriteLeaseState* lease = nullptr,
                                  bool includeOk = true);
std::string authStatusToJson(const UiAuthStatus& auth,
                             const psb::svc::WriteLeaseState* lease = nullptr);

Json::Value topologyToJsonValue(const psb::TopologyConfig& topo,
                                const std::string& topologyPath,
                                uint64_t revision);
std::string topologyToJson(const psb::TopologyConfig& topo,
                           const std::string& topologyPath,
                           uint64_t revision);

Json::Value serviceEventToJsonValue(const psb::svc::ServiceEvent& ev, int64_t tsMs = -1);
std::string serviceEventToJson(const psb::svc::ServiceEvent& ev, int64_t tsMs = -1);

Json::Value storedEventToJsonValue(const psb::store::StoredEvent& ev);

Json::Value snapshotToJsonValue(const psb::svc::ServiceSnapshot& snap,
                                int64_t tsMs,
                                const psb::store::InfluxSinkStatus& influx,
                                const psb::TopologyConfig* topoCfg = nullptr);
std::string snapshotToJson(const psb::svc::ServiceSnapshot& snap,
                           int64_t tsMs,
                           const psb::store::InfluxSinkStatus& influx,
                           const psb::TopologyConfig* topoCfg = nullptr);

std::string bootstrapToJson(const psb::svc::ServiceSnapshot& snap,
                            int64_t tsMs,
                            const psb::store::InfluxSinkStatus& influx,
                            const psb::TopologyConfig* topoCfg,
                            const UiAuthStatus& auth,
                            const psb::svc::WriteLeaseState& lease);

Json::Value seriesToJsonValue(const psb::store::SeriesResult& series);
Json::Value histogramToJsonValue(const psb::store::HistogramResult& h);
Json::Value episodesToJsonValue(const std::vector<psb::store::SearchEpisode>& episodes);
Json::Value storedEventsToJsonValue(const std::vector<psb::store::StoredEvent>& events);
Json::Value serialPortsToJsonValue(const std::vector<psb::svc::SerialPortEntry>& ports,
                                   const std::vector<int>& baudRates);
Json::Value serialScanToJsonValue(const std::vector<psb::DiscoveredBoard>& discovered);

} // namespace psb::ui
