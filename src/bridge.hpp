#pragma once
#include "base.hpp"
#include <poll.h>

namespace vtepilot {
// Per-window socket. A shell may publish records but cannot dictate a prompt
// or ask the panel to invoke a tool. The line editor takes one pending string.
class Bridge {
    struct Peer {
        Fd fd;
        pid_t pid;
        string input;
        Millis opened;
        bool shell = false;
    };

    string path;
    CommandPolicy policy;
    Fd server, lease;
    vector<Peer> clients;
    bool active = false;
    using Handler = std::function<string(const J&)>;
    bool read_peer(Peer&, const Handler&);

public:
    explicit Bridge(const string& socket, CommandPolicy policy = CommandPolicy::sidebar);
    ~Bridge();
    void pause(bool paused);

    bool paused() const { return server && access((path + ".paused").c_str(), F_OK) == 0; }

    void pump(const Handler&);

    // Desktop-only, transient terminal requests bypass command history.
    std::function<void(const string&, Millis)> clipboard;

    void watch(vector<pollfd>& fds) const {
        if (server)
            fds.push_back({server.n, POLLIN, 0});
        for (const auto& peer : clients)
            fds.push_back({peer.fd.n, POLLIN, 0});
    }

    bool connected() const { return active; }
};
} // namespace vtepilot
