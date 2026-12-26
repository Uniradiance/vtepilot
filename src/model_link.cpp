#include "model_link.hpp"
#include <arpa/inet.h>
#include <charconv>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace vtepilot {
int loopback_port(string_view endpoint) {
    constexpr string_view urls[] = {"http://127.0.0.1:", "http://localhost:"};
    for (auto prefix : urls) {
        if (!endpoint.starts_with(prefix))
            continue;
        auto rest = endpoint.substr(prefix.size());
        auto digits = rest.substr(0, rest.find('/'));
        int port = 0;
        auto [end, status] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
        if (status == std::errc{} && end == digits.data() + digits.size() && port > 0 && port <= 65535 &&
            rest.find_first_of(" \t@?#\\") == string_view::npos)
            return port;
    }
    throw std::runtime_error("隔离后端需要一个本机模型地址，例如 http://127.0.0.1:8080/v1");
}

ModelLink::ModelLink(int p) : port(p) {
    dir = "/tmp/vtepilot-model-XXXXXX";
    if (!mkdtemp(dir.data()))
        sys_error("model dir");
    // HTTPS and named services bind this path in the host's HTTP relay.
    if (!port)
        return;
    listener.reset(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener) {
        rmdir(dir.c_str());
        sys_error("model socket");
    }
    const auto filename = path();
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, filename.c_str(), filename.size() + 1);
    // Only the owner can traverse the 0700 parent on the host. The read-only
    // socket bind mount also works for a remapped, unprivileged container UID.
    if (bind(listener.n, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 ||
        chmod(filename.c_str(), 0666) < 0 || listen(listener.n, 8) < 0) {
        const int err = errno;
        unlink(filename.c_str());
        rmdir(dir.c_str());
        errno = err;
        sys_error("model bind");
    }
}

ModelLink::~ModelLink() {
    unlink((dir + "/search.sock").c_str());
    unlink(path().c_str());
    rmdir(dir.c_str());
}

void ModelLink::Pipe::watch(vector<pollfd>& fds, const Pipe& other) const {
    short events = 0;
    if (!eof && buffer.empty())
        events |= POLLIN;
    if (!other.buffer.empty())
        events |= POLLOUT;
    if (events)
        fds.push_back({fd.n, events, 0});
}

bool ModelLink::Pipe::move_to(Pipe& other) {
    if (!eof && buffer.empty()) {
        char chunk[65536];
        auto n = read(fd.n, chunk, sizeof chunk);
        if (n > 0)
            buffer.assign(chunk, n);
        else if (!n)
            eof = true;
        else if (errno != EAGAIN && errno != EINTR)
            return false;
    }
    if (!flush(other.fd.n, buffer))
        return false;
    if (eof && buffer.empty() && !shut) {
        shutdown(other.fd.n, SHUT_WR);
        shut = true;
    }
    return true;
}

bool ModelLink::Connection::pump() {
    if (now() - last > 360000)
        return false;
    if (connecting) {
        pollfd poller{local.fd.n, POLLOUT, 0};
        if (poll(&poller, 1, 0) <= 0)
            return true;
        int error = 0;
        socklen_t len = sizeof error;
        if (getsockopt(local.fd.n, SOL_SOCKET, SO_ERROR, &error, &len) != 0 || error)
            return false;
        connecting = false;
    }
    pollfd io[] = {{guest.fd.n, POLLIN, 0}, {local.fd.n, POLLIN, 0}};
    if (poll(io, 2, 0) > 0)
        last = now();
    return guest.move_to(local) && local.move_to(guest) && !(guest.shut && local.shut);
}

void ModelLink::pump() {
    if (!listener)
        return;
    std::erase_if(clients, [](Connection& c) { return !c.pump(); });
    for (int i = 0; i < 8; ++i) {
        Fd guest(accept4(listener.n, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (!guest)
            break;
        if (clients.size() >= 12)
            continue;
        Fd local(socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!local)
            continue;
        sockaddr_in dest{};
        dest.sin_family = AF_INET;
        dest.sin_port = htons(port);
        dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(local.n, reinterpret_cast<sockaddr*>(&dest), sizeof dest) < 0 && errno != EINPROGRESS)
            continue;
        Connection c;
        c.local.fd = std::move(local);
        c.guest.fd = std::move(guest);
        clients.push_back(std::move(c));
    }
}

void ModelLink::watch(vector<pollfd>& fds) const {
    if (!listener)
        return;
    fds.push_back({listener.n, POLLIN, 0});
    for (const auto& c : clients) {
        if (c.connecting)
            fds.push_back({c.local.fd.n, POLLOUT, 0});
        else {
            c.guest.watch(fds, c.local);
            c.local.watch(fds, c.guest);
        }
    }
}
} // namespace vtepilot
