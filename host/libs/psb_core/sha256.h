#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace psb::svc {

std::array<uint8_t, 32> sha256Bytes(const uint8_t* data, size_t len);
std::string sha256Hex(std::string_view input);
std::string formatSha256Prefixed(std::string_view input);
bool constantTimeEquals(std::string_view lhs, std::string_view rhs);

} // namespace psb::svc
