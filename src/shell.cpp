#include "capture.hpp"
#include "shell.hpp"
#include "ssh.hpp"
#include "touch_mode.hpp"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>

namespace vtepilot {
// A panel connection is intentionally one way. Bytes arriving here can never
// become keyboard input. Only the interactive line-editor binding calls take.
class Reporter {
    string path, outbound;
    Fd peer;
    J state;
    Millis next = 0;

public:
    explicit Reporter(string socket) : path(std::move(socket)) { reconnect(); }

    void reconnect() {
        if (peer || now() < next)
            return;
        next = now() + 400;
        peer = connect_local(path);
        if (!peer)
            return;
        J hello;
        hello["kind"] = "shell";
        hello["pid"] = getpid();
        outbound = event_line(hello);
        if (!state.isNull())
            outbound += event_line(state);
        send();
    }

    void send() {
        if (peer && !flush(peer.n, outbound))
            drop();
    }

    void report(const J& ev) {
        if (ev["kind"] == "idle" || ev["kind"] == "start") {
            state = ev;
            if (ev["kind"] == "start") {
                state["command"] = "";
                state["discarded"] = true;
            }
        }
        if (!peer)
            return;
        if (outbound.size() > max_packet) {
            drop();
            return;
        }
        outbound += event_line(ev);
        send();
    }

    void drop() {
        peer.reset();
        outbound.clear();
    }

    bool connected() const { return bool(peer); }

    pollfd interest() const { return {peer.n, short(POLLIN | (outbound.empty() ? 0 : POLLOUT)), 0}; }
};

class Tty {
    termios saved{};
    bool raw = false;

public:
    Tty() {
        if (tcgetattr(STDIN_FILENO, &saved) != 0 || !isatty(STDOUT_FILENO))
            throw std::runtime_error("终端转发需要真实 TTY");
    }

    const termios* initial() const { return &saved; }

    void enter() {
        auto t = saved;
        cfmakeraw(&t);
        if (tcsetattr(STDIN_FILENO, TCSANOW, &t) < 0)
            sys_error("tcsetattr");
        raw = true;
    }

    ~Tty() {
        if (raw)
            tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    }
};

static void start_shell(const Settings& s, const string& tag) {
    reset_signals();
    prctl(PR_SET_PDEATHSIG, SIGHUP);
    setenv("VTEPILOT_MARKER", tag.c_str(), 1);
    setenv("VTEPILOT_SOCKET", s.socket.c_str(), 1);
    setenv("VTEPILOT_BIN", s.bin.c_str(), 1);
    unsetenv("KITTY_LISTEN_ON");
    unsetenv("VTEPILOT_MODEL_KEY");
    unsetenv("VTEPILOT_SEARCH_KEY");
    unsetenv("VTEPILOT_SEARCH_TOKEN");
    if (!s.ssh.empty()) {
        unsetenv("VTEPILOT_MARKER");
        unsetenv("VTEPILOT_SOCKET");
        unsetenv("VTEPILOT_BIN");
        unsetenv("VTEPILOT_DESKTOP");
        exec_command(ssh_command(s.ssh, s.control, tag, read_file(s.data + "/shell/bash.rc", 65536)));
    } else if (s.shell == "bash") {
        exec_command({"bash", "--rcfile", s.data + "/shell/bash.rc", "-i"});
    } else {
        if (auto v = getenv("ZDOTDIR"))
            setenv("VTEPILOT_OLD_ZDOTDIR", v, 1);
        else
            unsetenv("VTEPILOT_OLD_ZDOTDIR");
        setenv("ZDOTDIR", (s.data + "/shell/zsh").c_str(), 1);
        exec_command({"zsh", "-i"});
    }
}

// Observe only bytes that will reach VTE, independently of the command log.
// A prompt also disarms tracking if a killed application failed to restore it.
class TerminalReporter {
    Fd file;
    TerminalModes modes;
    TouchMode current;

public:
    explicit TerminalReporter(bool desktop) {
        if (desktop && env("VTEPILOT_TOUCH_FD") == std::to_string(touch_mode_fd)) {
            const auto seals = fcntl(touch_mode_fd, F_GET_SEALS);
            if (seals >= 0 && (seals & mode_seals) == mode_seals)
                file.reset(touch_mode_fd);
        }
        unsetenv("VTEPILOT_TOUCH_FD");
    }

    void close_child() { file.reset(); }

    void update(string_view output, bool prompt, Reporter& reporter) {
        if (!file)
            return;
        if (prompt)
            modes.reset();
        else
            modes.feed(output, [&](string_view encoded, Millis started) {
                if (!reporter.connected())
                    return;
                J ev;
                ev["kind"] = "clipboard";
                ev["time"] = Json::Int64(started);
                ev["data"] = string(encoded);
                reporter.report(ev);
            });
        TouchMode next{modes.target(), modes.drag(), modes.release(), current.revision};
        if (next == current)
            return;
        ++next.revision;
        ssize_t written;
        do {
            written = pwrite(file.n, &next, sizeof next, 0);
        } while (written < 0 && errno == EINTR);
        if (written != sizeof next)
            sys_error("更新终端触摸模式");
        current = next;
    }
};

static string fetch_offer(const string& socket, const string& kind, const string& cwd, CommandPolicy policy);

// An SSH Readline binding temporarily reads its reply from the TTY. Keep
// subsequent keystrokes behind that reply, even if two shortcuts arrived in
// one read. Only the three local key chords can enable a remote request.
class SshInput {
    string queued;
    string_view waiting;
    bool prefix = false;
    Millis deadline = 0;

public:
    size_t size() const { return queued.size(); }

    void forward(string& input, bool prompt, string_view bytes = {}) {
        queued.append(bytes);
        if (!prompt || now() >= deadline) {
            waiting = {};
            if (!prompt)
                prefix = false;
        }
        if (!waiting.empty() || queued.empty())
            return;
        size_t count = 0;
        if (prompt) {
            for (unsigned char c : queued) {
                ++count;
                if (prefix)
                    waiting = c == 16 ? "take-path" : c == 1 ? "take" : c == 29 ? "take-run" : "";
                prefix = c == 24;
                if (!waiting.empty()) {
                    deadline = now() + 3000;
                    break;
                }
            }
        } else
            count = queued.size();
        input.append(queued, 0, count);
        queued.erase(0, count);
    }

    bool requested(string_view kind) {
        if (waiting.empty() || (kind != "cancel" && kind != waiting))
            return false;
        waiting = {};
        return kind != "cancel" && now() < deadline;
    }
};

ShellPty::ShellPty(const Settings& s, const termios* initial, const winsize& size,
                   const std::function<void()>& prepare_child) {
    int fd;
    pid = forkpty(&fd, nullptr, initial, &size);
    if (pid < 0)
        sys_error("forkpty");
    if (pid == 0) {
        prepare_child();
        start_shell(s, tag);
        _exit(127);
    }
    master.reset(fd);
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
        sys_error("fcntl");
    nonblock(fd);
}

ShellPty::~ShellPty() {
    finish();
}

bool ShellPty::exited() {
    if (pid > 0 && waitpid(pid, &status, WNOHANG) == pid)
        pid = -1;
    return pid < 0;
}

int ShellPty::finish() {
    master.reset();
    for (int i = 0; i < 30 && !exited(); ++i)
        usleep(10000);
    if (!exited()) {
        kill(pid, SIGHUP);
        waitpid(pid, &status, WNOHANG);
        pid = -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

int shell_main(const Settings& s) {
    Tty tty;
    winsize size{};
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) < 0)
        sys_error("TIOCGWINSZ");
    const bool desktop = env("VTEPILOT_DESKTOP") == "1";
    TerminalReporter terminal(desktop);
    ShellPty shell(s, tty.initial(), size, [&] { terminal.close_child(); });
    const int fd = shell.fd();
    tty.enter();
    Reporter reporter(s.socket);
    const string flag = s.socket + ".paused";
    auto recording = [&]() {
        return reporter.connected() && access(flag.c_str(), F_OK) < 0 && errno == ENOENT;
    };
    bool prompt = false;
    const bool remote = desktop && !s.ssh.empty();
    SshInput keys;
    Capture capture(
        shell.tag,
        [&](const J& ev) {
            if (ev["kind"] == "idle" || ev["kind"] == "start")
                prompt = ev["kind"] == "idle";
            reporter.report(ev);
        },
        recording, desktop);
    string input;
    if (remote) {
        // Readline requests a one-shot selection only after checking the draft.
        // Send printable data, never raw input, control keys or a trailing Enter.
        capture.remote_request = [&](const string& request, const string& cwd) {
            auto sep = request.find(':');
            if (!prompt || sep == string::npos || request.size() > 40)
                return;
            auto kind = request.substr(0, sep), nonce = request.substr(sep + 1);
            if (nonce.empty() || nonce.find_first_not_of("0123456789") != string::npos ||
                !keys.requested(kind))
                return;
            string line;
            if (reporter.connected() && (kind == "take-path" || recording()) && visible(cwd, false) == cwd)
                line = fetch_offer(s.socket, kind, cwd, CommandPolicy::desktop);
            static constexpr char hex[] = "0123456789abcdef";
            input += nonce + ":";
            for (unsigned char ch : line) {
                input += "\\x";
                input += hex[ch >> 4];
                input += hex[ch & 15];
            }
            input += '.';
        };
    }
    std::array<char, 32768> buf{};
    while (!stopping) {
        if (resized) {
            resized = 0;
            if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) == 0)
                ioctl(fd, TIOCSWINSZ, &size);
        }
        reporter.reconnect();
        if (remote)
            keys.forward(input, prompt);
        pollfd p[] = {{STDIN_FILENO, short(input.size() + keys.size() < 65536 ? POLLIN : 0), 0},
                      {fd, short(POLLIN | (input.empty() ? 0 : POLLOUT)), 0},
                      reporter.interest()};
        if (poll(p, 3, 200) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (p[2].revents & (POLLERR | POLLHUP | POLLIN))
            reporter.drop();
        if (!recording())
            capture.discard();
        if (p[2].revents & POLLOUT)
            reporter.send();
        if (p[0].revents & (POLLHUP | POLLERR))
            break;
        if (p[0].revents & POLLIN) {
            auto n = read(STDIN_FILENO, buf.data(), buf.size());
            if (n <= 0) {
                if (n < 0 && errno == EINTR)
                    continue;
                break;
            }
            // User input bypasses the capture parser, even during password prompts.
            if (remote)
                keys.forward(input, prompt, {buf.data(), size_t(n)});
            else
                input.append(buf.data(), n);
        }
        if (!input.empty() && !flush(fd, input))
            break;
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            auto n = read(fd, buf.data(), buf.size());
            if (n > 0) {
                auto output = capture.consume({buf.data(), size_t(n)});
                terminal.update(output, prompt, reporter);
                if (!write_all(STDOUT_FILENO, output))
                    break;
            } else if (!n || (errno != EAGAIN && errno != EINTR))
                break;
        }
        if (!p[1].revents && shell.exited())
            break;
    }
    write_all(STDOUT_FILENO, capture.finish());
    return shell.finish();
}

static string fetch_offer(const string& socket, const string& kind, const string& cwd, CommandPolicy policy) {
    J request;
    request["kind"] = kind;
    if (kind == "take-run")
        request["cwd"] = cwd;
    Fd fd = connect_local(socket);
    if (!fd || !write_all(fd.n, event_line(request)))
        return {};
    string line;
    Millis deadline = now() + 750;
    while (line.size() < 16384 && now() < deadline) {
        pollfd p{fd.n, POLLIN, 0};
        if (poll(&p, 1, std::max(1, int(deadline - now()))) <= 0)
            break;
        char b[4096];
        auto n = read(fd.n, b, sizeof b);
        if (n <= 0)
            break;
        line.append(b, n);
        if (line.find('\n') == string::npos)
            continue;
        string command = field(parse(line), "command");
        return safe_offer(command, policy) ? command : "";
    }
    return {};
}

int take_main(const string& socket, const char* run_cwd, bool path) {
    const auto policy =
        run_cwd || env("VTEPILOT_DESKTOP") == "1" ? CommandPolicy::desktop : CommandPolicy::sidebar;
    const auto line = fetch_offer(socket,
                                  path      ? "take-path"
                                  : run_cwd ? "take-run"
                                            : "take",
                                  run_cwd ? run_cwd : "", policy);
    return !line.empty() && write_all(STDOUT_FILENO, line) ? 0 : 1;
}
} // namespace vtepilot
