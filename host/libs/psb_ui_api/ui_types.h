#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace psb::ui {

namespace detail {

inline bool asciiEqualsIgnoreCase(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (size_t i = 0; i < lhs.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
            std::tolower(static_cast<unsigned char>(rhs[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace detail

struct UiRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;
    std::string body;
    bool peerIsLocal = true;

    std::optional<std::string> findHeader(std::string_view name) const {
        for (const auto& [k, v] : headers) {
            if (detail::asciiEqualsIgnoreCase(k, name)) {
                return v;
            }
        }
        return std::nullopt;
    }

    std::string headerValue(std::string_view name, const std::string& fallback = {}) const {
        if (auto found = findHeader(name)) {
            return *found;
        }
        return fallback;
    }

    std::optional<std::string> findQuery(std::string_view key) const {
        const auto it = query.find(std::string(key));
        if (it == query.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    std::string queryParam(std::string_view key, const std::string& fallback = {}) const {
        const auto it = query.find(std::string(key));
        if (it == query.end() || it->second.empty()) {
            return fallback;
        }
        return it->second;
    }
};

struct UiResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
    std::map<std::string, std::string> headers;
    bool isBinary = false;
};

} // namespace psb::ui
