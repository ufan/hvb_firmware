#include "gateway_request_json.h"

#include <cctype>
#include <limits>
#include <regex>
#include <sstream>

namespace psb::gateway {

namespace {

bool isBlank(const std::string& body) {
    for (const auto ch : body) {
        if (std::isspace(static_cast<unsigned char>(ch)) == 0) {
            return false;
        }
    }
    return true;
}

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
        R"json(^\s*\{\s*(?:(?:"[A-Za-z0-9_]+")\s*:\s*(?:"(?:[^"\\]|\\["\\/bfnrt])*"|-?[0-9]+)\s*(?:,\s*(?:"[A-Za-z0-9_]+")\s*:\s*(?:"(?:[^"\\]|\\["\\/bfnrt])*"|-?[0-9]+)\s*)*)?\}\s*$)json");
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

RequestJsonStringParse stringParseFromBody(const std::string& body, const std::string& key) {
    if (isBlank(body)) {
        return {RequestJsonStringStatus::EmptyBody, {}};
    }
    if (!isSafeKey(key) || !isNarrowJsonObject(body)) {
        return {RequestJsonStringStatus::Invalid, {}};
    }

    const std::regex fieldPattern("\"" + key + R"json("\s*:\s*"((?:[^"\\]|\\["\\/bfnrt])*)")json");
    std::smatch match;
    if (!std::regex_search(body, match, fieldPattern)) {
        const std::regex keyPattern("\"" + key + R"json("\s*:)json");
        if (std::regex_search(body, keyPattern)) {
            return {RequestJsonStringStatus::Invalid, {}};
        }
        return {RequestJsonStringStatus::Missing, {}};
    }
    const auto value = unescapeJsonString(match[1].str());
    if (!value.has_value()) {
        return {RequestJsonStringStatus::Invalid, {}};
    }
    return {RequestJsonStringStatus::Present, *value};
}

RequestJsonStringParse expectedLeaseIdParseFromBody(const std::string& body) {
    auto parse = stringParseFromBody(body, "expectedLeaseId");
    if (parse.status == RequestJsonStringStatus::Present && parse.value.empty()) {
        parse.status = RequestJsonStringStatus::Invalid;
    }
    return parse;
}

std::optional<std::string> optionalStringFromBody(const std::string& body, const std::string& key) {
    const auto parse = stringParseFromBody(body, key);
    if (parse.status != RequestJsonStringStatus::Present) {
        return std::nullopt;
    }
    return parse.value;
}

std::optional<int> optionalIntFromBody(const std::string& body, const std::string& key) {
    if (isBlank(body) || !isSafeKey(key) || !isNarrowJsonObject(body)) {
        return std::nullopt;
    }

    const std::regex fieldPattern("\"" + key + R"json("\s*:\s*(-?[0-9]+))json");
    std::smatch match;
    if (!std::regex_search(body, match, fieldPattern)) {
        return std::nullopt;
    }
    try {
        const auto value = std::stoll(match[1].str());
        if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
            return std::nullopt;
        }
        return static_cast<int>(value);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string expectedLeaseIdFromBody(const std::string& body) {
    const auto parse = expectedLeaseIdParseFromBody(body);
    if (parse.status != RequestJsonStringStatus::Present) {
        return "";
    }
    return parse.value;
}

} // namespace psb::gateway
