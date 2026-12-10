// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "desktop_bridge.h"

#include "asset_decompress.h"

#include <json/reader.h>
#include <json/value.h>
#include <json/writer.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

namespace psb::desktop {
namespace {

std::string serializeCompact(const Json::Value& value) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["emitUTF8"] = true;
    return Json::writeString(builder, value);
}

std::string sanitizeJsLineSeparators(std::string js) {
    // U+2028 (E2 80 A8) and U+2029 (E2 80 A9) break JS evaluation in older engines
    // and can behave oddly inside unquoted JSON payloads when eval'd directly.
    size_t pos = 0;
    while ((pos = js.find("\xE2\x80\xA8", pos)) != std::string::npos) {
        js.replace(pos, 3, "\\u2028");
        pos += 6;
    }
    pos = 0;
    while ((pos = js.find("\xE2\x80\xA9", pos)) != std::string::npos) {
        js.replace(pos, 3, "\\u2029");
        pos += 6;
    }
    return js;
}

}  // namespace

const char* desktopBridgeInitJs() {
    return R"JS((() => {
  if (typeof window.psbInvoke === 'function') return;
  let nextId = 1;
  const pending = new Map();
  window.__psbResolve = (id, ok, payload) => {
    const entry = pending.get(id);
    if (!entry) return;
    pending.delete(id);
    if (ok) {
      entry.resolve(payload);
    } else {
      const msg = (payload && typeof payload === 'object' && payload.error)
        ? String(payload.error)
        : String(payload || 'Desktop bridge invoke failed');
      entry.reject(new Error(msg));
    }
  };
  if (window.chrome && window.chrome.webview && typeof window.chrome.webview.addEventListener === 'function') {
    window.chrome.webview.addEventListener('message', (ev) => {
      const msg = ev && ev.data;
      if (!msg || typeof msg !== 'object') return;
      if (msg.__psb === 'resolve') {
        window.__psbResolve(msg.id, !!msg.ok, msg.payload);
      } else if (msg.__psb === 'push' && typeof window.__psbOnPush === 'function') {
        window.__psbOnPush({ event: msg.event, data: msg.data });
      }
    });
  }
  window.psbInvoke = (req) => new Promise((resolve, reject) => {
    const id = nextId++;
    pending.set(id, { resolve, reject });
    try {
      const r = (req && typeof req === 'object') ? req : {};
      const payload = {
        id,
        method: String(r.method || 'GET'),
        url: String(r.url || '/'),
        headers: (r.headers && typeof r.headers === 'object') ? r.headers : {},
        body: (r.body === undefined || r.body === null) ? '' : String(r.body)
      };
      if (window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.psbInvoke) {
        window.webkit.messageHandlers.psbInvoke.postMessage(JSON.stringify(payload));
      } else if (window.chrome && window.chrome.webview && window.chrome.webview.postMessage) {
        window.chrome.webview.postMessage(payload);
      } else {
        pending.delete(id);
        reject(new Error('Native WebView bridge is unavailable'));
      }
    } catch (err) {
      pending.delete(id);
      reject(err instanceof Error ? err : new Error(String(err)));
    }
  });
})();)JS";
}

WireInvokeEnvelope parseWireInvokeJson(const std::string& rawJson) {
    WireInvokeEnvelope out;
    Json::CharReaderBuilder builder;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    Json::Value root;
    std::string errs;
    if (!reader->parse(rawJson.data(), rawJson.data() + rawJson.size(), &root, &errs) ||
        !root.isObject()) {
        return out;
    }
    if (!root.isMember("id") || !root["id"].isIntegral()) {
        return out;
    }
    out.id = root["id"].asInt64();
    out.request.method = root.get("method", "GET").asString();
    if (out.request.method.empty()) {
        out.request.method = "GET";
    }
    out.request.url = root.get("url", "/").asString();
    if (out.request.url.empty()) {
        out.request.url = "/";
    }
    if (root.isMember("headers") && root["headers"].isObject()) {
        const Json::Value& h = root["headers"];
        for (const auto& name : h.getMemberNames()) {
            if (h[name].isString()) {
                out.request.headers[name] = h[name].asString();
            } else if (!h[name].isNull()) {
                out.request.headers[name] = serializeCompact(h[name]);
            }
        }
    }
    if (root.isMember("body") && !root["body"].isNull()) {
        if (root["body"].isString()) {
            out.request.body = root["body"].asString();
        } else {
            out.request.body = serializeCompact(root["body"]);
        }
    }
    out.valid = true;
    return out;
}

std::string buildResolveScript(int64_t id,
                               bool ok,
                               const InvokeResponse& resp,
                               const std::string& errorMsg) {
    Json::Value payload(Json::objectValue);
    if (ok) {
        payload["status"] = resp.status;
        payload["contentType"] = resp.contentType;
        payload["body"] = resp.body;
        payload["isBase64"] = resp.isBase64;
    } else {
        payload["error"] = errorMsg.empty() ? "Desktop invoke error" : errorMsg;
    }
    std::ostringstream oss;
    oss << "window.__psbResolve&&window.__psbResolve(" << id << ","
        << (ok ? "true" : "false") << "," << serializeCompact(payload) << ");";
    return sanitizeJsLineSeparators(oss.str());
}

std::string buildPushEventScript(const std::string& eventName,
                                 const std::string& rawJsonPayload) {
    Json::Value evStr(eventName);
    const std::string dataJson = rawJsonPayload.empty() ? "null" : rawJsonPayload;
    std::ostringstream oss;
    oss << "try{if(typeof window.__psbOnPush==='function'){window.__psbOnPush({event:"
        << serializeCompact(evStr) << ",data:" << dataJson << "});}}catch(_e){}";
    return sanitizeJsLineSeparators(oss.str());
}

std::string buildWin32PostResolveJson(int64_t id,
                                      bool ok,
                                      const InvokeResponse& resp,
                                      const std::string& errorMsg) {
    Json::Value env(Json::objectValue);
    env["__psb"] = "resolve";
    env["id"] = Json::Int64(id);
    env["ok"] = ok;
    Json::Value payload(Json::objectValue);
    if (ok) {
        payload["status"] = resp.status;
        payload["contentType"] = resp.contentType;
        payload["body"] = resp.body;
        payload["isBase64"] = resp.isBase64;
    } else {
        payload["error"] = errorMsg.empty() ? "Desktop invoke error" : errorMsg;
    }
    env["payload"] = std::move(payload);
    return serializeCompact(env);
}

std::string buildWin32PostPushJson(const std::string& eventName,
                                   const std::string& rawJsonPayload) {
    Json::Value evStr(eventName);
    const std::string dataJson = rawJsonPayload.empty() ? "null" : rawJsonPayload;
    std::ostringstream oss;
    oss << "{\"__psb\":\"push\",\"event\":" << serializeCompact(evStr)
        << ",\"data\":" << dataJson << "}";
    return oss.str();
}

std::string base64Encode(std::string_view bytes) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < bytes.size()) {
        const uint32_t v = (static_cast<uint8_t>(bytes[i]) << 16) |
                           (static_cast<uint8_t>(bytes[i + 1]) << 8) |
                           static_cast<uint8_t>(bytes[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    const size_t rem = bytes.size() - i;
    if (rem == 1) {
        const uint32_t v = static_cast<uint8_t>(bytes[i]) << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const uint32_t v = (static_cast<uint8_t>(bytes[i]) << 16) |
                           (static_cast<uint8_t>(bytes[i + 1]) << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string buildDesktopCspHeader(const std::string& origin) {
    std::ostringstream oss;
    oss << "default-src 'self' " << origin << "; "
        << "script-src 'self' " << origin << "; "
        << "style-src 'self' " << origin << " 'unsafe-inline'; "
        << "img-src 'self' " << origin << " data: blob:; "
        << "font-src 'self' " << origin << " data:; "
        << "connect-src 'self' " << origin << "; "
        << "object-src 'none'; "
        << "base-uri 'self'";
    return oss.str();
}

bool loadStaticOverrideFile(const std::string& staticDir,
                            const std::string& requestPath,
                            std::string& contentTypeOut,
                            std::string& bytesOut) {
    if (staticDir.empty()) {
        return false;
    }
    std::string effective = requestPath;
    const size_t qPos = effective.find('?');
    if (qPos != std::string::npos) {
        effective.resize(qPos);
    }
    if (effective.empty() || effective == "/") {
        effective = "/index.html";
    }
    if (effective.find("..") != std::string::npos || effective.find('\0') != std::string::npos) {
        return false;
    }
    const std::string rel = (!effective.empty() && effective.front() == '/')
                                ? effective.substr(1)
                                : effective;

    std::error_code ec;
    const auto root = std::filesystem::weakly_canonical(std::filesystem::path(staticDir), ec);
    if (ec) {
        return false;
    }
    const auto candidate = std::filesystem::weakly_canonical(root / rel, ec);
    if (ec) {
        return false;
    }
    const std::string rootStr = root.string();
    const std::string candStr = candidate.string();
    const bool insideRoot =
        candStr.size() > rootStr.size() &&
        candStr.rfind(rootStr, 0) == 0 &&
        (rootStr.back() == '/' || rootStr.back() == '\\' ||
         candStr[rootStr.size()] == '/' || candStr[rootStr.size()] == '\\');
    if (!insideRoot || !std::filesystem::is_regular_file(candidate, ec)) {
        return false;
    }

    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    bytesOut = oss.str();
    contentTypeOut = psb::ui::guessMimeType(effective);
    return true;
}

DesktopInvokeWorker::DesktopInvokeWorker(size_t threadCount) {
    if (threadCount == 0) {
        threadCount = 1;
    }
    workers_.reserve(threadCount);
    for (size_t i = 0; i < threadCount; ++i) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

DesktopInvokeWorker::~DesktopInvokeWorker() {
    stop();
}

void DesktopInvokeWorker::enqueue(std::function<void()> task) {
    if (!task) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) {
        return;
    }
    queue_.push_back(std::move(task));
    cv_.notify_one();
}

void DesktopInvokeWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && workers_.empty()) {
            return;
        }
        stopping_ = true;
    }
    cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) {
            t.join();
        }
    }
    workers_.clear();
}

void DesktopInvokeWorker::workerLoop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) {
                return;
            }
            task = std::move(queue_.front());
            queue_.pop_front();
        }
        task();
    }
}

}  // namespace psb::desktop
