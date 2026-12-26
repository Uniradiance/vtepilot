#pragma once
#include "base.hpp"

namespace vtepilot {
struct Log {
    void add(string_view bytes);
    string finish();
    bool interactive = false, truncated = false;

private:
    enum class Mode { plain, escape, csi, control, terminator, charset };
    Mode mode = Mode::plain;
    string head, tail, line, csi;

    struct Diagnostic {
        size_t offset;
        string text;
    };

    vector<Diagnostic> diagnostics;
    size_t total = 0, diagnostics_size = 0;
    bool carriage = false;
    void push(string_view chunk);
    void newline();
};

// Only our private shell status frames are removed. Other PTY bytes pass
// through unchanged, including colors, screen switching, and Kitty protocols.
class Capture {
    string marker, pending;
    std::function<void(const J&)> notify;
    std::function<bool()> enabled;
    bool defer_review;
    J active;
    Millis started = 0;
    Log log;
    int index = 0;
    bool before_prompt = false;
    void status(char kind, const vector<string>& fields);

public:
    // Only installed on an SSH relay. No shell output can directly supply a command.
    std::function<void(const string&, const string&)> remote_request;
    Capture(string token, std::function<void(const J&)> fn, std::function<bool()> enabled = {},
            bool defer_review = false);
    void discard();
    string consume(string_view bytes);
    string finish();
};

string summarize(string_view output, size_t bytes);
string record_prompt(const J& record, size_t budget, bool include_private = false);

inline bool is_snapshot(const J& record) {
    return field(record, "kind") == "snapshot";
}
} // namespace vtepilot
