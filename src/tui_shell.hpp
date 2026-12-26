#pragma once
#include "capture.hpp"
#include "shell.hpp"
#include "terminal.hpp"
#include <cerrno>
#include <poll.h>
#include <utf8proc.h>
#include <vterm.h>

namespace vtepilot {
enum class Placement { bottom, right, full, hidden };

struct DockLayout {
    int chat_cols, chat_rows;
    int cols = 0, rows = 0;

    bool right() const { return cols && chat_cols && chat_rows == rows; }

    bool contains(int x, int y) const { return x >= chat_cols || y >= chat_rows; }

    static DockLayout fit(int w, int h, Placement position, bool focused) {
        if (position == Placement::hidden)
            return {w, h};
        if (position == Placement::right && w >= 80)
            return {w / 2, h, w - w / 2, h};
        if (position == Placement::full || (h < 14 && focused))
            return {0, 0, w, h};
        if (h < 14)
            return {w, h};
        int height = std::clamp(h / 3, 4, 12);
        return {w, h - height, w, height};
    }
};

// Only decoded cells reach the outer terminal. A child can use cursor motion,
// erase the screen or enter an alternate screen without overwriting the chat.
class TuiShell {
    std::unique_ptr<VTerm, decltype(&vterm_free)> vt;
    VTermScreen* cells;
    ShellPty pty;
    Capture capture;
    string pending;
    int cols, rows;
    bool cursor_visible = true;

    static winsize size(int w, int h) {
        return {static_cast<unsigned short>(h), static_cast<unsigned short>(w), 0, 0};
    }

    static void prepare_child() {
        unsetenv("VTEPILOT_DESKTOP");
        unsetenv("COLORTERM");
        setenv("TERM", "xterm-256color", 1);
    }

    static void output(const char* bytes, size_t count, void* user) {
        auto& input = static_cast<TuiShell*>(user)->pending;
        if (input.size() + count <= 131072)
            input.append(bytes, count);
    }

    static int property(VTermProp prop, VTermValue* value, void* user) {
        if (prop == VTERM_PROP_CURSORVISIBLE)
            static_cast<TuiShell*>(user)->cursor_visible = value->boolean;
        return 1;
    }

    Line line(int row) const {
        Line result;
        int spaces = 0;
        for (int col = 0; col < cols; ++col) {
            VTermScreenCell cell{};
            if (!vterm_screen_get_cell(cells, {row, col}, &cell) || !cell.chars[0]) {
                ++spaces;
                continue;
            }
            if (cell.chars[0] == UINT32_MAX)
                continue;
#if VTERM_VERSION_MAJOR > 0 || VTERM_VERSION_MINOR >= 3
            if (cell.attrs.conceal) {
                spaces += cell.width;
                continue;
            }
#endif
            if (spaces) {
                result.add(string(spaces, ' '));
                spaces = 0;
            }
            const auto& a = cell.attrs;
            const int flags = (a.bold ? Bold : 0) | (a.italic ? Italic : 0) | (a.underline ? Underline : 0) |
                              (a.reverse ? Reverse : 0);
            static constexpr Tone palette[] = {Muted, Red, Green, Amber, Blue, Lavender, Cyan, Bright};
            const Tone tone = VTERM_COLOR_IS_INDEXED(&cell.fg) && cell.fg.indexed.idx < 16
                                  ? palette[cell.fg.indexed.idx % 8]
                                  : Normal;
            for (auto c : cell.chars) {
                if (!c)
                    break;
                utf8proc_uint8_t bytes[4];
                auto n = utf8proc_encode_char(c, bytes);
                result.add(string_view(reinterpret_cast<char*>(bytes), n), tone, flags);
            }
        }
        return result;
    }

public:
    TuiShell(const Settings& s, const termios* initial, int w, int h, std::function<void(const J&)> notify,
             std::function<bool()> recording)
        : vt(vterm_new(h, w), vterm_free), cells(vterm_obtain_screen(vt.get())),
          pty(s, initial, size(w, h), prepare_child),
          capture(pty.tag, std::move(notify), std::move(recording)), cols(w), rows(h) {
        vterm_set_utf8(vt.get(), 1);
        vterm_output_set_callback(vt.get(), output, this);
        static const auto callbacks = [] {
            VTermScreenCallbacks cb{};
            cb.settermprop = property;
            return cb;
        }();
        vterm_screen_set_callbacks(cells, &callbacks, this);
        vterm_screen_enable_altscreen(cells, 1);
#if VTERM_VERSION_MAJOR > 0 || VTERM_VERSION_MINOR >= 3
        vterm_screen_enable_reflow(cells, true);
#endif
        vterm_screen_reset(cells, 1);
    }

    void resize(int w, int h) {
        if (cols == w && rows == h)
            return;
        auto dimensions = size(w, h);
        if (ioctl(pty.fd(), TIOCSWINSZ, &dimensions) < 0)
            sys_error("调整终端大小");
        cols = w;
        rows = h;
        vterm_set_size(vt.get(), h, w);
    }

    void watch(vector<pollfd>& fds) const {
        fds.push_back({pty.fd(), short(POLLIN | (pending.empty() ? 0 : POLLOUT)), 0});
    }

    bool pump(bool& dirty) {
        if (!flush(pty.fd(), pending))
            return false;
        for (int i = 0; i < 4; ++i) {
            char buf[16384];
            auto n = read(pty.fd(), buf, sizeof buf);
            if (n < 0 && errno == EAGAIN)
                return !pty.exited();
            if (n < 0 && errno == EINTR)
                break;
            if (n <= 0)
                return false;
            auto data = capture.consume({buf, size_t(n)});
            vterm_input_write(vt.get(), data.data(), data.size());
            vterm_screen_flush_damage(cells);
            dirty = true;
        }
        return true;
    }

    void discard() { capture.discard(); }

    // Ask the shell's line editor to fetch the selection. Never write model
    // text (or an accept-line key) directly into a running PTY.
    void request_offer() { pending += "\x18\x01"; }

    bool input(const Key& k) {
        if (pending.size() > 65536)
            return false;
        if (k.pasted) {
            auto before = pending.size();
            vterm_keyboard_start_paste(vt.get());
            if (pending.size() == before && k.text.find('\n') != string::npos)
                return false;
            pending += k.text;
            vterm_keyboard_end_paste(vt.get());
        } else if (k.name == "text")
            pending += k.text;
        else if (k.name == "up" || k.name == "down" || k.name == "left" || k.name == "right") {
            auto key = k.name == "up"     ? VTERM_KEY_UP
                       : k.name == "down" ? VTERM_KEY_DOWN
                       : k.name == "left" ? VTERM_KEY_LEFT
                                          : VTERM_KEY_RIGHT;
            vterm_keyboard_key(vt.get(), key, VTERM_MOD_NONE);
        } else if (k.raw.starts_with("\x1b[[") && k.name.starts_with("f"))
            vterm_keyboard_key(vt.get(), static_cast<VTermKey>(VTERM_KEY_FUNCTION(k.name[1] - '0')),
                               VTERM_MOD_NONE);
        else
            pending += k.raw;
        return true;
    }

    void render(vector<Row>& out, bool side, bool focused, int& x, int& y) const {
        if (focused) {
            VTermPos pos{};
            vterm_state_get_cursorpos(vterm_obtain_state(vt.get()), &pos);
            x = cursor_visible ? pos.col + 2 : -1;
            y = cursor_visible ? pos.row + int(out.size()) : -1;
        }
        for (int i = 0; i < rows; ++i) {
            Line l;
            l.add(side ? "│ " : "  ", Rule).append(line(i));
            out.push_back({std::move(l), Base});
        }
    }
};
} // namespace vtepilot
