#pragma once

#include <optional>
#include <string>

namespace psb::gateway {

std::optional<std::string> optionalStringFromBody(const std::string& body, const std::string& key);
std::string expectedLeaseIdFromBody(const std::string& body);

} // namespace psb::gateway
