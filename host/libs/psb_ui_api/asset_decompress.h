#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace psb::ui {

bool gunzipAssetBytes(const uint8_t* data, size_t size, std::string& out);
std::string guessMimeType(std::string_view path);

} // namespace psb::ui
