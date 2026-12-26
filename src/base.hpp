#pragma once

#include <json/json.h>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

namespace vtepilot {
using std::string;
using std::string_view;
using std::vector;
using J = Json::Value;
namespace fs = std::filesystem;
using Millis = std::int64_t;

inline Millis now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct Fd {
    int n = -1;
    Fd() = default;

    explicit Fd(int f) : n(f) {}

    ~Fd() { reset(); }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    Fd(Fd&& f) noexcept : n(f.release()) {}

    Fd& operator=(Fd&& f) noexcept {
        reset(f.release());
        return *this;
    }

    int release() {
        int r = n;
        n = -1;
        return r;
    }

    void reset(int f = -1) {
        if (n >= 0)
            ::close(n);
        n = f;
    }

    explicit operator bool() const { return n >= 0; }
};

[[noreturn]] void sys_error(const string& what);
void nonblock(int fd);
bool flush(int fd, string& data);
bool write_all(int fd, string_view bytes);
string random_id();
string env(const char* key, const string& fallback = "");
string read_file(const fs::path& path, size_t limit);
string trim(string_view s);
string json(const J& obj);
J parse(string_view s);
string field(const J& obj, const char* name, const string& fallback = "");
int number(const J& obj, const char* name, int fallback = 0);
bool boolean(const J& obj, const char* name, bool fallback = false);
string lower(string_view s);
vector<string> split(string_view s, char delim);
string shell_quote(string_view word);
void exec_command(vector<string> argv);

inline string event_line(const J& obj) {
    return json(obj) + "\n";
}

// Private JSON files under the user's vtepilot configuration directory.
struct SettingsFile {
    fs::path path;
    string label;

    SettingsFile(const char* filename, const char* description);
    J read() const;
    void write(const J& original, const J& next) const;
};

struct Rune {
    int value;
    int columns;
    size_t len;
};

Rune rune(string_view text, size_t pos);
bool hidden(int cp);
string visible(string_view text, bool multiline = true);
int width(string_view text);
string crop(string_view text, int columns);
size_t start_byte(string_view text, size_t pos);
size_t prev_byte(string_view text, size_t pos);
string prefix_bytes(string_view text, size_t max);
string suffix_bytes(string_view text, size_t max);

// The desktop can offer an entire two-line block, including inside a list.
enum class CommandPolicy { sidebar, dock, desktop };

bool safe_offer(string_view cmd, CommandPolicy policy = CommandPolicy::sidebar);
bool sensitive(string_view text);
bool needs_review(string_view cmd);

constexpr size_t max_output = 512 * 1024;
constexpr size_t max_packet = 4 * 1024 * 1024;
constexpr size_t max_prompt = 32768;

enum class SearchMode { off, manual, automatic, check };

// With a 10% retained tail in coach.yml, this is the smallest message
// budget that leaves more than that tail after the 4096-token headroom.
constexpr int min_dsh_context = 4552;

struct Settings {
    string bin, data, shell, socket, config;
    string ssh, control;
    bool auto_send = true, plugin = false, interactive = false, start_in_terminal = false;
    SearchMode search = SearchMode::off;
    string provider = "local", model = "local", cwd = "/tmp";
    string endpoint, image, engine, source;
    string session_dir, service_id, service_name, auth, model_key;
    bool host_relay = false, probe = false, persist_sessions = true;

    bool isolated() const { return model_port || host_relay; }

    int context = 16384, max_tokens = 0, budget = 10000, model_port = 0;
    vector<string> command;
};

extern volatile sig_atomic_t stopping;
extern volatile sig_atomic_t resized;
void signals();
void reset_signals();
Fd connect_local(const string& path);
int shell_main(const Settings&);
int panel_main(const Settings&);
int take_main(const string& socket, const char* run_cwd = nullptr, bool path = false);
int check_backend(const Settings&, const string&);
} // namespace vtepilot
