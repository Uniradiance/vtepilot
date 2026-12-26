#pragma once
#include "base.hpp"
#include <memory>
#include <poll.h>
#include <utility>

namespace vtepilot {
inline constexpr string_view session_prefix = "vtepilot-";

inline string new_session_id() {
    return string(session_prefix) + random_id();
}

inline bool valid_session_id(string_view id) {
    return id.starts_with(session_prefix) && id.size() == session_prefix.size() + 32 &&
           id.find_first_not_of("0123456789abcdef", session_prefix.size()) == string_view::npos;
}

enum class Status { connecting, ready, busy, failed };

struct Reply {
    string text, error;
    vector<string> sources = {};
    bool search_notice = false;
};

// An uncommitted view only. Never use a delta to populate Reply or a command card.
struct LiveReply {
    string text;
    size_t thinking_chars = 0;
    uint64_t revision = 0;
    bool clipped = false;
    bool searching = false;
    bool compacting = false;
};

struct ModelInfo {
    string id = "local";
    int context = 16384;
    bool tools = true;
    vector<string> efforts = {};
    string default_effort = {};

    int limit_ceiling() const { return std::max(0, context - min_dsh_context); }

    bool supports(const string& level) const {
        return level.empty() ? default_effort.empty()
                             : std::find(efforts.begin(), efforts.end(), level) != efforts.end();
    }
};

struct ModelChoice {
    string model = "local", effort = {};
    int max_tokens = 0;

    bool operator==(const ModelChoice&) const = default;
};

class Backend {
public:
    virtual ~Backend() = default;
    // Only explicit user questions opt in. Terminal records always use the default.
    virtual void submit(const string& prompt, SearchMode mode = SearchMode::off) = 0;
    virtual void pump() = 0;

    virtual void watch(vector<pollfd>&) const {}

    virtual bool select_model(const ModelChoice&) { return false; }

    virtual bool compact() { return false; }

    virtual bool cancel_reply() { return false; }

    bool select_effort(const string& level) { return select_model({choice.model, level, choice.max_tokens}); }

    const ModelInfo* find_model(const string& id) const {
        for (const auto& m : models)
            if (m.id == id)
                return &m;
        return nullptr;
    }

    const ModelInfo& current_model() const {
        const auto* m = find_model(choice.model);
        return m ? *m : models.front();
    }

    ModelChoice defaults() const { return {models.front().id, models.front().default_effort, default_limit}; }

    // Reading and reopening use separate channels from the active model turn.
    virtual bool request_history(const string&, int) { return false; }

    virtual bool resume_session(const string&) { return false; }

    virtual bool rename_session(const string&) { return false; }

    std::optional<J> receive_history() { return std::exchange(history_page, {}); }

    std::optional<string> receive_resume() { return std::exchange(resume_error, {}); }

    std::optional<string> receive_title() { return std::exchange(saved_title, {}); }

    std::optional<string> receive_compaction() { return std::exchange(compaction_result, {}); }

    // A backend process can host several independent SDK conversations.
    // The interfaces only switch between turns, never with a response in flight.
    string session = new_session_id();
    vector<ModelInfo> models{1};
    ModelChoice choice;
    std::optional<ModelChoice> changing;
    int default_limit = 0;
    bool can_limit = false, can_compact = false, compacting = false;
    bool cancelling = false, can_search = false, can_history = false, can_rename = false;

    Status status() const { return state; }

    const string& failure() const { return problem; }

    const LiveReply& live() const { return preview; }

    std::optional<Reply> receive() {
        auto v = std::move(answer);
        answer.reset();
        return v;
    }

protected:
    Status state = Status::connecting;
    string problem;
    LiveReply preview;
    std::optional<Reply> answer;
    std::optional<J> history_page;
    std::optional<string> resume_error, saved_title, compaction_result;
};

std::unique_ptr<Backend> make_backend(const Settings&);
} // namespace vtepilot
