// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "platform_paths.h"

#include <cstdlib>
#include <filesystem>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <limits.h>
#include <pwd.h>
#include <unistd.h>
#endif

namespace psb {

std::string homeDir() {
#if defined(_WIN32)
    const char* hd = std::getenv("USERPROFILE");
    if (hd && *hd) return hd;
    return ".";
#else
    const char* hd = std::getenv("HOME");
    if (hd && *hd) return hd;
    struct passwd* pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : ".";
#endif
}

std::string defaultPsbConfigDir() {
#if defined(_WIN32)
    const char* appdata = std::getenv("APPDATA");
    if (appdata && *appdata) {
        return (std::filesystem::path(appdata) / "Jianwei" / "PSB").string();
    }
    return (std::filesystem::path(homeDir()) / "AppData" / "Roaming" / "Jianwei" / "PSB").string();
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        return (std::filesystem::path(xdg) / "psb").string();
    }
    return (std::filesystem::path(homeDir()) / ".config" / "psb").string();
#endif
}

std::string defaultPsbDataDir() {
#if defined(_WIN32)
    const char* local = std::getenv("LOCALAPPDATA");
    if (local && *local) {
        return (std::filesystem::path(local) / "Jianwei" / "PSB").string();
    }
    return (std::filesystem::path(homeDir()) / "AppData" / "Local" / "Jianwei" / "PSB").string();
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && *xdg) {
        return (std::filesystem::path(xdg) / "psb").string();
    }
    return (std::filesystem::path(homeDir()) / ".local" / "share" / "psb").string();
#endif
}

std::string legacyTopologyPath() {
    return (std::filesystem::path(homeDir()) / ".psb_demo_app" / "topology.toml").string();
}

std::string defaultTopologyPath() {
    const auto modern = std::filesystem::path(defaultPsbConfigDir()) / "topology.toml";
    std::error_code ec;
    if (std::filesystem::exists(modern, ec)) {
        return modern.string();
    }
    const auto legacy = std::filesystem::path(legacyTopologyPath());
    if (std::filesystem::exists(legacy, ec)) {
        return legacy.string();
    }
    return modern.string();
}

std::string defaultTelemetryPushPath() {
    return (std::filesystem::path(defaultPsbConfigDir()) / "telemetry_push.toml").string();
}

std::string defaultTelemetryDbPath() {
    return (std::filesystem::path(defaultPsbDataDir()) / "telemetry.sqlite").string();
}

std::string executableDir() {
#if defined(_WIN32)
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (len == 0) return ".";
    return std::filesystem::path(buf).parent_path().string();
#else
    char buf[PATH_MAX]{};
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    return std::filesystem::path(buf).parent_path().string();
#endif
}

} // namespace psb
