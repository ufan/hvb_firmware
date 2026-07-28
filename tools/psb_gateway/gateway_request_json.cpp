#include "gateway_request_json.h"

#include <cctype>
#include <regex>
#include <sstream>

namespace psb::gateway {

namespace {

bool isNarrowJsonObject(const std::string& body) {
    auto first = body.begin();
    while (first != body.end() && std::isspace(static_cast<unsigned char>(*first)) != 0) {
        ++first;
    }
    if (first == body.end() || *first != '{') {
        return false;
    }

    auto last = body.end();
    do {
        --last;
    } while (last != body.begin() && std::isspace(static_cast<unsigned char>(*last)) != 0);

    if (*last != '}') {
        return false;
    }

    static const std::regex objectPattern(
        R"json(^\s*\{\s*(?:(?:"[A-Za-z0-9_]+")\s*:\s*"((?:[^"\\]|\\["\\/bfnrt])*)"\s*(?:,\s*(?:"[A-Za-z0-9_]+")\s*:\s*"((?:[^"\\]|\\["\\/bfnrt])*)"\s*)*)?\}\s*$)json");
    return std::regex_match(body, objectPattern);
}

bool isSafeKey(const std::string& key) {
    if (key.empty()) {
        return false;
    }
    for (const auto ch : key) {
        const auto byte = static_cast<unsigned char>(ch);
        if (std::isalnum(byte) == 0 && ch != '_') {
            return false;
        }
    }
    return true;
}

std::optional<std::string> unescapeJsonString(const std::string& text) {
    std::ostringstream out;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto ch = text[i];
        if (ch != '\\') {
            out << ch;
            continue;
        }
        if (i + 1 >= text.size()) {
            return std::nullopt;
        }
        const auto escaped = text[++i];
        switch (escaped) {
        case '"':
        case '\\':
        case '/':
            out << escaped;
            break;
        case 'b':
            out << '\b';
            break;
        case 'f':
            out << '\f';
            break;
        case 'n':
            out << '\n';
            break;
        case 'r':
            out << '\r';
            break;
        case 't':
            out << '\t';
            break;
        default:
            return std::nullopt;
        }
    }
    return out.str();
}

} // namespace

std::optional<std::string> optionalStringFromBody(const std::string& body, const std::string& key) {
    if (!isNarrowJsonObject(body) || !isSafeKey(key)) {
        return std::nullopt;
    }

    const std::regex fieldPattern("\"" + key + R"json("\s*:\s*"((?:[^"\\]|\\["\\/bfnrt])*)")json");
    std::smatch match;
    if (!std::regex_search(body, match, fieldPattern)) {
        return std::nullopt;
    }
    return unescapeJsonString(match[1].str());
}

std::string expectedLeaseIdFromBody(const std::string& body) {
    return optionalStringFromBody(body, "expectedLeaseId").value_or("");
}

} // namespace psb::gateway
