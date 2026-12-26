#pragma once
#include "base.hpp"
#include <fstream>
#include <sstream>

namespace vtepilot {
// Accept a single destination, never an option, a command or an scp host:path.
// Nonstandard ports, jump hosts, IPv6 addresses etc. can use OpenSSH aliases.
inline bool ssh_target(string_view dest) {
    if (dest.empty() || dest.size() > 255 || dest.front() == '-' ||
        dest.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-@") !=
            string::npos)
        return false;
    const auto at = dest.find('@');
    auto host = dest.substr(at == string::npos ? 0 : at + 1);
    return at != 0 && !host.empty() && host.front() != '-' && host.find('@') == string::npos;
}

inline constexpr size_t ssh_host_limit = 128;

inline vector<string> ssh_hosts(const fs::path& file) {
    std::ifstream in(file);
    vector<string> hosts;
    string line;
    while (hosts.size() < ssh_host_limit && std::getline(in, line)) {
        auto pos = line.find_first_not_of(" \t");
        if (pos == string::npos || lower(line.substr(pos, 4)) != "host" || pos + 4 >= line.size() ||
            string_view(" \t=").find(line[pos + 4]) == string::npos)
            continue;
        std::istringstream names(line.substr(pos + 5));
        string name;
        while (names >> name && !name.starts_with('#') && hosts.size() < ssh_host_limit) {
            if (name.size() > 2 && name.front() == '"' && name.back() == '"')
                name = name.substr(1, name.size() - 2);
            if (ssh_target(name) && std::find(hosts.begin(), hosts.end(), name) == hosts.end())
                hosts.push_back(name);
        }
    }
    return hosts;
}

// OpenSSH aliases remain read-only. Only explicitly saved destinations live here.
class SshAddresses {
    SettingsFile file{"ssh.json", "SSH 地址"};

    static vector<string> hosts(const J& data) {
        vector<string> result;
        if (!data.isMember("hosts"))
            return result;
        const auto& rows = data["hosts"];
        if (!rows.isArray() || rows.size() > ssh_host_limit)
            throw std::runtime_error("SSH 地址列表格式无效");
        for (const auto& row : rows) {
            const auto host = row.isString() ? row.asString() : string{};
            if (!ssh_target(host))
                throw std::runtime_error("已保存的 SSH 地址无效");
            if (std::find(result.begin(), result.end(), host) == result.end())
                result.push_back(host);
        }
        return result;
    }

public:
    vector<string> load() const { return hosts(file.read()); }

    void set_saved(const string& host, bool saved) const {
        if (!ssh_target(host))
            throw std::runtime_error("请输入 SSH 别名或 user@host");
        // Another window may have changed the list since this menu opened.
        const auto original = file.read();
        auto list = hosts(original);
        if (saved) {
            if (std::find(list.begin(), list.end(), host) != list.end())
                return;
            if (list.size() >= ssh_host_limit)
                throw std::runtime_error("最多保存 " + std::to_string(ssh_host_limit) +
                                         " 个 SSH 地址，请先移除一个");
            list.push_back(host);
        } else if (!std::erase(list, host))
            return;
        auto next = original;
        auto& rows = next["hosts"] = J(Json::arrayValue);
        for (const auto& item : list)
            rows.append(item);
        file.write(original, next);
    }
};

// The rc file is a pipe in the remote bash, never written to the user's home.
inline vector<string> ssh_command(const string& dest, const string& control, const string& tag,
                                  const string& rc) {
    if (!ssh_target(dest))
        throw std::runtime_error("请输入 SSH 别名或 user@host");
    string script = "VTEPILOT_DESKTOP=1 VTEPILOT_MARKER=" + tag + " VTEPILOT_BIN= VTEPILOT_SOCKET=\n" + rc;
    string cmd = "exec bash --noprofile --norc -c " +
                 shell_quote(R"(exec bash --noprofile --rcfile <(printf %s "$1") -i)") + " vtepilot " +
                 shell_quote(script);
    return {"ssh", "-tt",   "-e", "none", "-o", "ControlMaster=yes", "-o", "ControlPersist=no",
            "-S",  control, "--", dest,   cmd};
}

// Use the private master only. Never reconnect to an alias if the user disconnected.
inline vector<string> ssh_channel(vector<string> args, const string& dest, const string& control) {
    if (!ssh_target(dest) || control.empty())
        throw std::runtime_error("请先连接 SSH");
    args.insert(args.end(), {"-F", "/dev/null", "-o", "ControlMaster=no", "-o", "ControlPath=" + control,
                             "-o", "ProxyCommand=false", "--"});
    return args;
}

inline vector<string> sftp_command(const string& dest, const string& control) {
    auto args = ssh_channel({"ssh", "-T", "-s", "-o", "BatchMode=yes"}, dest, control);
    args.insert(args.end(), {dest, "sftp"});
    return args;
}

inline bool scp_path(const string& remote) {
    return (remote.starts_with('/') || remote.starts_with("~/")) &&
           remote.find_first_of("*?[]{}\\") == string::npos && visible(remote, false) == remote;
}

inline vector<string> scp_command(const string& dest, const string& control, const string& remote,
                                  const string& local, bool upload) {
    if (!local.starts_with('/') || !scp_path(remote) || remote.ends_with('/'))
        throw std::runtime_error("请选择单个文件，远程路径不能包含通配符或控制字符");
    const auto spec = dest + ":" + (remote.starts_with("~/") ? "." + remote.substr(1) : remote);
    // Request SFTP explicitly so older scp clients never send filenames to a remote shell.
    auto args = ssh_channel({"scp", "-s", "-B", "-q"}, dest, control);
    args.insert(args.end(), {upload ? local : spec, upload ? spec : local});
    return args;
}
} // namespace vtepilot
