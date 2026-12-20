// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "desktop_bridge.h"
#include "psb_webview_shell.h"

#include "asset_decompress.h"
#include "embedded_assets.h"

#include <gio/gio.h>
#include <gtk/gtk.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif
#include <jsc/jsc.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace psb::desktop {
namespace {

constexpr const char* kGtkAppOrigin = "psb://app";
constexpr const char* kGtkDefaultUrl = "psb://app/index.html";

struct GtkShellState : std::enable_shared_from_this<GtkShellState> {
    ShellConfig config;
    GtkWidget* window = nullptr;
    WebKitWebView* webView = nullptr;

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

struct IdleJsTask {
    std::shared_ptr<GtkShellState> state;
    std::string script;
};

struct IdleCloseTask {
    std::shared_ptr<GtkShellState> state;
    bool bypassGuard = false;
};

gboolean runEvalJsIdle(gpointer userData) {
    auto* task = static_cast<IdleJsTask*>(userData);
    if (task->state->alive.load() && task->state->webView) {
        webkit_web_view_evaluate_javascript(task->state->webView,
                                            task->script.c_str(),
                                            static_cast<gssize>(task->script.size()),
                                            nullptr,
                                            nullptr,
                                            nullptr,
                                            nullptr,
                                            nullptr);
    }
    delete task;
    return G_SOURCE_REMOVE;
}

gboolean runCloseIdle(gpointer userData) {
    auto* task = static_cast<IdleCloseTask*>(userData);
    if (task->state->alive.load() && task->state->window) {
        if (task->bypassGuard) {
            task->state->forceClosing.store(true);
            gtk_widget_destroy(task->state->window);
        } else {
            gtk_window_close(GTK_WINDOW(task->state->window));
        }
    }
    delete task;
    return G_SOURCE_REMOVE;
}

void dispatchJsToUiThread(const std::shared_ptr<GtkShellState>& state, std::string script) {
    if (!state->alive.load()) {
        return;
    }
    auto* task = new IdleJsTask{state, std::move(script)};
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, runEvalJsIdle, task, nullptr);
}

std::string extractMimeType(std::string_view contentType) {
    const size_t semi = contentType.find(';');
    std::string_view mime = (semi == std::string_view::npos) ? contentType : contentType.substr(0, semi);
    while (!mime.empty() && (mime.back() == ' ' || mime.back() == '\t')) {
        mime.remove_suffix(1);
    }
    while (!mime.empty() && (mime.front() == ' ' || mime.front() == '\t')) {
        mime.remove_prefix(1);
    }
    return std::string(mime);
}

void finishSchemeBytes(WebKitURISchemeRequest* request,
                       guint status,
                       const char* reason,
                       const std::string& contentType,
                       const void* data,
                       size_t size,
                       bool copyBytes,
                       bool addSecurityHeaders) {
    GInputStream* stream = nullptr;
    if (copyBytes) {
        void* dup = g_malloc(size > 0 ? size : 1);
        if (size > 0 && data) {
            std::memcpy(dup, data, size);
        }
        stream = g_memory_input_stream_new_from_data(dup, static_cast<gssize>(size), g_free);
    } else {
        stream = g_memory_input_stream_new_from_data(data, static_cast<gssize>(size), nullptr);
    }

    const std::string mimeOnly = extractMimeType(contentType);
    WebKitURISchemeResponse* resp =
        webkit_uri_scheme_response_new(stream, static_cast<gint64>(size));
    webkit_uri_scheme_response_set_status(resp, status, reason);
    webkit_uri_scheme_response_set_content_type(resp, mimeOnly.c_str());

    if (addSecurityHeaders) {
        SoupMessageHeaders* hdrs = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
        soup_message_headers_append(hdrs, "Content-Type", contentType.c_str());
        soup_message_headers_append(
            hdrs, "Content-Security-Policy", buildDesktopCspHeader(kGtkAppOrigin).c_str());
        soup_message_headers_append(hdrs, "X-Content-Type-Options", "nosniff");
        soup_message_headers_append(hdrs, "Cache-Control", "no-store");
        webkit_uri_scheme_response_set_http_headers(resp, hdrs);  // transfers ownership
    }

    webkit_uri_scheme_request_finish_with_response(request, resp);
    g_object_unref(resp);
    g_object_unref(stream);
}

void onPsbUriScheme(WebKitURISchemeRequest* request, gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    const char* rawPath = webkit_uri_scheme_request_get_path(request);
    std::string path = (rawPath && *rawPath != '\0') ? std::string(rawPath) : std::string("/index.html");
    if (path == "/") {
        path = "/index.html";
    } else if (path.front() != '/') {
        path.insert(path.begin(), '/');
    }

    // Optional --static-dir override during frontend iteration.
    if (!state->config.staticDir.empty()) {
        std::string mime;
        std::string diskBytes;
        if (loadStaticOverrideFile(state->config.staticDir, path, mime, diskBytes)) {
            finishSchemeBytes(request,
                              200,
                              "OK",
                              mime,
                              diskBytes.data(),
                              diskBytes.size(),
                              true,
                              true);
            return;
        }
    }

    const psb::ui::EmbeddedAsset* asset = psb::ui::findEmbeddedAsset(path);
    if (!asset) {
        static constexpr char kNotFound[] = "Not Found";
        finishSchemeBytes(request,
                          404,
                          "Not Found",
                          "text/plain; charset=utf-8",
                          kNotFound,
                          sizeof(kNotFound) - 1,
                          false,
                          false);
        return;
    }

    GInputStream* gzStream = g_memory_input_stream_new_from_data(
        asset->gzipData, static_cast<gssize>(asset->gzipSize), nullptr);
    GZlibDecompressor* decomp = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP);
    GInputStream* convStream = g_converter_input_stream_new(gzStream, G_CONVERTER(decomp));
    g_object_unref(gzStream);
    g_object_unref(decomp);

    const std::string mimeOnly = extractMimeType(asset->contentType);
    WebKitURISchemeResponse* resp =
        webkit_uri_scheme_response_new(convStream, static_cast<gint64>(asset->rawSize));
    webkit_uri_scheme_response_set_status(resp, 200, "OK");
    webkit_uri_scheme_response_set_content_type(resp, mimeOnly.c_str());

    SoupMessageHeaders* hdrs = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
    soup_message_headers_append(hdrs, "Content-Type", asset->contentType);
    soup_message_headers_append(
        hdrs, "Content-Security-Policy", buildDesktopCspHeader(kGtkAppOrigin).c_str());
    soup_message_headers_append(hdrs, "X-Content-Type-Options", "nosniff");
    soup_message_headers_append(hdrs, "Cache-Control", "no-store");
    webkit_uri_scheme_response_set_http_headers(resp, hdrs);  // transfers ownership

    webkit_uri_scheme_request_finish_with_response(request, resp);
    g_object_unref(resp);
    g_object_unref(convStream);
}

void onScriptMessageReceived(WebKitUserContentManager* /*manager*/,
                             WebKitJavascriptResult* jsResult,
                             gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    if (!state || !state->alive.load() || !jsResult) {
        return;
    }

    JSCValue* jsVal = webkit_javascript_result_get_js_value(jsResult);
    if (!jsVal) {
        return;
    }

    std::string rawJson;
    if (jsc_value_is_string(jsVal)) {
        gchar* str = jsc_value_to_string(jsVal);
        if (str) {
            rawJson = str;
            g_free(str);
        }
    } else {
        gchar* jsonStr = jsc_value_to_json(jsVal, 0);
        if (jsonStr) {
            rawJson = jsonStr;
            g_free(jsonStr);
        }
    }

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
            dispatchJsToUiThread(
                shared,
                buildResolveScript(env.id, false, {}, "Desktop invoke handler not configured"));
            return;
        }
        try {
            InvokeResponse resp = cb(env.request);
            dispatchJsToUiThread(shared, buildResolveScript(env.id, true, resp));
        } catch (const std::exception& ex) {
            dispatchJsToUiThread(shared, buildResolveScript(env.id, false, {}, ex.what()));
        } catch (...) {
            dispatchJsToUiThread(
                shared, buildResolveScript(env.id, false, {}, "Unhandled exception in invoke"));
        }
    });
}

void onLoadChanged(WebKitWebView* /*webView*/, WebKitLoadEvent loadEvent, gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    if (!state || !state->alive.load() || loadEvent != WEBKIT_LOAD_FINISHED) {
        return;
    }
    if (state->readyFired.exchange(true)) {
        return;
    }
    ReadyCallback cb;
    {
        std::lock_guard<std::mutex> lock(state->cbMutex);
        cb = state->readyHandler;
    }
    if (cb) {
        cb(true, {});
    }
}

gboolean onLoadFailed(WebKitWebView* /*webView*/,
                      WebKitLoadEvent /*loadEvent*/,
                      gchar* failingUri,
                      GError* error,
                      gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    if (!state || !state->alive.load()) {
        return FALSE;
    }
    if (!state->readyFired.exchange(true)) {
        ReadyCallback cb;
        {
            std::lock_guard<std::mutex> lock(state->cbMutex);
            cb = state->readyHandler;
        }
        if (cb) {
            std::string msg = "Failed loading desktop UI";
            if (failingUri) {
                msg += " (";
                msg += failingUri;
                msg += ")";
            }
            if (error && error->message) {
                msg += ": ";
                msg += error->message;
            }
            cb(false, msg);
        }
    }
    return FALSE;
}

gboolean onWindowDeleteEvent(GtkWidget* widget, GdkEvent* /*event*/, gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    if (!state || state->forceClosing.load()) {
        return FALSE;
    }

    CloseGuardCallback guardCb;
    ForceAllOffCallback offCb;
    {
        std::lock_guard<std::mutex> lock(state->cbMutex);
        guardCb = state->closeGuard;
        offCb = state->forceAllOffHandler;
    }

    if (!guardCb) {
        return FALSE;
    }

    const CloseGuardDecision decision = guardCb();
    if (decision.allowClose) {
        return FALSE;
    }

    const auto now = std::chrono::steady_clock::now();
    const bool rapidSecondClick =
        state->hasBlockedClick &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - state->lastBlockedClickTime)
                .count() < 2500;
    const bool webReady = state->readyFired.load();

    if ((!webReady || rapidSecondClick) && !state->nativeDialogOpen.exchange(true)) {
        GtkWidget* dialog = gtk_message_dialog_new(
            GTK_WINDOW(widget),
            static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
            GTK_MESSAGE_WARNING,
            GTK_BUTTONS_NONE,
            "High-voltage or output channels are still active");
        gtk_message_dialog_format_secondary_text(
            GTK_MESSAGE_DIALOG(dialog),
            "Closing now will leave hardware energized unless outputs are turned off first.");
        gtk_dialog_add_button(GTK_DIALOG(dialog), "Keep Window Open", GTK_RESPONSE_CANCEL);
        gtk_dialog_add_button(GTK_DIALOG(dialog), "All Outputs Off & Exit", GTK_RESPONSE_ACCEPT);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);

        const gint response = gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        state->nativeDialogOpen.store(false);
        state->hasBlockedClick = false;

        if (response == GTK_RESPONSE_ACCEPT) {
            const bool offOk = offCb && offCb();
            if (offOk) {
                state->forceClosing.store(true);
                gtk_widget_destroy(widget);
            } else {
                GtkWidget* failDialog = gtk_message_dialog_new(
                    GTK_WINDOW(widget),
                    static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                    GTK_MESSAGE_ERROR,
                    GTK_BUTTONS_NONE,
                    "Output shutoff could not be confirmed");
                gtk_message_dialog_format_secondary_text(
                    GTK_MESSAGE_DIALOG(failDialog),
                    "All-outputs-off failed or one or more boards are unreachable. "
                    "Verify hardware state physically before exiting.");
                gtk_dialog_add_button(
                    GTK_DIALOG(failDialog), "Keep Window Open", GTK_RESPONSE_CANCEL);
                gtk_dialog_add_button(
                    GTK_DIALOG(failDialog),
                    "Force Exit Without Shutoff Confirmation",
                    GTK_RESPONSE_ACCEPT);
                gtk_dialog_set_default_response(GTK_DIALOG(failDialog), GTK_RESPONSE_CANCEL);
                const gint failResp = gtk_dialog_run(GTK_DIALOG(failDialog));
                gtk_widget_destroy(failDialog);
                if (failResp == GTK_RESPONSE_ACCEPT) {
                    state->forceClosing.store(true);
                    gtk_widget_destroy(widget);
                }
            }
        }
        return TRUE;
    }

    state->hasBlockedClick = true;
    state->lastBlockedClickTime = now;

    if (webReady && state->webView) {
        const std::string script = buildPushEventScript("hv_close_blocked", decision.blockedJson);
        webkit_web_view_evaluate_javascript(state->webView,
                                            script.c_str(),
                                            static_cast<gssize>(script.size()),
                                            nullptr,
                                            nullptr,
                                            nullptr,
                                            nullptr,
                                            nullptr);
    }
    return TRUE;
}

void onWindowDestroy(GtkWidget* /*widget*/, gpointer userData) {
    auto* state = static_cast<GtkShellState*>(userData);
    if (state) {
        state->alive.store(false);
        state->webView = nullptr;
        state->window = nullptr;
    }
    if (gtk_main_level() > 0) {
        gtk_main_quit();
    }
}

class GtkWebViewShell final : public IPsbWebViewShell {
public:
    explicit GtkWebViewShell(std::shared_ptr<GtkShellState> state)
        : state_(std::move(state)) {}

    ~GtkWebViewShell() override {
        state_->alive.store(false);
        state_->worker.stop();
    }

    void setInvokeHandler(InvokeCallback cb) override {
        std::lock_guard<std::mutex> lock(state_->cbMutex);
        state_->invokeHandler = std::move(cb);
    }

    void setCloseGuard(CloseGuardCallback cb) override {
        std::lock_guard<std::mutex> lock(state_->cbMutex);
        state_->closeGuard = std::move(cb);
    }

    void setForceAllOffHandler(ForceAllOffCallback cb) override {
        std::lock_guard<std::mutex> lock(state_->cbMutex);
        state_->forceAllOffHandler = std::move(cb);
    }

    void setReadyHandler(ReadyCallback cb) override {
        std::lock_guard<std::mutex> lock(state_->cbMutex);
        state_->readyHandler = std::move(cb);
    }

    void pushEvent(const std::string& eventName, const std::string& jsonPayload) override {
        if (!state_->alive.load() || !state_->readyFired.load()) {
            return;
        }
        dispatchJsToUiThread(state_, buildPushEventScript(eventName, jsonPayload));
    }

    void evalJs(const std::string& script) override {
        if (!state_->alive.load()) {
            return;
        }
        dispatchJsToUiThread(state_, script);
    }

    int run() override {
        gtk_widget_show_all(state_->window);
        const std::string url =
            state_->config.initialUrl.empty() ? std::string(kGtkDefaultUrl) : state_->config.initialUrl;
        webkit_web_view_load_uri(state_->webView, url.c_str());
        gtk_main();
        state_->alive.store(false);
        state_->worker.stop();
        return 0;
    }

    void requestClose(bool bypassGuard) override {
        if (!state_->alive.load()) {
            return;
        }
        auto* task = new IdleCloseTask{state_, bypassGuard};
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, runCloseIdle, task, nullptr);
    }

private:
    std::shared_ptr<GtkShellState> state_;
};

}  // namespace

std::unique_ptr<IPsbWebViewShell> createWebViewShell(const ShellConfig& config,
                                                     std::string& errorOut) {
    int dummyArgc = 0;
    char** dummyArgv = nullptr;
    if (!gtk_init_check(&dummyArgc, &dummyArgv)) {
        errorOut = "Failed to initialize GTK display (is DISPLAY / WAYLAND_DISPLAY set?)";
        return nullptr;
    }

#ifdef GDK_WINDOWING_X11
    if (GdkDisplay* display = gdk_display_get_default()) {
        if (GDK_IS_X11_DISPLAY(display)) {
            // Prevent blank screen / NVIDIA DMA-BUF GBM failures under X11/Xvfb.
            setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
        }
    }
#endif

    auto state = std::make_shared<GtkShellState>();
    state->config = config;

    WebKitWebContext* webCtx = nullptr;
    if (config.ephemeralData) {
        webCtx = webkit_web_context_new_ephemeral();
    } else if (!config.userDataDir.empty()) {
        std::error_code ec;
        const std::filesystem::path root(config.userDataDir);
        const std::filesystem::path dataDir = root / "data";
        const std::filesystem::path cacheDir = root / "cache";
        std::filesystem::create_directories(dataDir, ec);
        std::filesystem::create_directories(cacheDir, ec);
        WebKitWebsiteDataManager* dataMgr = webkit_website_data_manager_new(
            "base-data-directory", dataDir.string().c_str(),
            "base-cache-directory", cacheDir.string().c_str(),
            nullptr);
        webCtx = webkit_web_context_new_with_website_data_manager(dataMgr);
        g_object_unref(dataMgr);
    } else {
        webCtx = webkit_web_context_new();
    }

    WebKitSecurityManager* secMgr = webkit_web_context_get_security_manager(webCtx);
    webkit_security_manager_register_uri_scheme_as_secure(secMgr, "psb");
    webkit_security_manager_register_uri_scheme_as_cors_enabled(secMgr, "psb");
    webkit_web_context_register_uri_scheme(webCtx, "psb", onPsbUriScheme, state.get(), nullptr);

    WebKitUserContentManager* ucm = webkit_user_content_manager_new();
    g_signal_connect(ucm,
                     "script-message-received::psbInvoke",
                     G_CALLBACK(onScriptMessageReceived),
                     state.get());
    webkit_user_content_manager_register_script_message_handler(ucm, "psbInvoke");

    WebKitUserScript* bridgeScript = webkit_user_script_new(
        desktopBridgeInitJs(),
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        nullptr,
        nullptr);
    webkit_user_content_manager_add_script(ucm, bridgeScript);
    webkit_user_script_unref(bridgeScript);

    WebKitSettings* settings = webkit_settings_new();
    webkit_settings_set_enable_developer_extras(settings, config.devtools ? TRUE : FALSE);
    webkit_settings_set_enable_write_console_messages_to_stdout(
        settings, config.devtools ? TRUE : FALSE);

    GtkWidget* webViewWidget = GTK_WIDGET(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "web-context", webCtx,
        "user-content-manager", ucm,
        "settings", settings,
        nullptr));
    g_object_unref(settings);
    g_object_unref(ucm);
    g_object_unref(webCtx);

    state->webView = WEBKIT_WEB_VIEW(webViewWidget);

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    state->window = window;
    gtk_window_set_title(GTK_WINDOW(window), config.title.c_str());
    const int width = config.width > 100 ? config.width : 1024;
    const int height = config.height > 100 ? config.height : 720;
    gtk_window_set_default_size(GTK_WINDOW(window), width, height);
    gtk_container_add(GTK_CONTAINER(window), webViewWidget);

    g_signal_connect(state->webView, "load-changed", G_CALLBACK(onLoadChanged), state.get());
    g_signal_connect(state->webView, "load-failed", G_CALLBACK(onLoadFailed), state.get());
    g_signal_connect(window, "delete-event", G_CALLBACK(onWindowDeleteEvent), state.get());
    g_signal_connect(window, "destroy", G_CALLBACK(onWindowDestroy), state.get());

    return std::make_unique<GtkWebViewShell>(std::move(state));
}

}  // namespace psb::desktop
