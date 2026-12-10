// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0
//
// Zero-external-DLL MinGW-compatible static WebView2 loader.
// Implements the CoreWebView2 entrypoints declared in WebView2.h by checking
// an optional side-by-side WebView2Loader.dll first and otherwise locating
// Microsoft Edge WebView2 Runtime's EmbeddedBrowserWebView.dll via Registry.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "WebView2.h"
#pragma GCC diagnostic pop

#include <algorithm>
#include <array>
#include <cwchar>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kWebView2ClientStateSubKey[] =
    L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";

std::wstring appendPathSeparator(std::wstring path) {
    if (!path.empty() && path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    return path;
}

const wchar_t* embeddedDllRelPath() {
#if defined(__aarch64__) || defined(_M_ARM64)
    return L"EBWebView\\arm64\\EmbeddedBrowserWebView.dll";
#elif defined(__x86_64__) || defined(_M_X64)
    return L"EBWebView\\x64\\EmbeddedBrowserWebView.dll";
#else
    return L"EBWebView\\x86\\EmbeddedBrowserWebView.dll";
#endif
}

std::wstring queryRegString(HKEY root, const wchar_t* subKey, REGSAM samFlags, const wchar_t* valueName) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | samFlags, &hkey) != ERROR_SUCCESS) {
        return {};
    }
    DWORD bytes = 0;
    DWORD type = 0;
    std::wstring result;
    if (RegQueryValueExW(hkey, valueName, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > sizeof(wchar_t)) {
        std::wstring buf(bytes / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(hkey, valueName, nullptr, &type,
                             reinterpret_cast<LPBYTE>(buf.data()), &bytes) == ERROR_SUCCESS) {
            while (!buf.empty() && buf.back() == L'\0') {
                buf.pop_back();
            }
            result = std::move(buf);
        }
    }
    RegCloseKey(hkey);
    return result;
}

bool findInstalledWebView2(std::wstring& ebDirOut, std::wstring* versionOut = nullptr) {
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        for (REGSAM wowFlag : {REGSAM(KEY_WOW64_32KEY), REGSAM(KEY_WOW64_64KEY)}) {
            std::wstring dir = queryRegString(root, kWebView2ClientStateSubKey, wowFlag, L"EBWebView");
            if (!dir.empty()) {
                ebDirOut = std::move(dir);
                if (versionOut) {
                    *versionOut = queryRegString(root, kWebView2ClientStateSubKey, wowFlag, L"pv");
                }
                return true;
            }
        }
    }
    return false;
}

HMODULE loadEmbeddedBrowserDll(PCWSTR browserExecutableFolder, int& runtimeTypeOut) {
    if (browserExecutableFolder && *browserExecutableFolder != L'\0') {
        runtimeTypeOut = 1;
        const std::wstring base = appendPathSeparator(browserExecutableFolder);
        for (const std::wstring& candidate : {base + L"EmbeddedBrowserWebView.dll",
                                              base + embeddedDllRelPath()}) {
            if (HMODULE dll = LoadLibraryW(candidate.c_str())) {
                return dll;
            }
        }
        return nullptr;
    }

    std::wstring ebDir;
    if (!findInstalledWebView2(ebDir)) {
        return nullptr;
    }
    runtimeTypeOut = 0;
    const std::wstring dllPath = appendPathSeparator(ebDir) + embeddedDllRelPath();
    return LoadLibraryW(dllPath.c_str());
}

std::array<unsigned int, 4> parseVersionTuple(PCWSTR versionStr, bool& ok) {
    std::array<unsigned int, 4> parts{{0, 0, 0, 0}};
    ok = false;
    if (!versionStr || *versionStr == L'\0') {
        return parts;
    }
    const wchar_t* p = versionStr;
    size_t idx = 0;
    while (*p != L'\0' && idx < 4) {
        if (*p < L'0' || *p > L'9') {
            return parts;
        }
        unsigned long val = 0;
        while (*p >= L'0' && *p <= L'9') {
            val = val * 10u + static_cast<unsigned long>(*p - L'0');
            ++p;
        }
        parts[idx++] = static_cast<unsigned int>(val);
        if (*p == L'.') {
            ++p;
            if (*p == L'\0') {
                return parts;
            }
        } else if (*p != L'\0') {
            return parts;
        }
    }
    ok = (idx > 0 && *p == L'\0');
    return parts;
}

}  // namespace

STDAPI CreateCoreWebView2EnvironmentWithOptions(
    PCWSTR browserExecutableFolder,
    PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler) {
    if (!environmentCreatedHandler) {
        return E_POINTER;
    }

    // 1. Respect an explicit side-by-side WebView2Loader.dll if present.
    if (HMODULE loaderDll = LoadLibraryW(L"WebView2Loader.dll")) {
        using LoaderCreateEnvFn = HRESULT(STDMETHODCALLTYPE*)(
            PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
        auto fn = reinterpret_cast<LoaderCreateEnvFn>(
            GetProcAddress(loaderDll, "CreateCoreWebView2EnvironmentWithOptions"));
#pragma GCC diagnostic pop
        if (fn) {
            return fn(browserExecutableFolder, userDataFolder, environmentOptions,
                      environmentCreatedHandler);
        }
        FreeLibrary(loaderDll);
    }

    // 2. Otherwise locate EmbeddedBrowserWebView.dll directly from Edge WebView2 Runtime.
    int runtimeType = 0;
    HMODULE clientDll = loadEmbeddedBrowserDll(browserExecutableFolder, runtimeType);
    if (!clientDll) {
        const DWORD err = GetLastError();
        return err ? HRESULT_FROM_WIN32(err) : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    using CreateInternalFn = HRESULT(STDMETHODCALLTYPE*)(
        bool, int, PCWSTR, IUnknown*,
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
    using DllCanUnloadNowFn = HRESULT(STDMETHODCALLTYPE*)();

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
    auto createFn = reinterpret_cast<CreateInternalFn>(
        GetProcAddress(clientDll, "CreateWebViewEnvironmentWithOptionsInternal"));
    auto canUnloadFn = reinterpret_cast<DllCanUnloadNowFn>(
        GetProcAddress(clientDll, "DllCanUnloadNow"));
#pragma GCC diagnostic pop

    if (!createFn) {
        FreeLibrary(clientDll);
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    IUnknown* unknownOptions = static_cast<IUnknown*>(environmentOptions);
    HRESULT hr = createFn(true, runtimeType, userDataFolder, unknownOptions,
                          environmentCreatedHandler);

    // Keep EmbeddedBrowserWebView.dll pinned while async COM callbacks are pending;
    // only unload if COM explicitly reports S_OK.
    if (canUnloadFn && canUnloadFn() == S_OK) {
        FreeLibrary(clientDll);
    }
    return hr;
}

STDAPI CreateCoreWebView2Environment(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler) {
    return CreateCoreWebView2EnvironmentWithOptions(nullptr, nullptr, nullptr,
                                                    environmentCreatedHandler);
}

STDAPI GetAvailableCoreWebView2BrowserVersionString(PCWSTR browserExecutableFolder,
                                                   LPWSTR* versionInfo) {
    if (!versionInfo) {
        return E_POINTER;
    }
    *versionInfo = nullptr;

    if (HMODULE loaderDll = LoadLibraryW(L"WebView2Loader.dll")) {
        using GetVerFn = HRESULT(STDMETHODCALLTYPE*)(PCWSTR, LPWSTR*);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
        auto fn = reinterpret_cast<GetVerFn>(
            GetProcAddress(loaderDll, "GetAvailableCoreWebView2BrowserVersionString"));
#pragma GCC diagnostic pop
        if (fn) {
            HRESULT hr = fn(browserExecutableFolder, versionInfo);
            FreeLibrary(loaderDll);
            return hr;
        }
        FreeLibrary(loaderDll);
    }

    std::wstring ebDir;
    std::wstring pv;
    if (browserExecutableFolder && *browserExecutableFolder != L'\0') {
        const std::wstring base = appendPathSeparator(browserExecutableFolder);
        if (GetFileAttributesW((base + L"EmbeddedBrowserWebView.dll").c_str()) ==
            INVALID_FILE_ATTRIBUTES) {
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }
        pv = L"0.0.0.0";
    } else if (!findInstalledWebView2(ebDir, &pv) || pv.empty()) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    const size_t bytes = (pv.size() + 1) * sizeof(wchar_t);
    auto* out = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
    if (!out) {
        return E_OUTOFMEMORY;
    }
    std::wmemcpy(out, pv.c_str(), pv.size() + 1);
    *versionInfo = out;
    return S_OK;
}

STDAPI GetAvailableCoreWebView2BrowserVersionStringWithOptions(
    PCWSTR browserExecutableFolder,
    ICoreWebView2EnvironmentOptions* /*environmentOptions*/,
    LPWSTR* versionInfo) {
    return GetAvailableCoreWebView2BrowserVersionString(browserExecutableFolder, versionInfo);
}

STDAPI CompareBrowserVersions(PCWSTR version1, PCWSTR version2, int* result) {
    if (!result) {
        return E_POINTER;
    }
    *result = 0;
    bool ok1 = false;
    bool ok2 = false;
    const auto v1 = parseVersionTuple(version1, ok1);
    const auto v2 = parseVersionTuple(version2, ok2);
    if (!ok1 || !ok2) {
        return E_INVALIDARG;
    }
    for (size_t i = 0; i < 4; ++i) {
        if (v1[i] < v2[i]) {
            *result = -1;
            return S_OK;
        }
        if (v1[i] > v2[i]) {
            *result = 1;
            return S_OK;
        }
    }
    return S_OK;
}
