#pragma once
#include "base.hpp"
#include <pty.h>

namespace vtepilot {
// The relay and the in-process TUI use the same PTY, startup files and event markers.
class ShellPty {
    Fd master;
    pid_t pid = -1;
    int status = 0;

public:
    const string tag = random_id();
    ShellPty(const Settings&, const termios* initial, const winsize& size,
             const std::function<void()>& prepare_child);
    ~ShellPty();

    int fd() const { return master.n; }

    bool exited();
    int finish();
};
} // namespace vtepilot
