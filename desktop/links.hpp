#pragma once
#include "base.hpp"
#include <glib.h>

namespace vtepilot::ui {
// VTE and GRegex both use PCRE2. Stop at prose delimiters, including those
// commonly used without surrounding spaces in Chinese.
inline constexpr char web_pattern[] =
    R"re((?i)(?<![a-z0-9_+.-])https?://[^\s\p{Z}\p{C}<>"'\x60\\|│“”‘’。，！？、；：（）《》【】…]+)re"
    R"re((?<![.,;:!?]))re";

inline bool valid_web_url(const string& url) {
    for (size_t pos = 0; pos < url.size();) {
        const auto ch = rune(url, pos);
        if (hidden(ch.value) || g_unichar_isspace(ch.value) || ch.value == '\\')
            return false;
        pos += ch.len;
    }
    g_autoptr(GUri) uri = g_uri_parse(url.c_str(), G_URI_FLAGS_ENCODED, nullptr);
    if (!uri || !g_uri_get_host(uri) || !*g_uri_get_host(uri))
        return false;
    const string_view scheme = g_uri_get_scheme(uri);
    return scheme == "http" || scheme == "https";
}

// Trim punctuation only from plain text. Keep balanced parentheses in paths
// and brackets around IPv6 addresses. Explicit hyperlink targets are exact.
inline string plain_web_url(string text) {
    auto balance = [&](char open, char close) {
        return std::count(text.begin(), text.end(), open) - std::count(text.begin(), text.end(), close);
    };
    auto round = balance('(', ')'), square = balance('[', ']'), curly = balance('{', '}');
    while (!text.empty()) {
        const char last = text.back();
        if (string_view(".,;:!?").find(last) != string_view::npos || (last == ')' && round++ < 0) ||
            (last == ']' && square++ < 0) || (last == '}' && curly++ < 0))
            text.pop_back();
        else
            break;
    }
    return valid_web_url(text) ? text : "";
}

inline string escaped_markup(string_view text) {
    g_autofree char* escaped = g_markup_escape_text(text.data(), text.size());
    return escaped;
}

inline string url_markup(const string& url) {
    const auto escaped = escaped_markup(url);
    return "<a href=\"" + escaped + "\">" + escaped + "</a>";
}

inline string web_markup(const string& text) {
    if (text.find("://") == string::npos)
        return escaped_markup(text);
    static auto* pattern = g_regex_new(web_pattern, G_REGEX_OPTIMIZE, G_REGEX_MATCH_DEFAULT, nullptr);
    g_autoptr(GMatchInfo) matches = nullptr;
    g_regex_match(pattern, text.c_str(), G_REGEX_MATCH_DEFAULT, &matches);
    string result;
    size_t offset = 0;
    while (g_match_info_matches(matches)) {
        int begin, end;
        g_match_info_fetch_pos(matches, 0, &begin, &end);
        const auto url = plain_web_url(text.substr(begin, end - begin));
        if (!url.empty()) {
            result += escaped_markup(string_view(text).substr(offset, begin - offset));
            result += url_markup(url);
            offset = begin + url.size();
        }
        g_match_info_next(matches, nullptr);
    }
    return result + escaped_markup(string_view(text).substr(offset));
}
} // namespace vtepilot::ui
