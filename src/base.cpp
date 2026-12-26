#include "base.hpp"
#include <utf8proc.h>
#include <cstring>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace vtepilot {
volatile sig_atomic_t stopping = 0;
volatile sig_atomic_t resized = 0;

static void stop(int) {
    stopping = 1;
}

static void resize(int) {
    resized = 1;
}

void signals() {
    struct sigaction sa{};
    sa.sa_handler = stop;
    for (int s : {SIGHUP, SIGTERM, SIGINT, SIGQUIT})
        sigaction(s, &sa, nullptr);
    sa.sa_handler = resize;
    sigaction(SIGWINCH, &sa, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
}

void reset_signals() {
    for (int s : {SIGHUP, SIGTERM, SIGINT, SIGQUIT, SIGWINCH, SIGPIPE})
        std::signal(s, SIG_DFL);
}

void sys_error(const string& what) {
    throw std::runtime_error(what + " · " + strerror(errno));
}

void nonblock(int fd) {
    int f = fcntl(fd, F_GETFL);
    if (f < 0 || fcntl(fd, F_SETFL, f | O_NONBLOCK) < 0)
        sys_error("fcntl");
}

bool flush(int fd, string& data) {
    if (data.empty())
        return true;
    ssize_t n = write(fd, data.data(), data.size());
    if (n < 0)
        return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
    data.erase(0, n);
    return n != 0;
}

bool write_all(int fd, string_view bytes) {
    while (!bytes.empty()) {
        ssize_t n = write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        bytes.remove_prefix(n);
    }
    return true;
}

string random_id() {
    unsigned char b[16];
    if (getrandom(b, sizeof b, 0) != sizeof b)
        sys_error("getrandom");
    const char* h = "0123456789abcdef";
    string result;
    for (auto v : b) {
        result += h[v >> 4];
        result += h[v & 15];
    }
    return result;
}

string env(const char* key, const string& fallback) {
    auto v = getenv(key);
    return v && *v ? string(v) : fallback;
}

string read_file(const fs::path& path, size_t limit) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("无法打开 " + path.string());
    string text(limit + 1, '\0');
    in.read(text.data(), text.size());
    text.resize(in.gcount());
    if (text.size() > limit || in.bad())
        throw std::runtime_error("读取失败或文件超过限制");
    return text;
}

string trim(string_view s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    return a == string_view::npos ? "" : string(s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1));
}

string json(const J& obj) {
    Json::StreamWriterBuilder b;
    b["indentation"] = "";
    b["emitUTF8"] = true;
    return Json::writeString(b, obj);
}

J parse(string_view s) {
    Json::CharReaderBuilder b;
    b["stackLimit"] = 80;
    b["collectComments"] = false;
    b["allowComments"] = false;
    b["failIfExtra"] = true;
    b["rejectDupKeys"] = true;
    std::unique_ptr<Json::CharReader> r(b.newCharReader());
    J obj;
    if (!r->parse(s.data(), s.data() + s.size(), &obj, nullptr) || !obj.isObject())
        throw std::runtime_error("需要有效的 JSON 对象");
    return obj;
}

static constexpr size_t storage_limit = 1024 * 1024;

SettingsFile::SettingsFile(const char* filename, const char* description) : label(description) {
    const auto root = fs::path(env("XDG_CONFIG_HOME", env("HOME") + "/.config"));
    if (!root.is_absolute())
        throw std::runtime_error("请为 XDG_CONFIG_HOME 指定绝对路径");
    path = root / "vtepilot" / filename;
}

J SettingsFile::read() const {
    Fd fd(open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!fd && errno == ENOENT)
        return J(Json::objectValue);
    if (!fd)
        sys_error("无法读取" + label);
    struct stat st{};
    if (fstat(fd.n, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077))
        throw std::runtime_error(label + "需为本人所有且权限为 0600");
    return parse(read_file("/proc/self/fd/" + std::to_string(fd.n), storage_limit));
}

void SettingsFile::write(const J& original, const J& next) const {
    const string bytes = event_line(next);
    if (bytes.size() > storage_limit)
        throw std::runtime_error(label + "总大小超过 1 MiB");
    auto dir = path.parent_path();
    fs::create_directories(dir.parent_path());
    if (mkdir(dir.c_str(), 0700) && errno != EEXIST)
        sys_error("创建设置目录失败");
    Fd lock(open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!lock || flock(lock.n, LOCK_EX | LOCK_NB))
        sys_error("锁定设置失败");
    if (read() != original)
        throw std::runtime_error("其他窗口已修改" + label + "，请重新打开");
    const auto tmp = dir / (".settings-" + random_id());
    Fd out(open(tmp.c_str(), O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600));
    if (!out)
        sys_error("创建设置文件失败");
    if (!write_all(out.n, bytes) || fsync(out.n) || rename(tmp.c_str(), path.c_str())) {
        int problem = errno;
        unlink(tmp.c_str());
        errno = problem;
        sys_error("保存" + label + "失败");
    }
}

string field(const J& obj, const char* name, const string& fallback) {
    return obj.isObject() && obj[name].isString() ? obj[name].asString() : fallback;
}

int number(const J& obj, const char* name, int fallback) {
    return obj.isObject() && obj[name].isInt() ? obj[name].asInt() : fallback;
}

bool boolean(const J& obj, const char* name, bool fallback) {
    return obj.isObject() && obj[name].isBool() ? obj[name].asBool() : fallback;
}

string lower(string_view s) {
    string x(s);
    for (char& c : x)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return x;
}

vector<string> split(string_view s, char delim) {
    vector<string> lines;
    for (;;) {
        auto n = s.find(delim);
        lines.emplace_back(s.substr(0, n));
        if (n == s.npos)
            return lines;
        s.remove_prefix(n + 1);
    }
}

string shell_quote(string_view word) {
    string out = "'";
    for (char c : word)
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    return out + "'";
}

void exec_command(vector<string> args) {
    vector<char*> p;
    for (auto& s : args)
        p.push_back(s.data());
    p.push_back(nullptr);
    execvp(p[0], p.data());
    dprintf(STDERR_FILENO, "%s: %s\n", p[0], strerror(errno));
    _exit(127);
}

Fd connect_local(const string& path) {
    sockaddr_un addr{};
    if (path.empty() || path.size() >= sizeof addr.sun_path)
        return {};
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    Fd f(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!f || connect(f.n, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0)
        return {};
    ucred u{};
    socklen_t len = sizeof u;
    if (getsockopt(f.n, SOL_SOCKET, SO_PEERCRED, &u, &len) != 0 || u.uid != getuid())
        return {};
    return f;
}

Rune rune(string_view text, size_t pos) {
    utf8proc_int32_t ch = 0;
    if (pos >= text.size())
        return {0, 0, 0};
    ssize_t n =
        utf8proc_iterate(reinterpret_cast<const unsigned char*>(text.data() + pos), text.size() - pos, &ch);
    if (n < 0)
        return {0xfffd, 1, 1};
    return {ch, utf8proc_charwidth(ch), static_cast<size_t>(n)};
}

bool hidden(int cp) {
    auto c = utf8proc_category(cp);
    return utf8proc_get_property(cp)->ignorable || c == UTF8PROC_CATEGORY_CC || c == UTF8PROC_CATEGORY_CF ||
           c == UTF8PROC_CATEGORY_ZL || c == UTF8PROC_CATEGORY_ZP || c == UTF8PROC_CATEGORY_CS ||
           cp == 0x034f || cp == 0x2800 || cp == 0xfffd;
}

string visible(string_view text, bool multiline) {
    string result;
    result.reserve(text.size());
    for (size_t p = 0; p < text.size();) {
        auto r = rune(text, p);
        if (r.value == '\n' && multiline)
            result += '\n';
        else if (r.value == '\t')
            result += "    ";
        else if (r.value == '\r' && p + 1 < text.size() && text[p + 1] == '\n') {
        } else if (hidden(r.value))
            result += "�";
        else
            result.append(text, p, r.len);
        p += r.len;
    }
    return result;
}

int width(string_view s) {
    int n = 0;
    for (size_t i = 0; i < s.size();) {
        auto r = rune(s, i);
        n += r.columns;
        i += r.len;
    }
    return n;
}

string crop(string_view s, int cols) {
    size_t i = 0;
    while (i < s.size()) {
        auto r = rune(s, i);
        if (r.columns > cols)
            break;
        cols -= r.columns;
        i += r.len;
    }
    return string(s.substr(0, i));
}

size_t start_byte(string_view text, size_t pos) {
    if (pos >= text.size())
        return text.size();
    while (pos && (text[pos] & 0xc0) == 0x80)
        --pos;
    return pos;
}

size_t prev_byte(string_view text, size_t pos) {
    return pos ? start_byte(text, pos - 1) : 0;
}

string prefix_bytes(string_view s, size_t max) {
    return string(s.substr(0, start_byte(s, max)));
}

string suffix_bytes(string_view s, size_t max) {
    size_t pos = s.size() > max ? s.size() - max : 0;
    while (pos < s.size() && (s[pos] & 0xc0) == 0x80)
        ++pos;
    return string(s.substr(pos));
}

static bool safe_line(string_view cmd) {
    if (cmd.empty() || cmd != trim(cmd) || cmd[0] == '#' || cmd.starts_with("$ "))
        return false;
    for (size_t i = 0; i < cmd.size();) {
        auto r = rune(cmd, i);
        if (hidden(r.value) || r.columns == 0 ||
            (r.value != ' ' && utf8proc_category(r.value) == UTF8PROC_CATEGORY_ZS))
            return false;
        i += r.len;
    }
    return true;
}

bool safe_offer(string_view cmd, CommandPolicy policy) {
    if (cmd.size() > 4096)
        return false;
    auto newline = cmd.find('\n');
    if (newline == cmd.npos)
        return safe_line(cmd);
    return policy == CommandPolicy::desktop && safe_line(cmd.substr(0, newline)) &&
           safe_line(cmd.substr(newline + 1));
}

static bool contains_any(string_view s, std::initializer_list<string_view> needles) {
    for (auto p : needles)
        if (s.find(p) != s.npos)
            return true;
    return false;
}

bool sensitive(string_view text) {
    auto s = lower(text);
    for (size_t p = 0; (p = s.find("://", p)) != string::npos;) {
        p += 3;
        const auto end = s.find_first_of("/ \t\n?#", p);
        if (string_view(s).substr(p, end - p).find('@') != string_view::npos)
            return true;
    }
    if (contains_any(s, {"private key-----", "authorization:", "bearer ", "ghp_", "github_pat_", "sk-proj-",
                         "xoxb-", "aws_secret_access_key", "set-cookie:", "cookie: ", ".netrc", "/.ssh/",
                         "id_ed25519", "id_rsa", "vtepilot_model_key", "vtepilot_search_key", "密码：",
                         "密码:"}))
        return true;
    for (string_view key : {"password", "passwd", "passphrase", "token", "api_key", "api-key", "apikey",
                            "secret", "access_key"}) {
        size_t i = 0;
        while ((i = s.find(key, i)) != string::npos) {
            i += key.size();
            auto p = s.find_first_not_of(" \t\"'", i);
            if (p != string::npos && (s[p] == '=' || s[p] == ':'))
                return true;
        }
    }
    return false;
}

bool needs_review(string_view cmd) {
    if (contains_any(cmd, {"\n", "$(", "`", "|", "&&", ";", "||", "&", "<", ">", "/etc/", "/dev/", "/root/",
                           "/proc/", "/sys/"}))
        return true;
    auto s = " " + lower(cmd) + " ";
    for (char& c : s)
        if (string_view("/\t|;&()").find(c) != string_view::npos)
            c = ' ';
    return sensitive(cmd) ||
           contains_any(s,
                        {" sudo ",   " su ",       " doas ",      " pkexec ", " ssh ",          " sftp ",
                         " vim ",    " nvim ",     " nano ",      " less ",   " man ",          " top ",
                         " htop ",   " passwd ",   " gpg ",       " env ",    " printenv ",     " export ",
                         " read ",   " login ",    " systemctl ", " pacman ", " yay ",          " paru ",
                         " rm ",     " curl ",     " wget ",      " dd ",     " mkfs",          " mount ",
                         " reboot ", " shutdown ", " chown ",     " chmod ",  " tee ",          " .env",
                         " token",   " password",  " secret",     " api_key", " source ",       " git push ",
                         " eval ",   " bash ",     " sh ",        " zsh ",    " make install ", " history ",
                         " docker ", " podman "});
}
} // namespace vtepilot
