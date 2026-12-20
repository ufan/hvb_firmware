// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "ui_json.h"

#include "board_catalog.h"
#include "channel_policy.h"
#include "register_map.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <memory>
#include <set>

namespace psb::ui {

namespace {

int64_t timePointToEpochMs(std::chrono::system_clock::time_point tp) {
    if (tp == std::chrono::system_clock::time_point{}) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

bool isBlank(std::string_view text) {
    for (const char ch : text) {
        if (std::isspace(static_cast<unsigned char>(ch)) == 0) {
            return false;
        }
    }
    return true;
}

const char* commandStatusName(psb::svc::ServiceCommandStatus st) {
    switch (st) {
        case psb::svc::ServiceCommandStatus::Completed: return "completed";
        case psb::svc::ServiceCommandStatus::Rejected:  return "rejected";
        case psb::svc::ServiceCommandStatus::NotFound:  return "not_found";
        case psb::svc::ServiceCommandStatus::Failed:    return "failed";
    }
    return "unknown";
}

const char* boardStateName(psb::svc::BoardConnectionState st) {
    switch (st) {
        case psb::svc::BoardConnectionState::Offline:    return "offline";
        case psb::svc::BoardConnectionState::Connecting: return "connecting";
        case psb::svc::BoardConnectionState::Online:     return "online";
    }
    return "offline";
}

bool isJsonIntegral(const Json::Value& val) {
    return !val.isBool() && val.isIntegral();
}

Json::Value axisHistogramToJsonValue(const psb::store::AxisHistogram& a) {
    Json::Value av(Json::objectValue);
    av["sampleCount"] = static_cast<Json::Int64>(a.sampleCount);
    av["mean"] = a.mean;
    av["stddev"] = a.stddev;
    av["min"] = a.minVal;
    av["max"] = a.maxVal;
    av["p99"] = a.p99;
    Json::Value bs(Json::arrayValue);
    for (const auto& b : a.bins) {
        Json::Value bv(Json::objectValue);
        bv["lo"] = b.lo;
        bv["hi"] = b.hi;
        bv["count"] = static_cast<Json::Int64>(b.count);
        bs.append(std::move(bv));
    }
    av["bins"] = std::move(bs);
    return av;
}

Json::Value sanitizeJsonFloats(const Json::Value& in) {
    if (in.isDouble()) {
        const double d = in.asDouble();
        return std::isfinite(d) ? in : Json::Value(0.0);
    }
    if (in.isArray()) {
        Json::Value arr(Json::arrayValue);
        for (const auto& el : in) {
            arr.append(sanitizeJsonFloats(el));
        }
        return arr;
    }
    if (in.isObject()) {
        Json::Value obj(Json::objectValue);
        for (const auto& key : in.getMemberNames()) {
            obj[key] = sanitizeJsonFloats(in[key]);
        }
        return obj;
    }
    return in;
}

} // namespace

std::string serializeJson(const Json::Value& value) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["precision"] = 10;
    builder["useSpecialFloats"] = false;
    return Json::writeString(builder, sanitizeJsonFloats(value));
}

bool parseJsonObject(std::string_view text, Json::Value& out, std::string* errorOut) {
    if (isBlank(text)) {
        out = Json::Value(Json::objectValue);
        return true;
    }
    Json::CharReaderBuilder rb;
    rb["collectComments"] = false;
    rb["strictRoot"] = true;
    std::string errs;
    std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
    if (!reader->parse(text.data(), text.data() + text.size(), &out, &errs)) {
        if (errorOut) {
            *errorOut = errs.empty() ? "invalid JSON" : errs;
        }
        return false;
    }
    if (!out.isObject()) {
        if (errorOut) {
            *errorOut = "JSON object body required";
        }
        return false;
    }
    return true;
}

bool parseStringArray(const Json::Value& val, std::vector<std::string>& out) {
    if (!val.isArray()) {
        return false;
    }
    out.clear();
    out.reserve(val.size());
    for (const auto& item : val) {
        if (item.isNull()) {
            out.emplace_back();
        } else if (item.isString()) {
            out.push_back(item.asString());
        } else {
            return false;
        }
    }
    return true;
}

std::string chooseBusNameForPort(const psb::TopologyConfig& topo,
                                 const std::string& requestedName,
                                 const std::string& port) {
    for (const auto& bus : topo.buses) {
        if (bus.port == port && !bus.name.empty()) {
            return bus.name;
        }
    }
    if (!requestedName.empty()) {
        return requestedName;
    }
    std::set<std::string> used;
    for (const auto& bus : topo.buses) {
        used.insert(bus.name);
    }
    for (int n = 1;; ++n) {
        const std::string candidate = "bus" + std::to_string(n);
        if (used.find(candidate) == used.end()) {
            return candidate;
        }
    }
}

bool parseTopologyFromJson(const Json::Value& body,
                           psb::TopologyConfig& out,
                           std::string& errorOut) {
    out = psb::TopologyConfig{};
    if (body.isMember("buses")) {
        if (!body["buses"].isArray()) {
            errorOut = "buses must be an array";
            return false;
        }
        int busIdx = 0;
        for (const auto& busVal : body["buses"]) {
            ++busIdx;
            if (!busVal.isObject()) {
                errorOut = "each bus entry must be an object";
                return false;
            }
            psb::BusConfig bus;
            if (busVal.isMember("name") && busVal["name"].isString() &&
                !busVal["name"].asString().empty()) {
                bus.name = busVal["name"].asString();
            } else {
                bus.name = "bus" + std::to_string(busIdx);
            }
            if (!busVal.isMember("port") || !busVal["port"].isString() ||
                busVal["port"].asString().empty()) {
                errorOut = "bus port is required";
                return false;
            }
            bus.port = busVal["port"].asString();
            if (busVal.isMember("baudRate")) {
                if (!isJsonIntegral(busVal["baudRate"]) || busVal["baudRate"].asInt64() <= 0) {
                    errorOut = "bus baudRate must be a positive integer";
                    return false;
                }
                bus.baudRate = static_cast<int>(busVal["baudRate"].asInt64());
            } else if (busVal.isMember("baud_rate")) {
                if (!isJsonIntegral(busVal["baud_rate"]) || busVal["baud_rate"].asInt64() <= 0) {
                    errorOut = "bus baud_rate must be a positive integer";
                    return false;
                }
                bus.baudRate = static_cast<int>(busVal["baud_rate"].asInt64());
            } else {
                bus.baudRate = 115200;
            }

            const Json::Value* boardsField = nullptr;
            if (busVal.isMember("boards")) {
                boardsField = &busVal["boards"];
            } else if (busVal.isMember("board")) {
                boardsField = &busVal["board"];
            }
            if (boardsField != nullptr) {
                if (!boardsField->isArray()) {
                    errorOut = "bus boards must be an array";
                    return false;
                }
                for (const auto& bdVal : *boardsField) {
                    if (!bdVal.isObject()) {
                        errorOut = "each board entry must be an object";
                        return false;
                    }
                    psb::BoardConfig bd;
                    if (bdVal.isMember("boardId") && bdVal["boardId"].isString()) {
                        bd.nickname = bdVal["boardId"].asString();
                    } else if (bdVal.isMember("nickname") && bdVal["nickname"].isString()) {
                        bd.nickname = bdVal["nickname"].asString();
                    }
                    if (bd.nickname.empty()) {
                        errorOut = "boardId is required";
                        return false;
                    }
                    if (bdVal.isMember("slaveId") && isJsonIntegral(bdVal["slaveId"])) {
                        bd.slaveId = static_cast<int>(bdVal["slaveId"].asInt64());
                    } else if (bdVal.isMember("slave_id") && isJsonIntegral(bdVal["slave_id"])) {
                        bd.slaveId = static_cast<int>(bdVal["slave_id"].asInt64());
                    } else {
                        bd.slaveId = 1;
                    }
                    if (bdVal.isMember("channelAliases")) {
                        if (!parseStringArray(bdVal["channelAliases"], bd.channelAliases)) {
                            errorOut = "channelAliases must be an array of strings";
                            return false;
                        }
                    } else if (bdVal.isMember("channel_aliases")) {
                        if (!parseStringArray(bdVal["channel_aliases"], bd.channelAliases)) {
                            errorOut = "channel_aliases must be an array of strings";
                            return false;
                        }
                    }
                    while (!bd.channelAliases.empty() && bd.channelAliases.back().empty()) {
                        bd.channelAliases.pop_back();
                    }
                    bus.boards.push_back(std::move(bd));
                }
            }
            out.buses.push_back(std::move(bus));
        }
    }

    if (body.isMember("groups")) {
        if (!body["groups"].isArray()) {
            errorOut = "groups must be an array";
            return false;
        }
        for (const auto& grpVal : body["groups"]) {
            if (!grpVal.isObject()) {
                errorOut = "each group entry must be an object";
                return false;
            }
            psb::GroupConfig grp;
            if (grpVal.isMember("groupId") && grpVal["groupId"].isString()) {
                grp.name = grpVal["groupId"].asString();
            } else if (grpVal.isMember("name") && grpVal["name"].isString()) {
                grp.name = grpVal["name"].asString();
            }
            if (grp.name.empty()) {
                errorOut = "groupId is required";
                return false;
            }
            if (grpVal.isMember("channels")) {
                if (!grpVal["channels"].isArray()) {
                    errorOut = "group channels must be an array";
                    return false;
                }
                for (const auto& chVal : grpVal["channels"]) {
                    if (!chVal.isObject()) {
                        errorOut = "each group channel entry must be an object";
                        return false;
                    }
                    psb::GroupChannelRef ref;
                    if (chVal.isMember("boardId") && chVal["boardId"].isString()) {
                        ref.boardNickname = chVal["boardId"].asString();
                    } else if (chVal.isMember("board") && chVal["board"].isString()) {
                        ref.boardNickname = chVal["board"].asString();
                    }
                    if (ref.boardNickname.empty()) {
                        errorOut = "group channel boardId is required";
                        return false;
                    }
                    if (chVal.isMember("ch") && isJsonIntegral(chVal["ch"])) {
                        ref.channelIndex = static_cast<int>(chVal["ch"].asInt64());
                    } else if (chVal.isMember("channel") && isJsonIntegral(chVal["channel"])) {
                        ref.channelIndex = static_cast<int>(chVal["channel"].asInt64());
                    } else {
                        errorOut = "group channel ch integer is required";
                        return false;
                    }
                    if (chVal.isMember("alias") && chVal["alias"].isString()) {
                        ref.alias = chVal["alias"].asString();
                    }
                    if (ref.alias.empty()) {
                        ref.alias = psb::defaultChannelAlias(ref.channelIndex);
                    }
                    grp.channels.push_back(std::move(ref));
                }
            }
            out.groups.push_back(std::move(grp));
        }
    }
    return true;
}

Json::Value errorToJsonValue(const std::string& msg) {
    Json::Value v(Json::objectValue);
    v["ok"] = false;
    v["error"] = msg;
    return v;
}

std::string errorToJson(const std::string& msg) {
    return serializeJson(errorToJsonValue(msg));
}

Json::Value commandResultToJsonValue(const psb::svc::ServiceCommandResult& res) {
    Json::Value v(Json::objectValue);
    const bool ok = (res.status == psb::svc::ServiceCommandStatus::Completed);
    v["ok"] = ok;
    v["status"] = commandStatusName(res.status);
    v["accepted"] = res.accepted;
    v["completed"] = res.completed;
    v["message"] = res.message;
    if (!ok) {
        v["error"] = res.message;
    }
    return v;
}

std::string commandResultToJson(const psb::svc::ServiceCommandResult& res) {
    return serializeJson(commandResultToJsonValue(res));
}

Json::Value influxStatusToJsonValue(const psb::store::InfluxSinkStatus& s) {
    Json::Value v(Json::objectValue);
    v["enabled"] = s.enabled;
    v["connected"] = s.connected;
    v["pushedRows"] = static_cast<Json::Int64>(s.pushedRows);
    v["lagRows"] = static_cast<Json::Int64>(s.lagRows);
    v["lastPushMs"] = static_cast<Json::Int64>(s.lastPushMs);
    v["lastError"] = s.lastError;
    return v;
}

Json::Value influxConfigToJsonValue(const UiInfluxConfig& cfg) {
    Json::Value v(Json::objectValue);
    v["editable"] = cfg.editable;
    v["enabled"] = cfg.enabled;
    v["url"] = cfg.url;
    v["org"] = cfg.org;
    v["bucket"] = cfg.bucket;
    v["hasToken"] = cfg.hasToken;
    v["batchSize"] = cfg.batchSize;
    v["intervalMs"] = cfg.intervalMs;
    v["requestTimeoutSec"] = cfg.requestTimeoutSec;
    v["configPath"] = cfg.configPath;
    return v;
}

Json::Value retentionStatusToJsonValue(const psb::store::RetentionConfig& cfg,
                                       const psb::store::PruneResult& lastPrune) {
    Json::Value v(Json::objectValue);
    const int64_t lastDeleted = lastPrune.deletedChannelSamples +
                                lastPrune.deletedBoardSamples +
                                lastPrune.deletedRollups +
                                lastPrune.deletedEvents;
    v["rawRetentionDays"] = cfg.rawRetentionDays;
    v["rollupRetentionDays"] = cfg.rollupRetentionDays;
    v["lastPruneMs"] = static_cast<Json::Int64>(lastPrune.prunedAtMs);
    v["lastDeletedRows"] = static_cast<Json::Int64>(lastDeleted);
    return v;
}

Json::Value pruneResultToJsonValue(const psb::store::PruneResult& res,
                                   int64_t dbSizeBytes,
                                   int64_t sampleCount) {
    const int64_t totalDeleted = res.deletedChannelSamples +
                                 res.deletedBoardSamples +
                                 res.deletedRollups +
                                 res.deletedEvents;
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    v["deletedChannelSamples"] = static_cast<Json::Int64>(res.deletedChannelSamples);
    v["deletedBoardSamples"] = static_cast<Json::Int64>(res.deletedBoardSamples);
    v["deletedRollups"] = static_cast<Json::Int64>(res.deletedRollups);
    v["deletedEvents"] = static_cast<Json::Int64>(res.deletedEvents);
    v["totalDeleted"] = static_cast<Json::Int64>(totalDeleted);
    v["deletedRows"] = static_cast<Json::Int64>(totalDeleted);
    v["dbSizeBytes"] = static_cast<Json::Int64>(dbSizeBytes);
    v["sampleCount"] = static_cast<Json::Int64>(sampleCount);
    return v;
}

Json::Value healthToJsonValue(const UiHealthInfo& health) {
    Json::Value v(Json::objectValue);
    v["ok"] = health.ok;
    v["status"] = health.status;
    if (!health.instanceId.empty()) {
        v["instanceId"] = health.instanceId;
    }
    v["uptimeMs"] = static_cast<Json::Int64>(health.uptimeMs);
    v["boardsOnline"] = health.boardsOnline;
    v["boardsTotal"] = health.boardsTotal;
    v["sampleCount"] = static_cast<Json::Int64>(health.sampleCount);
    v["dbSizeBytes"] = static_cast<Json::Int64>(health.dbSizeBytes);
    v["topologyRevision"] = static_cast<Json::UInt64>(health.topologyRevision);
    v["eventSequence"] = static_cast<Json::UInt64>(health.eventSequence);
    v["influx"] = influxStatusToJsonValue(health.influx);
    v["retention"] = retentionStatusToJsonValue(health.retention, health.lastPrune);
    return v;
}

std::string healthToJson(const UiHealthInfo& health) {
    return serializeJson(healthToJsonValue(health));
}

Json::Value operatorIdentityToJsonValue(const psb::svc::OperatorIdentity& identity) {
    Json::Value v(Json::objectValue);
    v["id"] = identity.id;
    v["displayName"] = identity.displayName;
    v["credentialType"] = psb::svc::toString(identity.credentialType);
    Json::Value roles(Json::arrayValue);
    for (const auto role : identity.roles) {
        roles.append(psb::svc::toString(role));
    }
    v["roles"] = std::move(roles);
    return v;
}

std::string meToJson(const psb::svc::OperatorIdentity& identity) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    v["operator"] = operatorIdentityToJsonValue(identity);
    return serializeJson(v);
}

Json::Value writeLeaseSummaryToJsonValue(const psb::svc::WriteLeaseState& state) {
    Json::Value v(Json::objectValue);
    v["held"] = state.held;
    v["leaseId"] = state.leaseId;
    v["ownerId"] = state.ownerId;
    v["ownerDisplayName"] = state.ownerDisplayName;
    v["credentialType"] = state.credentialType;
    v["scope"] = state.scope;
    v["participantCount"] = state.participantCount;
    v["forceAcquired"] = state.forceAcquired;
    v["expiresAtUnixMs"] =
        static_cast<Json::Int64>(state.held ? timePointToEpochMs(state.expiresAt) : 0);
    v["ttlMs"] = static_cast<Json::Int64>(state.ttl.count());
    return v;
}

Json::Value writeLeaseToJsonValue(bool ok,
                                  const std::string& error,
                                  const psb::svc::WriteLeaseState& state) {
    Json::Value v = writeLeaseSummaryToJsonValue(state);
    v["ok"] = ok;
    v["error"] = error;
    return v;
}

std::string writeLeaseToJson(const psb::svc::WriteLeaseState& state) {
    return serializeJson(writeLeaseToJsonValue(true, "", state));
}

std::string writeLeaseToJson(const UiLeaseResult& result) {
    return serializeJson(writeLeaseToJsonValue(result.ok, result.error, result.state));
}

Json::Value authStatusToJsonValue(const UiAuthStatus& auth,
                                  const psb::svc::WriteLeaseState* lease,
                                  bool includeOk) {
    Json::Value v(Json::objectValue);
    if (includeOk) {
        v["ok"] = true;
    }
    v["authRequired"] = auth.authRequired;
    v["authenticated"] = auth.authenticated;
    v["allowWrites"] = auth.allowWrites;
    v["allowSharedWriteLease"] = auth.allowSharedWriteLease;
    v["canRead"] = auth.authenticated ? auth.canRead : false;
    v["canWrite"] = auth.authenticated ? auth.canWrite : false;
    v["canForceLease"] = auth.authenticated ? auth.canForceLease : false;
    if (auth.authenticated) {
        v["operator"] = operatorIdentityToJsonValue(auth.operatorIdentity);
    } else {
        v["operator"] = Json::nullValue;
    }
    if (lease != nullptr) {
        v["lease"] = (!auth.authRequired || auth.authenticated)
            ? writeLeaseSummaryToJsonValue(*lease)
            : Json::Value(Json::nullValue);
    }
    return v;
}

std::string authStatusToJson(const UiAuthStatus& auth, const psb::svc::WriteLeaseState* lease) {
    return serializeJson(authStatusToJsonValue(auth, lease, true));
}

Json::Value topologyToJsonValue(const psb::TopologyConfig& topo,
                                const std::string& topologyPath,
                                uint64_t revision) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    v["topologyPath"] = topologyPath;
    v["revision"] = static_cast<Json::UInt64>(revision);

    Json::Value buses(Json::arrayValue);
    for (const auto& bus : topo.buses) {
        Json::Value bv(Json::objectValue);
        bv["name"] = bus.name;
        bv["port"] = bus.port;
        bv["baudRate"] = bus.baudRate;
        Json::Value bds(Json::arrayValue);
        for (const auto& bd : bus.boards) {
            Json::Value bdv(Json::objectValue);
            bdv["boardId"] = bd.nickname;
            bdv["slaveId"] = bd.slaveId;
            Json::Value aliases(Json::arrayValue);
            for (const auto& al : bd.channelAliases) {
                aliases.append(al);
            }
            bdv["channelAliases"] = std::move(aliases);
            bds.append(std::move(bdv));
        }
        bv["boards"] = std::move(bds);
        buses.append(std::move(bv));
    }
    v["buses"] = std::move(buses);

    Json::Value groups(Json::arrayValue);
    for (const auto& grp : topo.groups) {
        Json::Value gv(Json::objectValue);
        gv["groupId"] = grp.name;
        Json::Value chs(Json::arrayValue);
        for (const auto& ch : grp.channels) {
            Json::Value cv(Json::objectValue);
            cv["boardId"] = ch.boardNickname;
            cv["ch"] = ch.channelIndex;
            cv["alias"] = ch.alias.empty() ? psb::defaultChannelAlias(ch.channelIndex) : ch.alias;
            chs.append(std::move(cv));
        }
        gv["channels"] = std::move(chs);
        groups.append(std::move(gv));
    }
    v["groups"] = std::move(groups);
    return v;
}

std::string topologyToJson(const psb::TopologyConfig& topo,
                           const std::string& topologyPath,
                           uint64_t revision) {
    return serializeJson(topologyToJsonValue(topo, topologyPath, revision));
}

Json::Value serviceEventToJsonValue(const psb::svc::ServiceEvent& ev, int64_t tsMs) {
    const int64_t effectiveMs = (tsMs >= 0) ? tsMs : timePointToEpochMs(ev.timestamp);
    Json::Value j(Json::objectValue);
    j["sequence"] = static_cast<Json::UInt64>(ev.sequence);
    j["tsMs"] = static_cast<Json::Int64>(effectiveMs);
    j["kind"] = static_cast<int>(ev.kind);
    j["source"] = ev.source;
    j["text"] = ev.text;
    return j;
}

std::string serviceEventToJson(const psb::svc::ServiceEvent& ev, int64_t tsMs) {
    return serializeJson(serviceEventToJsonValue(ev, tsMs));
}

Json::Value storedEventToJsonValue(const psb::store::StoredEvent& ev) {
    Json::Value j(Json::objectValue);
    j["eventId"] = static_cast<Json::Int64>(ev.eventId);
    j["sequence"] = static_cast<Json::UInt64>(ev.seq);
    j["tsMs"] = static_cast<Json::Int64>(ev.tsMs);
    j["kind"] = ev.kind;
    j["source"] = ev.source;
    j["text"] = ev.text;
    return j;
}

Json::Value snapshotToJsonValue(const psb::svc::ServiceSnapshot& snap,
                                int64_t tsMs,
                                const psb::store::InfluxSinkStatus& influx,
                                const psb::TopologyConfig* topoCfg) {
    Json::Value root(Json::objectValue);
    root["ok"] = true;
    root["tsMs"] = static_cast<Json::Int64>(tsMs);
    root["serviceInstanceId"] = snap.serviceInstanceId;
    root["topologyPath"] = snap.topologyPath;
    root["topologyRevision"] = static_cast<Json::UInt64>(snap.topologyRevision);
    root["eventSequence"] = static_cast<Json::UInt64>(snap.eventSequence);
    root["influx"] = influxStatusToJsonValue(influx);

    auto findTopoBoard = [&](const std::string& boardId) -> const psb::svc::TopologyBoardSnapshot* {
        for (const auto& tb : snap.topology.boards) {
            if (tb.boardId == boardId) {
                return &tb;
            }
        }
        return nullptr;
    };

    auto findCfgBoard = [&](const std::string& boardId,
                            std::string& outBusName,
                            const std::vector<std::string>*& outAliases) -> bool {
        if (!topoCfg) {
            return false;
        }
        for (const auto& bus : topoCfg->buses) {
            for (const auto& bd : bus.boards) {
                if (bd.nickname == boardId) {
                    outBusName = bus.name;
                    outAliases = &bd.channelAliases;
                    return true;
                }
            }
        }
        return false;
    };

    Json::Value boards(Json::arrayValue);
    for (const auto& b : snap.boards) {
        Json::Value bv(Json::objectValue);
        bv["boardId"] = b.boardId;
        bv["port"] = b.port;
        bv["baudRate"] = b.baudRate;
        bv["slaveId"] = b.slaveId;
        bv["state"] = boardStateName(b.state);
        bv["lastError"] = b.lastError;

        std::string busName;
        const std::vector<std::string>* aliasesPtr = nullptr;
        if (const auto* tb = findTopoBoard(b.boardId)) {
            busName = tb->busName;
            aliasesPtr = &tb->channelNames;
        } else {
            (void)findCfgBoard(b.boardId, busName, aliasesPtr);
        }
        bv["busName"] = busName;
        Json::Value aliasesJson(Json::arrayValue);
        if (aliasesPtr) {
            for (const auto& al : *aliasesPtr) {
                aliasesJson.append(al);
            }
        }
        bv["channelAliases"] = std::move(aliasesJson);

        const auto& si = b.systemInfo;
        const double iScale = std::pow(10.0, static_cast<double>(si.currentUnitExp));

        Json::Value sys(Json::objectValue);
        sys["protoMajor"] = si.protoMajor;
        sys["protoMinor"] = si.protoMinor;
        sys["variantId"] = si.variantId;
        sys["variantName"] = psb::catalog::variantName(si.variantId);
        sys["hwRevision"] = si.boardHwRevision;
        sys["hwRevisionLabel"] = psb::catalog::hwRevisionLabel(si.boardHwRevision);
        sys["sysCapFlags"] = si.sysCapFlags;
        sys["supportedChannels"] = si.supportedChannels;
        sys["activeChMask"] = si.activeChMask;
        sys["boardTempC"] = static_cast<double>(si.boardTempRaw) * 0.1;
        sys["boardTempRaw"] = si.boardTempRaw;
        sys["boardHumidityPct"] = static_cast<double>(si.boardHumidityRaw) * 0.1;
        sys["boardHumidityRaw"] = si.boardHumidityRaw;
        sys["uptimeSec"] = static_cast<Json::UInt64>(si.uptimeSec);
        sys["fwVersion"] = static_cast<Json::UInt64>(si.fwVersion);
        sys["activeOpMode"] = psb::opModeName(si.activeOpMode);
        sys["sysStatus"] = si.sysStatus;
        sys["faultCause"] = si.faultCause;
        sys["voltageUnitExp"] = si.voltageUnitExp;
        sys["currentUnitExp"] = si.currentUnitExp;
        bv["system"] = std::move(sys);

        const auto ext = b.extEnv();
        Json::Value ev(Json::objectValue);
        ev["supported"] = ext.supported;
        ev["valid"] = si.hasExtEnvValidData();
        ev["status"] = ext.status;
        ev["statusText"] = psb::formatExtEnvStatus(ext.status);
        ev["pollIntervalSec"] = ext.pollIntervalSec;
        ev["temperatureRaw"] = ext.temperatureRaw;
        ev["humidityRaw"] = ext.humidityRaw;
        ev["pressureRaw"] = ext.pressureRaw;
        if (auto tc = si.extEnvTempC()) ev["temperatureC"] = *tc; else ev["temperatureC"] = Json::nullValue;
        if (auto rh = si.extEnvHumidityPct()) ev["humidityPct"] = *rh; else ev["humidityPct"] = Json::nullValue;
        if (auto pr = si.extEnvPressureHpa()) ev["pressureHpa"] = *pr; else ev["pressureHpa"] = Json::nullValue;
        bv["extEnv"] = std::move(ev);

        Json::Value scfg(Json::objectValue);
        scfg["operatingMode"] = psb::opModeName(b.systemConfig.operatingMode);
        scfg["startupChannelPolicy"] = b.systemConfig.startupChannelPolicy;
        scfg["slaveAddr"] = b.systemConfig.slaveAddr;
        scfg["baudRateCode"] = b.systemConfig.baudRateCode;
        scfg["extEnvPollIntervalSec"] = b.systemConfig.extEnvPollIntervalSec;
        bv["systemConfig"] = std::move(scfg);

        Json::Value chs(Json::arrayValue);
        for (const auto& ch : b.channels) {
            Json::Value cv(Json::objectValue);
            const uint16_t caps = ch.capabilityFlags != 0 ? ch.capabilityFlags : ch.live.chCapFlags;
            const bool isOn = psb::channelIsOn(
                (caps & CH_CAP_OUTPUT_ENABLE) != 0,
                (caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0,
                (ch.live.status & psb::ChStatus::OUTPUT_ENABLE_ACTIVE) != 0,
                (ch.live.status & psb::ChStatus::OUTPUT_DRIVE_NONZERO) != 0);

            cv["ch"] = ch.channelIndex;
            cv["name"] = ch.name;
            cv["online"] = ch.online;
            cv["capabilityFlags"] = caps;
            cv["isOn"] = isOn;
            cv["voltageV"] = ch.measuredVoltageV(si.voltageUnitExp);
            cv["voltageRaw"] = ch.live.voltageRaw;
            cv["currentA"] = ch.measuredCurrentA(si.currentUnitExp);
            cv["currentRaw"] = ch.live.currentRaw;
            cv["targetVoltageV"] = psb::reg::voltageToV(ch.config.configuredTargetVRaw, si.voltageUnitExp);
            cv["targetVoltageRaw"] = ch.config.configuredTargetVRaw;
            cv["opTargetVoltageV"] = psb::reg::voltageToV(ch.live.operationalTargetVoltageRaw, si.voltageUnitExp);
            cv["opTargetVoltageRaw"] = ch.live.operationalTargetVoltageRaw;
            cv["status"] = ch.live.status;
            cv["activeFault"] = ch.live.activeFault;
            cv["faultHistory"] = ch.live.faultHistory;
            cv["lastProtOutputAction"] = ch.live.lastProtOutputAction;
            cv["retryCount"] = ch.live.retryCount;
            cv["cooldownSec"] = ch.live.cooldownSec;
            cv["lastFaultTimestamp"] = static_cast<Json::UInt64>(ch.live.lastFaultTimestamp);
            cv["rawAdcVoltage"] = ch.live.rawAdcVoltage;
            cv["rawAdcCurrent"] = ch.live.rawAdcCurrent;

            Json::Value cfg(Json::objectValue);
            cfg["configuredTargetVRaw"] = ch.config.configuredTargetVRaw;
            cfg["outputEnabledCfg"] = ch.config.outputEnabledCfg;
            cfg["rampUpStepRaw"] = ch.config.rampUpStepRaw;
            cfg["rampUpStepV"] = psb::reg::voltageToV(static_cast<int32_t>(ch.config.rampUpStepRaw), si.voltageUnitExp);
            cfg["rampUpInterval"] = ch.config.rampUpInterval;
            cfg["rampDownStepRaw"] = ch.config.rampDownStepRaw;
            cfg["rampDownStepV"] = psb::reg::voltageToV(static_cast<int32_t>(ch.config.rampDownStepRaw), si.voltageUnitExp);
            cfg["rampDownInterval"] = ch.config.rampDownInterval;
            cfg["recoveryPolicy"] = psb::recoveryPolicyName(ch.config.recoveryPolicyMode);
            cfg["autoRetryDelay"] = ch.config.autoRetryDelay;
            cfg["autoRetryMaxCount"] = ch.config.autoRetryMaxCount;
            cfg["autoRetryWindow"] = ch.config.autoRetryWindow;
            cfg["currentSafeBandPct"] = ch.config.currentSafeBandPct;
            cfg["iProtMode"] = psb::protectionModeName(ch.config.iProtMode);
            cfg["iProtOutputAction"] = psb::outputActionName(ch.config.iProtOutputAction);
            cfg["iLimitThresholdRaw"] = ch.config.iLimitThresholdRaw;
            cfg["iLimitThresholdA"] = static_cast<double>(ch.config.iLimitThresholdRaw) * iScale;
            cfg["derateStepRaw"] = ch.config.derateStepRaw;
            cfg["derateStepV"] = psb::reg::voltageToV(static_cast<int32_t>(ch.config.derateStepRaw), si.voltageUnitExp);
            cv["config"] = std::move(cfg);

            Json::Value cal(Json::objectValue);
            cal["outCalK"] = ch.calibration.outCalK;
            cal["outCalKExp"] = ch.calibration.outCalKExp;
            cal["outCalB"] = ch.calibration.outCalB;
            cal["measVCalK"] = ch.calibration.measVCalK;
            cal["measVCalKExp"] = ch.calibration.measVCalKExp;
            cal["measVCalB"] = ch.calibration.measVCalB;
            cal["measICalK"] = ch.calibration.measICalK;
            cal["measICalKExp"] = ch.calibration.measICalKExp;
            cal["measICalB"] = ch.calibration.measICalB;
            cv["calibration"] = std::move(cal);

            chs.append(std::move(cv));
        }
        bv["channels"] = std::move(chs);
        boards.append(std::move(bv));
    }
    root["boards"] = std::move(boards);

    Json::Value buses(Json::arrayValue);
    if (topoCfg != nullptr && (!topoCfg->buses.empty() || snap.topology.boards.empty())) {
        for (const auto& bus : topoCfg->buses) {
            Json::Value busVal(Json::objectValue);
            busVal["name"] = bus.name;
            busVal["port"] = bus.port;
            busVal["baudRate"] = bus.baudRate;
            Json::Value bIds(Json::arrayValue);
            for (const auto& bd : bus.boards) {
                bIds.append(bd.nickname);
            }
            busVal["boardIds"] = std::move(bIds);
            buses.append(std::move(busVal));
        }
    } else {
        struct BusAccum {
            std::string name;
            std::string port;
            int baudRate = 115200;
            std::vector<std::string> boardIds;
        };
        std::vector<BusAccum> acc;
        for (const auto& tb : snap.topology.boards) {
            auto it = std::find_if(acc.begin(), acc.end(), [&](const BusAccum& x) {
                return x.port == tb.port && x.name == tb.busName;
            });
            if (it == acc.end()) {
                acc.push_back({tb.busName, tb.port, tb.baudRate, {tb.boardId}});
            } else {
                it->boardIds.push_back(tb.boardId);
            }
        }
        for (const auto& bus : acc) {
            Json::Value busVal(Json::objectValue);
            busVal["name"] = bus.name;
            busVal["port"] = bus.port;
            busVal["baudRate"] = bus.baudRate;
            Json::Value bIds(Json::arrayValue);
            for (const auto& bid : bus.boardIds) {
                bIds.append(bid);
            }
            busVal["boardIds"] = std::move(bIds);
            buses.append(std::move(busVal));
        }
    }
    root["buses"] = std::move(buses);

    Json::Value groups(Json::arrayValue);
    for (const auto& grp : snap.topology.groups) {
        Json::Value gv(Json::objectValue);
        gv["groupId"] = grp.groupId;
        Json::Value gchs(Json::arrayValue);
        for (const auto& gc : grp.channels) {
            Json::Value gcv(Json::objectValue);
            gcv["groupChannelId"] = gc.groupChannelId;
            gcv["alias"] = gc.alias;
            gcv["boardId"] = gc.boardId;
            gcv["ch"] = gc.channelIndex;
            gchs.append(std::move(gcv));
        }
        gv["channels"] = std::move(gchs);
        groups.append(std::move(gv));
    }
    root["groups"] = std::move(groups);

    return root;
}

std::string snapshotToJson(const psb::svc::ServiceSnapshot& snap,
                           int64_t tsMs,
                           const psb::store::InfluxSinkStatus& influx,
                           const psb::TopologyConfig* topoCfg) {
    return serializeJson(snapshotToJsonValue(snap, tsMs, influx, topoCfg));
}

std::string bootstrapToJson(const psb::svc::ServiceSnapshot& snap,
                            int64_t tsMs,
                            const psb::store::InfluxSinkStatus& influx,
                            const psb::TopologyConfig* topoCfg,
                            const UiAuthStatus& auth,
                            const psb::svc::WriteLeaseState& lease) {
    Json::Value root = snapshotToJsonValue(snap, tsMs, influx, topoCfg);
    root["auth"] = authStatusToJsonValue(auth, nullptr, false);
    root["lease"] = writeLeaseSummaryToJsonValue(lease);
    return serializeJson(root);
}

Json::Value seriesToJsonValue(const psb::store::SeriesResult& series) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    v["boardId"] = series.boardId;
    v["ch"] = series.ch;
    v["tier"] = series.tier;
    v["voltageUnitExp"] = series.voltageUnitExp;
    v["currentUnitExp"] = series.currentUnitExp;

    Json::Value pts(Json::arrayValue);
    for (const auto& p : series.points) {
        Json::Value pv(Json::objectValue);
        pv["tsMs"] = static_cast<Json::Int64>(p.tsMs);
        pv["sampleCount"] = static_cast<Json::Int64>(p.sampleCount);
        pv["vMin"] = p.vMin;
        pv["vMax"] = p.vMax;
        pv["vAvg"] = p.vAvg;
        pv["targetV"] = p.targetV;
        pv["iMinA"] = p.iMinA;
        pv["iMaxA"] = p.iMaxA;
        pv["iAvgA"] = p.iAvgA;
        pv["statusOr"] = p.statusOr;
        pv["faultOr"] = p.faultOr;
        pts.append(std::move(pv));
    }
    v["points"] = std::move(pts);

    Json::Value env(Json::arrayValue);
    for (const auto& e : series.env) {
        Json::Value ev(Json::objectValue);
        ev["tsMs"] = static_cast<Json::Int64>(e.tsMs);
        ev["boardTempC"] = e.boardTempC;
        ev["boardRhPct"] = e.boardRhPct;
        if (e.extTempC) ev["extTempC"] = *e.extTempC; else ev["extTempC"] = Json::nullValue;
        if (e.extRhPct) ev["extRhPct"] = *e.extRhPct; else ev["extRhPct"] = Json::nullValue;
        if (e.extPressHpa) ev["extPressHpa"] = *e.extPressHpa; else ev["extPressHpa"] = Json::nullValue;
        ev["extStatus"] = e.extStatus;
        env.append(std::move(ev));
    }
    v["env"] = std::move(env);
    return v;
}

Json::Value histogramToJsonValue(const psb::store::HistogramResult& h) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    v["boardId"] = h.boardId;
    v["ch"] = h.ch;
    v["voltageUnitExp"] = h.voltageUnitExp;
    v["currentUnitExp"] = h.currentUnitExp;
    v["voltage"] = axisHistogramToJsonValue(h.voltage);
    v["current"] = axisHistogramToJsonValue(h.current);
    return v;
}

Json::Value episodesToJsonValue(const std::vector<psb::store::SearchEpisode>& episodes) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    Json::Value arr(Json::arrayValue);
    for (const auto& ep : episodes) {
        Json::Value ev(Json::objectValue);
        ev["kind"] = ep.kind;
        ev["boardId"] = ep.boardId;
        ev["ch"] = ep.ch;
        ev["startMs"] = static_cast<Json::Int64>(ep.startMs);
        ev["endMs"] = static_cast<Json::Int64>(ep.endMs);
        ev["durationMs"] = static_cast<Json::Int64>(ep.durationMs);
        ev["sampleCount"] = static_cast<Json::Int64>(ep.sampleCount);
        ev["peakIA"] = ep.peakIA;
        ev["peakV"] = ep.peakV;
        ev["maxVErrV"] = ep.maxVErrV;
        ev["statusOr"] = ep.statusOr;
        ev["faultOr"] = ep.faultOr;
        ev["summary"] = ep.summary;
        arr.append(std::move(ev));
    }
    v["episodes"] = std::move(arr);
    return v;
}

Json::Value storedEventsToJsonValue(const std::vector<psb::store::StoredEvent>& events) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    Json::Value arr(Json::arrayValue);
    for (const auto& ev : events) {
        arr.append(storedEventToJsonValue(ev));
    }
    v["events"] = std::move(arr);
    return v;
}

Json::Value serialPortsToJsonValue(const std::vector<psb::svc::SerialPortEntry>& ports,
                                   const std::vector<int>& baudRates) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    Json::Value pArr(Json::arrayValue);
    for (const auto& p : ports) {
        Json::Value pv(Json::objectValue);
        pv["port"] = p.port;
        pv["inUse"] = p.inUse;
        pv["busName"] = p.busName;
        pv["baudRate"] = p.baudRate;
        pArr.append(std::move(pv));
    }
    v["ports"] = std::move(pArr);
    Json::Value bArr(Json::arrayValue);
    for (int b : baudRates) {
        bArr.append(b);
    }
    v["baudRates"] = std::move(bArr);
    return v;
}

Json::Value serialScanToJsonValue(const std::vector<psb::DiscoveredBoard>& discovered) {
    Json::Value v(Json::objectValue);
    v["ok"] = true;
    Json::Value arr(Json::arrayValue);
    for (const auto& d : discovered) {
        Json::Value dv(Json::objectValue);
        dv["slaveId"] = d.slaveId;
        dv["variantId"] = d.variantId;
        dv["variantName"] = d.variantName;
        dv["hwRevision"] = d.hwRevision;
        dv["hwRevisionLabel"] = d.hwRevisionLabel;
        dv["fwVersion"] = static_cast<Json::UInt64>(d.fwVersion);
        dv["supportedChannels"] = d.supportedChannels;
        arr.append(std::move(dv));
    }
    v["discovered"] = std::move(arr);
    return v;
}

} // namespace psb::ui
