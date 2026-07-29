#pragma once

#include <optional>
#include <string>

namespace psb::gateway {

enum class RequestJsonStringStatus {
    EmptyBody,
    Missing,
    Present,
    Invalid,
};

struct RequestJsonStringParse {
    RequestJsonStringStatus status = RequestJsonStringStatus::Invalid;
    std::string value;
};

RequestJsonStringParse stringParseFromBody(const std::string& body, const std::string& key);
RequestJsonStringParse expectedLeaseIdParseFromBody(const std::string& body);
std::optional<std::string> optionalStringFromBody(const std::string& body, const std::string& key);
std::optional<int> optionalIntFromBody(const std::string& body, const std::string& key);
std::string expectedLeaseIdFromBody(const std::string& body);

} // namespace psb::gateway
