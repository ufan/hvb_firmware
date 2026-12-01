#include "gateway_request_json.h"

#include <json/json.h>

#include <cctype>
#include <limits>
#include <memory>

namespace psb::gateway {

namespace {

bool isBlank(const std::string& body) {
    for (const auto ch : body) {
        if (std::isspace(static_cast<unsigned char>(ch)) == 0) {
            return false;
        }
    }
    return true;
}

bool parseStrictJsonObject(const std::string& body, Json::Value* outRoot) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    builder["strictRoot"] = true;
    builder["allowDroppedNullPlaceholders"] = false;
    builder["allowNumericKeys"] = false;
    builder["failIfExtra"] = true;
    builder["rejectDupKeys"] = true;

    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errors;
    if (!reader->parse(body.data(), body.data() + body.size(), outRoot, &errors)) {
        return false;
    }
    return outRoot->isObject();
}

} // namespace

RequestJsonStringParse stringParseFromBody(const std::string& body, const std::string& key) {
    if (isBlank(body)) {
        return {RequestJsonStringStatus::EmptyBody, {}};
    }
    if (key.empty()) {
        return {RequestJsonStringStatus::Invalid, {}};
    }

    Json::Value root;
    if (!parseStrictJsonObject(body, &root)) {
        return {RequestJsonStringStatus::Invalid, {}};
    }
    if (!root.isMember(key)) {
        return {RequestJsonStringStatus::Missing, {}};
    }
    const Json::Value& field = root[key];
    if (!field.isString()) {
        return {RequestJsonStringStatus::Invalid, {}};
    }
    return {RequestJsonStringStatus::Present, field.asString()};
}

RequestJsonStringParse expectedLeaseIdParseFromBody(const std::string& body) {
    auto parse = stringParseFromBody(body, "expectedLeaseId");
    if (parse.status == RequestJsonStringStatus::Present && parse.value.empty()) {
        parse.status = RequestJsonStringStatus::Invalid;
    }
    return parse;
}

std::optional<std::string> optionalStringFromBody(const std::string& body, const std::string& key) {
    const auto parse = stringParseFromBody(body, key);
    if (parse.status != RequestJsonStringStatus::Present) {
        return std::nullopt;
    }
    return parse.value;
}

std::optional<int> optionalIntFromBody(const std::string& body, const std::string& key) {
    if (isBlank(body) || key.empty()) {
        return std::nullopt;
    }

    Json::Value root;
    if (!parseStrictJsonObject(body, &root) || !root.isMember(key)) {
        return std::nullopt;
    }
    const Json::Value& field = root[key];
    if (field.isBool() || !field.isIntegral()) {
        return std::nullopt;
    }
    if (field.isUInt64()) {
        const auto val = field.asUInt64();
        if (val > static_cast<Json::UInt64>(std::numeric_limits<int>::max())) {
            return std::nullopt;
        }
        return static_cast<int>(val);
    }
    const auto val = field.asInt64();
    if (val < static_cast<Json::Int64>(std::numeric_limits<int>::min()) ||
        val > static_cast<Json::Int64>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }
    return static_cast<int>(val);
}

std::string expectedLeaseIdFromBody(const std::string& body) {
    const auto parse = expectedLeaseIdParseFromBody(body);
    if (parse.status != RequestJsonStringStatus::Present) {
        return "";
    }
    return parse.value;
}

} // namespace psb::gateway
