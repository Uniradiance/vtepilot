#pragma once
#include "capture.hpp"
#include "terminal.hpp"
#include <map>

namespace vtepilot {
enum class RecordPolicy { redact, review, trusted };

struct Message {
    enum Type { user, agent, record, notice } type = notice;

    string text;
    vector<Block> doc;
    vector<string> sources;
    J result;
    int action = 0;
    int terminal = 0;
    string time;
    size_t bytes = 0;
    bool posted = false, suggested = false, review_on_export = false;
    bool search_notice = false, incomplete = false;
    string excerpt;
    size_t lines = 0;
};

struct Card {
    string command, status, cwd;
};

class History {
    CommandPolicy command_policy;
    size_t memory = 0;
    int seq = 0;
    int picked = 0;
    Millis picked_at = 0;
    std::map<int, Card> cards;
    std::deque<Message> entries;
    void append(Message msg);
    void render(vector<Row>& out, int cols, const Message& msg, int index = -1) const;
    string folder;

    // Each PTY numbers its own commands, even when they appear in one transcript.
    struct Execution {
        int pending = 0, running = 0, active_id = 0;
        bool busy = false, discard = false;
    };

    int terminal = 1;
    std::map<int, Execution> executions;
    void interrupt(const Execution& task);

    const Execution& execution(int id) const {
        static const Execution empty;
        const auto it = executions.find(id);
        return it == executions.end() ? empty : it->second;
    }

public:
    explicit History(CommandPolicy policy = CommandPolicy::sidebar) : command_policy(policy) {}

    int selected = 0;
    bool auto_send = true, paused = false;

    string current() const { return folder; }

    void select_terminal(int id, const string& cwd) {
        terminal = id;
        folder = cwd;
    }

    bool busy(int id) const { return execution(id).busy; }

    bool busy() const { return busy(terminal); }

    bool awaiting_command(int id) const { return execution(id).pending != 0; }

    bool awaiting_command() const { return awaiting_command(terminal); }

    void ask(string text);
    void answer(string text, string_view shell, bool complete, vector<string> sources = {});
    void restore(Message::Type type, string text, string time, string_view shell);
    void notice(string text, bool search_notice = false);
    void choose(int id);
    void cycle(int direction);
    string take();
    void idle(const J&, int id = 1);
    void start(const J&, int id = 1);
    void reset(int id = 1);
    void pause(bool enabled);
    int record(const J&, RecordPolicy policy = RecordPolicy::redact, int id = 1);
    const Message* snapshot(string_view text, size_t budget);
    Message* find_record(int id);

    const Message* latest() const { return entries.empty() ? nullptr : &entries.back(); }

    const std::deque<Message>& messages() const { return entries; }

    bool is_card(int id) const { return cards.contains(id); }

    const Card* card(int id) const {
        auto it = cards.find(id);
        return it == cards.end() ? nullptr : &it->second;
    }

    bool available() const {
        return !paused && !busy() && !awaiting_command() && picked && now() - picked_at < 300000;
    }

    vector<Row> layout(int cols) const;
    void preview(vector<Row>& out, int cols, string_view text, bool clipped) const;
    string with_recent_dialog(const string& draft) const;
    string export_notes() const;
};

string brief(const J& rec);
bool failed(const J& rec);
} // namespace vtepilot
