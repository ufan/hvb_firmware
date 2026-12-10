#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0
//
// Per-process isolated temporary directory helper for CTest suites so
// concurrent test runs across git worktrees or subagents never collide on
// Unix domain sockets or TOML fixtures.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace psb::test {

inline const std::filesystem::path& processTempDir() {
    struct ScopedTempDir {
        std::filesystem::path dir;

        ScopedTempDir() {
#ifdef _WIN32
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            dir = std::filesystem::temp_directory_path() /
                  ("psb_t_" + std::to_string(_getpid()) + "_" + std::to_string(stamp));
            std::filesystem::create_directories(dir);
#else
            // Keep prefix short (/tmp/psb_t_XXXXXX = 17 chars) so Unix-domain
            // socket paths stay comfortably below Linux sun_path's 108-byte limit.
            char tmpl[] = "/tmp/psb_t_XXXXXX";
            if (::mkdtemp(tmpl) != nullptr) {
                dir = tmpl;
            } else {
                auto base = (std::filesystem::temp_directory_path() / "psb_t_XXXXXX").string();
                std::string buf(base.begin(), base.end());
                if (::mkdtemp(buf.data()) == nullptr) {
                    throw std::runtime_error("mkdtemp failed for test temp directory");
                }
                dir = buf;
            }
#endif
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    };

    static const ScopedTempDir instance;
    return instance.dir;
}

inline std::string tempPath(const std::string& name) {
    return (processTempDir() / name).string();
}

} // namespace psb::test
