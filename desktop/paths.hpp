#pragma once
#include "base.hpp"
#include <glib.h>
#include <set>

namespace vtepilot::ui {
// Match a quoted name as one item. Consume whole URLs for filtering and
// keep a diagnostic's :line[:column] outside the path.
inline constexpr char path_pattern[] =
    R"re((?<![^\s(\[=,])(?:[a-zA-Z][\w+.-]*://\S+)re"
    R"re(|"[^"/.\r\n]*[/.][^"\r\n]*"|'[^'/.\r\n]*[/.][^'\r\n]*')re"
    R"re(|[\p{L}\p{N}_.@+~%-]*/[\p{L}\p{N}_./@+~%-]+)re"
    R"re(|[\p{L}\p{N}_@+~-]*\.[\p{L}\p{N}_@+~-][\p{L}\p{N}_.@+~-]*)(?=$|[\s:),\];]))re";

inline string path_value(string value) {
    if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front())
        value = value.substr(1, value.size() - 2);
    if (value.empty() || value == "." || value == ".." || value.starts_with("//") ||
        value.find("://") != string::npos || value.find('\n') != string::npos ||
        visible(value, false) != value || value.size() > 4096)
        return {};
    if (value.find('/') == string::npos && value.find_first_not_of("0123456789.") == string::npos)
        return {};
    return value;
}

inline string path_argument(const string& value) {
    if (value.starts_with('-'))
        return path_argument("./" + value);
    const auto prefix = value.starts_with("~/") ? 2u : 0u;
    if (value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./@+%-",
                                prefix) == string::npos)
        return value;
    return value.substr(0, prefix) + shell_quote(string_view(value).substr(prefix));
}

inline vector<string> screen_paths(const string& text) {
    static auto* regex = g_regex_new(path_pattern, G_REGEX_MULTILINE, G_REGEX_MATCH_DEFAULT, nullptr);
    vector<string> matches;
    GMatchInfo* info = nullptr;
    g_regex_match(regex, text.c_str(), G_REGEX_MATCH_DEFAULT, &info);
    while (g_match_info_matches(info)) {
        g_autofree char* match = g_match_info_fetch(info, 0);
        auto value = path_value(match);
        if (!value.empty())
            matches.push_back(path_argument(value));
        g_match_info_next(info, nullptr);
    }
    g_match_info_free(info);
    vector<string> result;
    std::set<string> seen;
    for (auto it = matches.rbegin(); it != matches.rend(); ++it)
        if (safe_offer(*it) && seen.insert(*it).second)
            result.push_back(*it);
    return result;
}

inline bool image_path(const string& value) {
    const auto extension = lower(fs::path(value).extension().string());
    return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".webp" ||
           extension == ".gif" || extension == ".bmp";
}

inline string resolve_file(const string& name, const string& cwd, bool remote) {
    if (name.empty() || visible(name, false) != name)
        return {};
    if (name.starts_with('/'))
        return name;
    if (name.starts_with("~/"))
        return remote ? name : env("HOME") + name.substr(1);
    return cwd.starts_with('/') ? (fs::path(cwd) / name).string() : "";
}
} // namespace vtepilot::ui
