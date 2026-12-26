#include "bridge.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace vtepilot {
Bridge::Bridge(const string& socket_path, CommandPolicy commands) : path(socket_path), policy(commands) {
    if (path.empty())
        return;
    // The dock owns its PTY directly. Only the line editor needs the local socket.
    active = policy == CommandPolicy::dock;
    struct stat st{};
    auto dir = fs::path(path).parent_path();
    if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077))
        throw std::runtime_error("本地通道目录必须为当前用户私有");
    // A crash can leave the socket file behind. The directory lock dies with
    // the panel, so two relaunches cannot both reclaim the same stale socket.
    lease.reset(open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!lease || flock(lease.n, LOCK_EX | LOCK_NB) < 0)
        throw std::runtime_error("这个配对目录已被另一个面板占用");
    if (lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && st.st_uid == getuid()) {
        if (!connect_local(path) && errno == ECONNREFUSED)
            unlink(path.c_str());
    }
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path)
        throw std::runtime_error("通道路径过长");
    memcpy(a.sun_path, path.c_str(), path.size() + 1);
    server.reset(socket(AF_UNIX, SOCK_CLOEXEC | SOCK_NONBLOCK | SOCK_STREAM, 0));
    if (!server)
        sys_error("socket");
    if (bind(server.n, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0)
        throw std::runtime_error("此终端已有助手面板或通道被占用");
    if (listen(server.n, 8) < 0) {
        unlink(path.c_str());
        sys_error("listen");
    }
}

Bridge::~Bridge() {
    if (server) {
        auto name = fs::path(path).filename().string();
        unlinkat(lease.n, (name + ".paused").c_str(), 0);
        unlinkat(lease.n, name.c_str(), 0);
    }
}

void Bridge::pause(bool paused) {
    if (!server)
        return;
    const string flag = path + ".paused";
    if (paused) {
        Fd marker(open(flag.c_str(), O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_EXCL | O_WRONLY, 0600));
        if (!marker && errno != EEXIST)
            sys_error("暂停采集");
    } else if (unlink(flag.c_str()) != 0 && errno != ENOENT)
        sys_error("恢复采集");
}

bool Bridge::read_peer(Peer& p, const Handler& handle) {
    if (!p.shell && now() - p.opened > 1500)
        return false;
    for (int i = 0; i < 64; i++) {
        char b[32768];
        auto n = read(p.fd.n, b, sizeof b);
        if (n < 0)
            return errno == EINTR || errno == EAGAIN;
        if (!n)
            return false;
        p.input.append(b, n);
        if (p.input.size() > max_packet)
            return false;
        size_t pos = 0;
        for (;;) {
            auto end = p.input.find('\n', pos);
            if (end == string::npos)
                break;
            J msg;
            try {
                msg = parse(string_view(p.input).substr(pos, end - pos));
            } catch (const std::exception&) {
                return false;
            }
            pos = end + 1;
            auto k = field(msg, "kind");
            if (!p.shell &&
                (k == "take" || k == "take-run" || (k == "take-path" && policy == CommandPolicy::desktop))) {
                J response;
                auto text = active ? handle(msg) : "";
                response["command"] = safe_offer(text, policy) ? text : "";
                write_all(p.fd.n, event_line(response));
                return false;
            }
            if (!p.shell) {
                if (k != "shell" || active || number(msg, "pid") != p.pid)
                    return false;
                active = p.shell = true;
            } else if (k == "clipboard" && policy == CommandPolicy::desktop) {
                if (clipboard && msg["time"].isInt64())
                    clipboard(field(msg, "data"), msg["time"].asInt64());
                continue;
            } else if (k != "idle" && k != "start" && k != "record")
                return false;
            (void)handle(msg);
        }
        p.input.erase(0, pos);
    }
    return true;
}

void Bridge::pump(const Handler& handle) {
    if (!server)
        return;
    for (int i = 0; i < 8; i++) {
        Fd fd(accept4(server.n, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (!fd)
            break;
        ucred peer{};
        socklen_t n = sizeof peer;
        if (clients.size() < 8 && getsockopt(fd.n, SOL_SOCKET, SO_PEERCRED, &peer, &n) == 0 &&
            peer.uid == getuid())
            clients.push_back({std::move(fd), peer.pid, {}, now(), false});
    }
    auto it = clients.begin();
    while (it != clients.end()) {
        if (read_peer(*it, handle)) {
            ++it;
            continue;
        }
        if (it->shell) {
            active = false;
            J lost;
            lost["kind"] = "disconnect";
            handle(lost);
        }
        it = clients.erase(it);
    }
}
} // namespace vtepilot
