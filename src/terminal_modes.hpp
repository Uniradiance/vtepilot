#pragma once

#include "base.hpp"

namespace vtepilot {
enum class TouchTarget : uint8_t { history, arrows, app_arrows, mouse, sgr_mouse };

// Covers Codex's 100,000 byte OSC 52 limit, including base64 padding.
inline constexpr size_t max_clipboard_bytes = 100000;
inline constexpr size_t max_clipboard_base64 = 4 * ((max_clipboard_bytes + 2) / 3);

// Observe the PTY output delivered to VTE, independent of command recording.
// Skip control strings except for bounded OSC 52 writes from a mouse-aware TUI.
class TerminalModes {
    using Copy = std::function<void(string_view, Millis)>;
    enum class State { text, escape, csi, modes, soft, osc, clipboard, control };
    State state = State::text;
    unsigned char previous = 0;
    string osc;
    Millis osc_started = 0;

    enum Flag {
        application = 1,
        alternate = 2,
        alt_scroll = 4,
        sgr = 8,
        x10 = 16,
        button = 32,
        highlight = 64,
        motion = 128,
        all_motion = 256
    };

    unsigned active = alt_scroll, saved = 0;
    unsigned pending = 0, param = 0;

    static unsigned flag(unsigned mode) {
        switch (mode) {
        case 1:
            return application;
        case 9:
            return x10;
        case 47:
        case 1047:
        case 1049:
            return alternate;
        case 1000:
            return button;
        case 1001:
            return highlight;
        case 1002:
            return motion;
        case 1003:
            return all_motion;
        case 1006:
            return sgr;
        case 1007:
            return alt_scroll;
        default:
            return 0;
        }
    }

    void finish_clipboard(const Copy& copy, bool st) const {
        // ST spans two bytes. The first is already in the buffer.
        string_view data(osc);
        if (st)
            data.remove_suffix(1);
        if (data.starts_with("52;c;"))
            data.remove_prefix(5);
        else if (data.starts_with("52;;"))
            data.remove_prefix(4);
        else
            return;
        // Only base64 writes to CLIPBOARD, never queries or PRIMARY.
        constexpr string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
        if (!data.empty() && data.size() <= max_clipboard_base64 && data.size() % 4 == 0 &&
            data.find_first_not_of(alphabet) == data.npos)
            copy(data, osc_started);
    }

    void parameter(unsigned char c) {
        if (c >= '0' && c <= '9') {
            param = std::min(65535u, param * 10 + c - '0');
            return;
        }
        pending |= flag(param);
        param = 0;
        if (c == ';')
            return;
        if (c == 'h')
            active |= pending;
        else if (c == 'l')
            active &= ~pending;
        else if (c == 's')
            saved = (saved & ~pending) | (active & pending);
        else if (c == 'r') {
            active = (active & ~pending) | (saved & pending);
            saved &= ~pending;
        }
        state = State::text;
    }

public:
    void reset() { *this = {}; }

    bool drag() const { return active & (motion | all_motion); }

    bool release() const { return (active & (button | highlight)) || drag(); }

    TouchTarget target() const {
        if ((active & x10) || release())
            return active & sgr ? TouchTarget::sgr_mouse : TouchTarget::mouse;
        if ((active & alternate) && (active & alt_scroll))
            return active & application ? TouchTarget::app_arrows : TouchTarget::arrows;
        return TouchTarget::history;
    }

    void feed(string_view output, const Copy& copy = {}) {
        for (unsigned char c : output) {
            const auto prev = previous;
            previous = c == 27 || c == 0xc2 ? c : 0;
            // In UTF-8 a lone continuation byte must never start a C1 control.
            const bool c1 = prev == 0xc2 && c >= 0x80 && c <= 0x9f;
            if (state == State::text && c != 27 && !c1)
                continue;
            if (c == 0x18 || c == 0x1a) {
                osc.clear();
                state = State::text;
            } else if (state == State::osc || state == State::clipboard || state == State::control) {
                const bool st = (c == '\\' && prev == 27) || (c1 && c == 0x9c);
                if (st || (state != State::control && c == 7)) {
                    if (state == State::clipboard && copy)
                        finish_clipboard(copy, st);
                    osc.clear();
                    state = State::text;
                } else if (state == State::clipboard) {
                    // Allow the "52;c;" header and the first byte of ST.
                    if (osc.size() >= max_clipboard_base64 + 6 ||
                        (osc.size() < 3 && c != "52;"[osc.size()])) {
                        osc.clear();
                        state = State::osc;
                    } else
                        osc += c;
                }
            } else if (c == 27) {
                state = State::escape;
            } else if (c < 32 || c == 127) {
                continue;
            } else if (state == State::escape || c1) {
                if (c1)
                    c -= 0x40;
                state = State::text;
                if (c == '[')
                    state = State::csi;
                else if (c == ']') {
                    state = copy && drag() ? State::clipboard : State::osc;
                    if (state == State::clipboard)
                        osc_started = now();
                } else if (c == 'P' || c == 'X' || c == '^' || c == '_')
                    state = State::control;
                else if (c == 'c')
                    reset();
            } else if (state == State::csi && c == '?') {
                pending = param = 0;
                state = State::modes;
            } else if (state == State::modes) {
                parameter(c);
            } else if (state == State::csi && c == '!') {
                state = State::soft;
            } else if (state == State::soft && c == 'p') {
                // VTE's DECSTR resets private modes but keeps the current screen.
                active = (active & alternate) | alt_scroll;
                saved = 0;
                state = State::text;
            } else {
                state = State::text;
            }
        }
    }
};
} // namespace vtepilot
