// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <unknwn.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "win32/WebView2.h"
#pragma GCC diagnostic pop

#include "desktop_bridge.h"
#include "psb_webview_shell.h"

#include "asset_decompress.h"
#include "embedded_assets.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace psb::desktop {
namespace {

constexpr const char* kWin32AppOrigin = "https://psb.local";
constexpr const wchar_t* kWin32DefaultUrl = L"https://psb.local/index.html";
constexpr const wchar_t* kWin32ResourceFilter = L"https://psb.local/*";
constexpr UINT kMsgUiTask = WM_APP + 1;
constexpr UINT kMsgCloseWindow = WM_APP + 2;

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::string wideToUtf8(const wchar_t* wide, int len = -1) {
    if (!wide || (len == 0) || (len < 0 && *wide == L'\0')) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, len, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, len, utf8.data(), needed, nullptr, nullptr);
    if (len < 0 && !utf8.empty() && utf8.back() == '\0') {
        utf8.pop_back();
    }
    return utf8;
}

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    void reset(T* ptr = nullptr) {
        if (ptr_) {
            ptr_->Release();
        }
        ptr_ = ptr;
    }

    T* get() const { return ptr_; }
    T** put() {
        reset();
        return &ptr_;
    }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

template <typename Interface, const IID* InterfaceIid, typename Arg1, typename Arg2, typename Fn>
class ComEventHandler final : public Interface {
public:
    explicit ComEventHandler(Fn fn) : fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, *InterfaceIid)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(refs_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = static_cast<ULONG>(refs_.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (next == 0) {
            delete this;
        }
        return next;
    }

    HRESULT STDMETHODCALLTYPE Invoke(Arg1 a1, Arg2 a2) override {
        return fn_(a1, a2);
    }

private:
    ~ComEventHandler() = default;
    std::atomic<LONG> refs_{1};
    Fn fn_;
};

template <typename Interface, const IID* InterfaceIid, typename Arg1, typename Arg2, typename Fn>
Interface* makeComHandler(Fn fn) {
    return new ComEventHandler<Interface, InterfaceIid, Arg1, Arg2, Fn>(std::move(fn));
}

void enableWin32DpiAndDarkFrame(HWND hwnd) {
    if (!hwnd) {
        if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
            using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
            if (auto fn = reinterpret_cast<SetDpiCtxFn>(
                    GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
                fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)));
            }
#pragma GCC diagnostic pop
        }
        return;
    }
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
        using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        if (auto fn = reinterpret_cast<DwmSetAttrFn>(
                GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            const BOOL dark = TRUE;
            // DWMWA_USE_IMMERSIVE_DARK_MODE (20)
            fn(hwnd, 20, &dark, sizeof(dark));
        }
#pragma GCC diagnostic pop
        FreeLibrary(dwm);
    }
}

std::wstring resolveWebView2UserDataDir(const ShellConfig& config, std::string& ephemeralCleanupOut) {
    ephemeralCleanupOut.clear();
    if (config.ephemeralData) {
        std::error_code ec;
        const auto baseTmp = std::filesystem::temp_directory_path(ec);
        const std::string name =
            "psb-desktop-wv2-" + std::to_string(static_cast<unsigned long>(GetCurrentProcessId()));
        const auto dir = (ec ? std::filesystem::path(".") : baseTmp) / name;
        std::filesystem::create_directories(dir, ec);
        ephemeralCleanupOut = dir.string();
        return dir.wstring();
    }
    if (!config.userDataDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(config.userDataDir), ec);
        return utf8ToWide(config.userDataDir);
    }
    wchar_t localAppData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData))) {
        const std::filesystem::path dir =
            std::filesystem::path(localAppData) / L"Jianwei" / L"PSB" / L"WebView2";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir.wstring();
    }
    return {};
}

struct Win32ShellState : std::enable_shared_from_this<Win32ShellState> {
    ShellConfig config;
    std::string ephemeralCleanupDir;

    HWND hwnd = nullptr;
    ComPtr<ICoreWebView2Environment> env;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webView;

    std::mutex cbMutex;
    InvokeCallback invokeHandler;
    CloseGuardCallback closeGuard;
    ForceAllOffCallback forceAllOffHandler;
    ReadyCallback readyHandler;

    std::atomic<bool> alive{true};
    std::atomic<bool> readyFired{false};
    std::atomic<bool> forceClosing{false};
    std::atomic<bool> nativeDialogOpen{false};

    bool hasBlockedClick = false;
    std::chrono::steady_clock::time_point lastBlockedClickTime{};

    DesktopInvokeWorker worker{2};
};

struct UiTaskPayload {
    std::shared_ptr<Win32ShellState> state;
    enum class Kind {
        PostWebMessageJson,
        ExecuteScript,
    } kind = Kind::PostWebMessageJson;
    std::string text;
};

void postUiTask(const std::shared_ptr<Win32ShellState>& state,
                UiTaskPayload::Kind kind,
                std::string text) {
    if (!state->alive.load() || !state->hwnd) {
        return;
    }
    auto* payload = new UiTaskPayload{state, kind, std::move(text)};
    if (!PostMessageW(state->hwnd, kMsgUiTask, 0, reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
}

void resizeController(Win32ShellState& state) {
    if (!state.controller || !state.hwnd) {
        return;
    }
    RECT bounds{};
    GetClientRect(state.hwnd, &bounds);
    state.controller->put_Bounds(bounds);
}

void handleWebResourceRequested(Win32ShellState& state,
                                ICoreWebView2WebResourceRequestedEventArgs* args) {
    if (!args || !state.env) {
        return;
    }
    ComPtr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(req.put())) || !req) {
        return;
    }
    LPWSTR uriW = nullptr;
    if (FAILED(req->get_Uri(&uriW)) || !uriW) {
        return;
    }
    const std::string uri = wideToUtf8(uriW);
    CoTaskMemFree(uriW);

    const std::string prefix(kWin32AppOrigin);
    if (uri.rfind(prefix, 0) != 0) {
        return;
    }
    std::string path = uri.substr(prefix.size());
    const size_t cut = path.find_first_of("?#");
    if (cut != std::string::npos) {
        path.resize(cut);
    }
    if (path.empty() || path == "/") {
        path = "/index.html";
    } else if (path.front() != '/') {
        path.insert(path.begin(), '/');
    }

    int status = 200;
    std::wstring reasonW = L"OK";
    std::string mime = "text/plain; charset=utf-8";
    std::string bodyBytes;

    bool found = false;
    if (!state.config.staticDir.empty()) {
        found = loadStaticOverrideFile(state.config.staticDir, path, mime, bodyBytes);
    }
    if (!found) {
        if (const psb::ui::EmbeddedAsset* asset = psb::ui::findEmbeddedAsset(path)) {
            if (psb::ui::gunzipAssetBytes(asset->gzipData, asset->gzipSize, bodyBytes)) {
                mime = asset->contentType;
                found = true;
            } else {
                status = 500;
                reasonW = L"Internal Server Error";
                bodyBytes = "Failed to inflate embedded asset";
            }
        } else {
            status = 404;
            reasonW = L"Not Found";
            bodyBytes = "Not Found";
        }
    }

    static const BYTE kEmptyByte = 0;
    const BYTE* memPtr =
        bodyBytes.empty() ? &kEmptyByte : reinterpret_cast<const BYTE*>(bodyBytes.data());
    IStream* memStream = SHCreateMemStream(memPtr, static_cast<UINT>(bodyBytes.size()));
    if (!memStream) {
        return;
    }

    std::ostringstream hdrs;
    hdrs << "Content-Type: " << mime << "\r\n"
         << "X-Content-Type-Options: nosniff\r\n"
         << "Cache-Control: no-store";
    if (status == 200) {
        hdrs << "\r\nContent-Security-Policy: " << buildDesktopCspHeader(kWin32AppOrigin);
    }
    const std::wstring headersW = utf8ToWide(hdrs.str());

    ComPtr<ICoreWebView2WebResourceResponse> resp;
    if (SUCCEEDED(state.env->CreateWebResourceResponse(
            memStream, status, reasonW.c_str(), headersW.c_str(), resp.put())) &&
        resp) {
        args->put_Response(resp.get());
    }
    memStream->Release();
}

void handleWebMessageReceived(const std::shared_ptr<Win32ShellState>& state,
                              ICoreWebView2WebMessageReceivedEventArgs* args) {
    if (!args || !state->alive.load()) {
        return;
    }
    LPWSTR jsonW = nullptr;
    if (FAILED(args->get_WebMessageAsJson(&jsonW)) || !jsonW) {
        return;
    }
    const std::string rawJson = wideToUtf8(jsonW);
    CoTaskMemFree(jsonW);

    WireInvokeEnvelope env = parseWireInvokeJson(rawJson);
    if (!env.valid) {
        return;
    }

    InvokeCallback cb;
    {
        std::lock_guard<std::mutex> lock(state->cbMutex);
        cb = state->invokeHandler;
    }

    auto weakState = state->weak_from_this();
    state->worker.enqueue([weakState, env = std::move(env), cb = std::move(cb)]() {
        auto shared = weakState.lock();
        if (!shared || !shared->alive.load()) {
            return;
        }
        if (!cb) {
            postUiTask(shared,
                       UiTaskPayload::Kind::PostWebMessageJson,
                       buildWin32PostResolveJson(
                           env.id, false, {}, "Desktop invoke handler not configured"));
            return;
        }
        try {
            InvokeResponse resp = cb(env.request);
            postUiTask(shared,
                       UiTaskPayload::Kind::PostWebMessageJson,
                       buildWin32PostResolveJson(env.id, true, resp));
        } catch (const std::exception& ex) {
            postUiTask(shared,
                       UiTaskPayload::Kind::PostWebMessageJson,
                       buildWin32PostResolveJson(env.id, false, {}, ex.what()));
        } catch (...) {
            postUiTask(shared,
                       UiTaskPayload::Kind::PostWebMessageJson,
                       buildWin32PostResolveJson(
                           env.id, false, {}, "Unhandled exception in invoke"));
        }
    });
}

void initializeWebView2(const std::shared_ptr<Win32ShellState>& state,
                        std::wstring userDataDir) {
    auto weakState = state->weak_from_this();
    auto* envHandler =
        makeComHandler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                       &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                       HRESULT,
                       ICoreWebView2Environment*>(
            [weakState](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                auto shared = weakState.lock();
                if (!shared || !shared->alive.load()) {
                    return S_OK;
                }
                if (FAILED(hr) || !env) {
                    if (!shared->readyFired.exchange(true)) {
                        ReadyCallback cb;
                        {
                            std::lock_guard<std::mutex> lock(shared->cbMutex);
                            cb = shared->readyHandler;
                        }
                        if (cb) {
                            cb(false, "Failed creating WebView2 environment");
                        }
                    }
                    return S_OK;
                }

                env->AddRef();
                shared->env.reset(env);

                auto* ctrlHandler = makeComHandler<
                    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                    &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                    HRESULT,
                    ICoreWebView2Controller*>(
                    [weakState](HRESULT ctrlHr, ICoreWebView2Controller* ctrl) -> HRESULT {
                        auto s = weakState.lock();
                        if (!s || !s->alive.load()) {
                            return S_OK;
                        }
                        if (FAILED(ctrlHr) || !ctrl) {
                            if (!s->readyFired.exchange(true)) {
                                ReadyCallback cb;
                                {
                                    std::lock_guard<std::mutex> lock(s->cbMutex);
                                    cb = s->readyHandler;
                                }
                                if (cb) {
                                    cb(false, "Failed creating WebView2 controller");
                                }
                            }
                            return S_OK;
                        }

                        ctrl->AddRef();
                        s->controller.reset(ctrl);

                        ComPtr<ICoreWebView2> wv;
                        if (FAILED(ctrl->get_CoreWebView2(wv.put())) || !wv) {
                            return E_FAIL;
                        }
                        wv->AddRef();
                        s->webView.reset(wv.get());

                        ComPtr<ICoreWebView2Settings> settings;
                        if (SUCCEEDED(s->webView->get_Settings(settings.put())) && settings) {
                            settings->put_AreDevToolsEnabled(s->config.devtools ? TRUE : FALSE);
                        }

                        resizeController(*s);
                        s->controller->put_IsVisible(TRUE);

                        s->webView->AddWebResourceRequestedFilter(
                            kWin32ResourceFilter, COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

                        EventRegistrationToken tok{};
                        auto* resHandler = makeComHandler<
                            ICoreWebView2WebResourceRequestedEventHandler,
                            &IID_ICoreWebView2WebResourceRequestedEventHandler,
                            ICoreWebView2*,
                            ICoreWebView2WebResourceRequestedEventArgs*>(
                            [weakState](ICoreWebView2*,
                                        ICoreWebView2WebResourceRequestedEventArgs* args)
                                -> HRESULT {
                                if (auto sp = weakState.lock()) {
                                    handleWebResourceRequested(*sp, args);
                                }
                                return S_OK;
                            });
                        s->webView->add_WebResourceRequested(resHandler, &tok);
                        resHandler->Release();

                        auto* msgHandler =
                            makeComHandler<ICoreWebView2WebMessageReceivedEventHandler,
                                           &IID_ICoreWebView2WebMessageReceivedEventHandler,
                                           ICoreWebView2*,
                                           ICoreWebView2WebMessageReceivedEventArgs*>(
                                [weakState](ICoreWebView2*,
                                            ICoreWebView2WebMessageReceivedEventArgs* args)
                                    -> HRESULT {
                                    if (auto sp = weakState.lock()) {
                                        handleWebMessageReceived(sp, args);
                                    }
                                    return S_OK;
                                });
                        s->webView->add_WebMessageReceived(msgHandler, &tok);
                        msgHandler->Release();

                        auto* navHandler =
                            makeComHandler<ICoreWebView2NavigationCompletedEventHandler,
                                           &IID_ICoreWebView2NavigationCompletedEventHandler,
                                           ICoreWebView2*,
                                           ICoreWebView2NavigationCompletedEventArgs*>(
                                [weakState](ICoreWebView2*,
                                            ICoreWebView2NavigationCompletedEventArgs* args)
                                    -> HRESULT {
                                    auto sp = weakState.lock();
                                    if (!sp || !sp->alive.load() || sp->readyFired.exchange(true)) {
                                        return S_OK;
                                    }
                                    BOOL ok = FALSE;
                                    if (args) {
                                        args->get_IsSuccess(&ok);
                                    }
                                    ReadyCallback cb;
                                    {
                                        std::lock_guard<std::mutex> lock(sp->cbMutex);
                                        cb = sp->readyHandler;
                                    }
                                    if (cb) {
                                        cb(ok == TRUE, ok == TRUE ? std::string{}
                                                                  : std::string("Navigation failed"));
                                    }
                                    return S_OK;
                                });
                        s->webView->add_NavigationCompleted(navHandler, &tok);
                        navHandler->Release();

                        const std::wstring initJs = utf8ToWide(desktopBridgeInitJs());
                        s->webView->AddScriptToExecuteOnDocumentCreated(initJs.c_str(), nullptr);

                        const std::wstring url =
                            s->config.initialUrl.empty()
                                ? std::wstring(kWin32DefaultUrl)
                                : utf8ToWide(s->config.initialUrl);
                        s->webView->Navigate(url.c_str());
                        return S_OK;
                    });

                HRESULT ctrlCreateHr = env->CreateCoreWebView2Controller(shared->hwnd, ctrlHandler);
                ctrlHandler->Release();
                return ctrlCreateHr;
            });

    const PCWSTR dataDirPtr = userDataDir.empty() ? nullptr : userDataDir.c_str();
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, dataDirPtr, nullptr, envHandler);
    envHandler->Release();
    if (FAILED(hr)) {
        if (!state->readyFired.exchange(true)) {
            ReadyCallback cb;
            {
                std::lock_guard<std::mutex> lock(state->cbMutex);
                cb = state->readyHandler;
            }
            if (cb) {
                cb(false, "Edge WebView2 Runtime is unavailable (hr=" + std::to_string(hr) + ")");
            }
        }
    }
}

LRESULT CALLBACK mainWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* statePtr = reinterpret_cast<std::shared_ptr<Win32ShellState>*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    if (!statePtr || !(*statePtr)) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto& state = *(*statePtr);

    switch (msg) {
        case WM_SIZE:
            resizeController(state);
            return 0;

        case kMsgUiTask: {
            auto* payload = reinterpret_cast<UiTaskPayload*>(lp);
            if (payload) {
                if (payload->state->alive.load() && payload->state->webView) {
                    const std::wstring wide = utf8ToWide(payload->text);
                    if (payload->kind == UiTaskPayload::Kind::PostWebMessageJson) {
                        payload->state->webView->PostWebMessageAsJson(wide.c_str());
                    } else {
                        payload->state->webView->ExecuteScript(wide.c_str(), nullptr);
                    }
                }
                delete payload;
            }
            return 0;
        }

        case kMsgCloseWindow:
            if (wp != 0) {
                state.forceClosing.store(true);
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_CLOSE: {
            if (state.forceClosing.load()) {
                DestroyWindow(hwnd);
                return 0;
            }

            CloseGuardCallback guardCb;
            ForceAllOffCallback offCb;
            {
                std::lock_guard<std::mutex> lock(state.cbMutex);
                guardCb = state.closeGuard;
                offCb = state.forceAllOffHandler;
            }

            if (!guardCb) {
                DestroyWindow(hwnd);
                return 0;
            }

            const CloseGuardDecision decision = guardCb();
            if (decision.allowClose) {
                DestroyWindow(hwnd);
                return 0;
            }

            const auto now = std::chrono::steady_clock::now();
            const bool rapidSecondClick =
                state.hasBlockedClick &&
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - state.lastBlockedClickTime)
                        .count() < 2500;
            const bool webReady = state.readyFired.load();

            if ((!webReady || rapidSecondClick) && !state.nativeDialogOpen.exchange(true)) {
                const int choice = MessageBoxW(
                    hwnd,
                    L"High-voltage or output channels are still active.\n\n"
                    L"Choose YES to turn all outputs OFF and exit, or NO to keep the window open.",
                    L"Jianwei PSB Desktop - Outputs Active",
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
                state.nativeDialogOpen.store(false);
                state.hasBlockedClick = false;
                if (choice == IDYES) {
                    const bool offOk = offCb && offCb();
                    if (offOk) {
                        state.forceClosing.store(true);
                        DestroyWindow(hwnd);
                    } else {
                        const int forceChoice = MessageBoxW(
                            hwnd,
                            L"All-outputs-off could not confirm shutoff on one or more channels "
                            L"(board offline or command failed).\n\n"
                            L"Verify hardware state physically before exiting.\n\n"
                            L"Choose YES to Force Exit Without Shutoff Confirmation, or NO to keep the window open.",
                            L"Jianwei PSB Desktop - Shutoff Unconfirmed",
                            MB_YESNO | MB_ICONERROR | MB_DEFBUTTON2);
                        if (forceChoice == IDYES) {
                            state.forceClosing.store(true);
                            DestroyWindow(hwnd);
                        }
                    }
                }
                return 0;
            }

            state.hasBlockedClick = true;
            state.lastBlockedClickTime = now;

            if (webReady && state.webView) {
                const std::wstring wide =
                    utf8ToWide(buildWin32PostPushJson("hv_close_blocked", decision.blockedJson));
                state.webView->PostWebMessageAsJson(wide.c_str());
            }
            return 0;
        }

        case WM_DESTROY:
            state.alive.store(false);
            if (state.controller) {
                state.controller->Close();
                state.controller.reset();
            }
            state.webView.reset();
            state.env.reset();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

class Win32WebViewShell final : public IPsbWebViewShell {
public:
    Win32WebViewShell(std::unique_ptr<std::shared_ptr<Win32ShellState>> holder,
                      std::wstring userDataDir,
                      bool ownsCom)
        : stateHolder_(std::move(holder)),
          userDataDir_(std::move(userDataDir)),
          ownsCom_(ownsCom) {}

    ~Win32WebViewShell() override {
        auto& state = *stateHolder_;
        if (state) {
            state->alive.store(false);
            state->worker.stop();
        }
        if (ownsCom_) {
            CoUninitialize();
        }
        if (state && !state->ephemeralCleanupDir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(std::filesystem::path(state->ephemeralCleanupDir), ec);
        }
    }

    void setInvokeHandler(InvokeCallback cb) override {
        std::lock_guard<std::mutex> lock((*stateHolder_)->cbMutex);
        (*stateHolder_)->invokeHandler = std::move(cb);
    }

    void setCloseGuard(CloseGuardCallback cb) override {
        std::lock_guard<std::mutex> lock((*stateHolder_)->cbMutex);
        (*stateHolder_)->closeGuard = std::move(cb);
    }

    void setForceAllOffHandler(ForceAllOffCallback cb) override {
        std::lock_guard<std::mutex> lock((*stateHolder_)->cbMutex);
        (*stateHolder_)->forceAllOffHandler = std::move(cb);
    }

    void setReadyHandler(ReadyCallback cb) override {
        std::lock_guard<std::mutex> lock((*stateHolder_)->cbMutex);
        (*stateHolder_)->readyHandler = std::move(cb);
    }

    void pushEvent(const std::string& eventName, const std::string& jsonPayload) override {
        auto& state = *stateHolder_;
        if (!state->alive.load() || !state->readyFired.load()) {
            return;
        }
        postUiTask(state,
                   UiTaskPayload::Kind::PostWebMessageJson,
                   buildWin32PostPushJson(eventName, jsonPayload));
    }

    void evalJs(const std::string& script) override {
        auto& state = *stateHolder_;
        if (!state->alive.load()) {
            return;
        }
        postUiTask(state, UiTaskPayload::Kind::ExecuteScript, script);
    }

    int run() override {
        auto& state = *stateHolder_;
        ShowWindow(state->hwnd, SW_SHOW);
        UpdateWindow(state->hwnd);
        initializeWebView2(state, userDataDir_);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        state->alive.store(false);
        state->worker.stop();
        return static_cast<int>(msg.wParam);
    }

    void requestClose(bool bypassGuard) override {
        auto& state = *stateHolder_;
        if (!state->alive.load() || !state->hwnd) {
            return;
        }
        if (bypassGuard) {
            PostMessageW(state->hwnd, kMsgCloseWindow, 1, 0);
        } else {
            PostMessageW(state->hwnd, WM_CLOSE, 0, 0);
        }
    }

private:
    std::unique_ptr<std::shared_ptr<Win32ShellState>> stateHolder_;
    std::wstring userDataDir_;
    bool ownsCom_ = false;
};

}  // namespace

std::unique_ptr<IPsbWebViewShell> createWebViewShell(const ShellConfig& config,
                                                     std::string& errorOut) {
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ownsCom = SUCCEEDED(coHr);

    enableWin32DpiAndDarkFrame(nullptr);

    auto state = std::make_shared<Win32ShellState>();
    state->config = config;
    const std::wstring userDataDir =
        resolveWebView2UserDataDir(config, state->ephemeralCleanupDir);

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static constexpr const wchar_t* kWndClassName = L"JianweiPsbDesktopWindow";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = mainWindowProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWndClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (ownsCom) {
            CoUninitialize();
        }
        errorOut = "RegisterClassExW failed for Win32 desktop shell";
        return nullptr;
    }

    auto holder = std::make_unique<std::shared_ptr<Win32ShellState>>(state);
    const std::wstring titleW = utf8ToWide(config.title.empty() ? "Jianwei PSB Desktop" : config.title);
    const int width = config.width > 100 ? config.width : 1024;
    const int height = config.height > 100 ? config.height : 720;

    HWND hwnd = CreateWindowExW(
        0,
        kWndClassName,
        titleW.c_str(),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        width,
        height,
        nullptr,
        nullptr,
        hinst,
        holder.get());
    if (!hwnd) {
        if (ownsCom) {
            CoUninitialize();
        }
        errorOut = "CreateWindowExW failed for Win32 desktop shell";
        return nullptr;
    }
    state->hwnd = hwnd;
    enableWin32DpiAndDarkFrame(hwnd);

    return std::make_unique<Win32WebViewShell>(
        std::move(holder), userDataDir, ownsCom);
}

}  // namespace psb::desktop
