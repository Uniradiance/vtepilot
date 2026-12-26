#pragma once
#include "touch_mode.hpp"
#include <glib.h>

namespace vtepilot::ui {
// A TUI that handles the drag itself may ask the terminal to copy via OSC 52.
// Accept one write following a selection or copy gesture in this same mouse mode.
class TerminalClipboard {
    TouchMode owner;
    Millis requested = 0;

public:
    void reset() { *this = {}; }

    void select(TouchMode mode) {
        owner = mode;
        requested = now();
    }

    bool request(TouchMode current) {
        if (!owner.drag || current != owner)
            return false;
        requested = now();
        return true;
    }

    string receive(TouchMode current, const string& encoded, Millis sent) {
        const auto time = now();
        if (!requested || sent < requested || sent > time || time - requested > 2000 || !owner.drag ||
            current != owner || encoded.empty() || encoded.size() > max_clipboard_base64 ||
            encoded.size() % 4)
            return {};

        // GLib skips malformed base64. Require an exact round trip before
        // accepting text, and reject embedded NULs and terminal controls.
        gsize size = 0;
        g_autofree guchar* bytes = g_base64_decode(encoded.c_str(), &size);
        const char* text = reinterpret_cast<const char*>(bytes);
        if (!size || size > max_clipboard_bytes || !g_utf8_validate(text, size, nullptr))
            return {};
        g_autofree char* canonical = g_base64_encode(bytes, size);
        if (encoded != canonical)
            return {};
        for (auto* p = text; p < text + size; p = g_utf8_next_char(p)) {
            auto ch = g_utf8_get_char(p);
            if (g_unichar_iscntrl(ch) && ch != '\n' && ch != '\r' && ch != '\t')
                return {};
        }
        requested = 0;
        return string(text, size);
    }
};
} // namespace vtepilot::ui
