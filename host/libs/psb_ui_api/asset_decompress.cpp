// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "asset_decompress.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <limits>

namespace psb::ui {

bool gunzipAssetBytes(const uint8_t* data, size_t size, std::string& out) {
    if (!data || size == 0 || size > static_cast<size_t>(std::numeric_limits<uInt>::max())) {
        return false;
    }

    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
        return false;
    }

    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
    zs.avail_in = static_cast<uInt>(size);

    out.clear();
    char buf[8192];
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        ret = inflate(&zs, Z_NO_FLUSH);
        const size_t produced = sizeof(buf) - zs.avail_out;
        if (produced > 0) {
            out.append(buf, produced);
        }
    }
    inflateEnd(&zs);
    return ret == Z_STREAM_END;
}

std::string guessMimeType(std::string_view path) {
    const auto qPos = path.find_first_of("?#");
    if (qPos != std::string_view::npos) {
        path = path.substr(0, qPos);
    }
    const auto slashPos = path.find_last_of('/');
    const std::string_view filename =
        (slashPos == std::string_view::npos) ? path : path.substr(slashPos + 1);
    const auto dotPos = filename.find_last_of('.');
    if (dotPos == std::string_view::npos) {
        return "application/octet-stream";
    }

    std::string ext(filename.substr(dotPos));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".woff2") return "font/woff2";
    if (ext == ".toml") return "application/toml; charset=utf-8";
    if (ext == ".csv") return "text/csv; charset=utf-8";
    if (ext == ".txt") return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

} // namespace psb::ui
