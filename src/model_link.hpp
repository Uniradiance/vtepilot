#pragma once
#include "base.hpp"
#include <poll.h>

namespace vtepilot {
// One bounded relay per backend. The isolated runtime sees a Unix socket, never
// the host network namespace. Its peer cannot choose a destination or port.
class ModelLink {
    struct Pipe {
        Fd fd;
        string buffer;
        bool eof = false, shut = false;
        void watch(vector<pollfd>& fds, const Pipe& other) const;
        bool move_to(Pipe& other);
    };

    struct Connection {
        Pipe guest, local;
        bool connecting = true;
        Millis last = now();
        bool pump();
    };

    std::vector<Connection> clients;
    Fd listener;
    int port = 0;
    string dir;

public:
    explicit ModelLink(int port);
    ~ModelLink();

    string path() const { return dir + "/model.sock"; }

    void pump();
    void watch(vector<pollfd>& fds) const;
};

int loopback_port(string_view endpoint);
} // namespace vtepilot
