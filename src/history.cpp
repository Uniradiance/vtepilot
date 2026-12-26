#include "history.hpp"
#include <ctime>
#include <fcntl.h>
#include <iomanip>
#include <sstream>

namespace vtepilot {
static string diagnostic_excerpt(string_view s);

static string clock_text(const char* pattern) {
    auto t = std::time(nullptr);
    std::ostringstream os;
    os << std::put_time(std::localtime(&t), pattern);
    return os.str();
}

bool failed(const J& rec) {
    if (is_snapshot(rec))
        return false;
    if (number(rec, "exit_code", -1) != 0)
        return true;
    if (rec["pipeline"].isArray())
        for (const auto& n : rec["pipeline"])
            if (n.isInt() && n.asInt() != 0)
                return true;
    return false;
}

string brief(const J& rec) {
    if (is_snapshot(rec))
        return boolean(rec, "truncated") ? "终端截屏 · 已截断" : "终端截屏";
    string s = "退出 " + std::to_string(number(rec, "exit_code", -1));
    if (rec["pipeline"].isArray() && rec["pipeline"].size() > 1) {
        s += "  ·  管道";
        for (const auto& n : rec["pipeline"])
            if (n.isInt())
                s += " " + std::to_string(n.asInt());
    }
    int ms = number(rec, "duration_ms");
    s += "  ·  " + (ms >= 1000 ? std::to_string(ms / 1000) + "." + std::to_string(ms % 1000 / 100) + " s"
                               : std::to_string(ms) + " ms");
    if (boolean(rec, "truncated"))
        s += "  ·  已截断";
    return s;
}

void History::append(Message msg) {
    if (msg.time.empty())
        msg.time = clock_text("%H:%M");
    msg.bytes = msg.text.size() + field(msg.result, "output").size() + field(msg.result, "command").size();
    for (const auto& url : msg.sources)
        msg.bytes += url.size();
    memory += msg.bytes;
    entries.push_back(std::move(msg));
    while (entries.size() > 160 || (entries.size() > 1 && memory > 8 * 1024 * 1024)) {
        const auto& old = entries.front();
        for (const auto& b : old.doc)
            if (b.action) {
                cards.erase(b.action);
                if (b.action == picked)
                    picked = 0;
                if (b.action == selected)
                    selected = 0;
            }
        if (old.action == selected)
            selected = 0;
        memory -= old.bytes;
        entries.pop_front();
    }
}

// Only the visible question and answer text can be copied to another service.
// The result remains in the editor until the user reviews and sends it.
string History::with_recent_dialog(const string& draft) const {
    string quote;
    int count = 0;
    for (auto it = entries.rbegin(); it != entries.rend() && count < 6; ++it) {
        if ((it->type != Message::user && it->type != Message::agent) || sensitive(it->text) ||
            it->text.starts_with("〔已回传终端"))
            continue;
        string part = it->type == Message::user ? "用户" : "助手";
        for (const auto& line : split(prefix_bytes(it->text, 4096), '\n'))
            part += "\n> " + line;
        if (it->text.size() > 4096)
            part += "…〔已截断〕";
        if (part.size() + quote.size() > 16384)
            break;
        quote = part + "\n\n" + quote;
        ++count;
    }
    if (quote.empty())
        throw std::runtime_error("没有可以引用的问答");
    quote = "以下是之前的对话片段，仅供参考。\n\n" + quote;
    if (quote.size() + draft.size() > max_prompt)
        throw std::runtime_error("引用和草稿合计超过 32 KiB，请先缩短草稿");
    return quote + draft;
}

void History::ask(string text) {
    Message msg;
    msg.type = Message::user;
    msg.text = visible(text);
    append(std::move(msg));
    picked = 0;
}

// SDK history is already part of the model context. Never submit it again or
// turn code from a previous terminal into an executable suggestion.
void History::restore(Message::Type type, string text, string time, string_view shell) {
    Message msg;
    msg.type = type;
    msg.text = visible(text);
    msg.time = std::move(time);
    if (type == Message::agent)
        msg.doc = markdown(msg.text, shell, command_policy);
    append(std::move(msg));
}

void History::answer(string text, string_view shell, bool complete, vector<string> sources) {
    Message msg;
    msg.type = Message::agent;
    msg.text = visible(text);
    msg.incomplete = !complete;
    msg.doc = markdown(text, shell, command_policy);
    msg.sources = std::move(sources);
    int next = 0;
    for (auto& b : msg.doc) {
        if (!complete || !b.allowed)
            continue;
        b.action = ++seq;
        cards.emplace(b.action, Card{b.source, "", folder});
        if (!next)
            next = b.action;
    }
    append(std::move(msg));
    if (next)
        choose(next);
    else
        picked = 0;
}

void History::notice(string text, bool search_notice) {
    Message msg;
    msg.text = visible(text);
    msg.search_notice = search_notice;
    append(std::move(msg));
}

void History::choose(int id) {
    selected = id;
    picked = cards.contains(id) ? id : 0;
    picked_at = now();
}

void History::cycle(int direction) {
    vector<int> ids;
    for (const auto& m : entries) {
        if (m.action)
            ids.push_back(m.action);
        for (const auto& b : m.doc)
            if (b.action)
                ids.push_back(b.action);
    }
    if (ids.empty())
        return;
    auto it = std::find(ids.begin(), ids.end(), selected);
    int index = it == ids.end() ? (direction == 1 ? -1 : 0) : int(it - ids.begin());
    choose(ids[(index + direction + int(ids.size())) % ids.size()]);
}

string History::take() {
    if (!available() || !cards.contains(picked))
        return {};
    auto& pending = executions[terminal].pending;
    pending = picked;
    picked = 0;
    auto& c = cards.at(pending);
    c.status = "已填入 · 等待回车";
    return c.command;
}

void History::idle(const J& ev, int id) {
    if (id == terminal)
        folder = visible(field(ev, "cwd"), false);
    const int pending = execution(id).pending;
    if (pending && cards.contains(pending))
        cards.at(pending).status = "已取消";
    executions.erase(id);
}

void History::start(const J& ev, int id) {
    auto& task = executions[id];
    const int pending = task.pending;
    task =
        Execution{.active_id = number(ev, "id"), .busy = true, .discard = paused || boolean(ev, "discarded")};
    if (pending && cards.contains(pending)) {
        auto& c = cards.at(pending);
        // Bash first reports only the first line. The completed record must
        // match both lines exactly before it can be shared as a suggestion.
        const auto command = field(ev, "command");
        if (!task.discard && !boolean(ev, "normalized") &&
            (command == c.command || c.command.starts_with(command + "\n"))) {
            task.running = pending;
            c.status = "运行中";
        } else
            c.status = "已改动 · 仅本地";
    }
}

void History::interrupt(const Execution& task) {
    for (int card_id : {task.running, task.pending})
        if (cards.contains(card_id))
            cards.at(card_id).status = "已中断";
}

void History::reset(int id) {
    if (id == terminal)
        picked = 0;
    interrupt(execution(id));
    executions.erase(id);
}

void History::pause(bool enabled) {
    picked = 0;
    for (auto& [id, task] : executions) {
        interrupt(task);
        task = Execution{.busy = task.busy, .discard = task.busy};
    }
    paused = enabled;
}

static bool private_record(const J& r) {
    const auto command = field(r, "command");
    return boolean(r, "private") || boolean(r, "interactive") || command.empty() || sensitive(command) ||
           sensitive(field(r, "output"));
}

static bool private_path(const J& r) {
    return sensitive(field(r, "cwd")) || sensitive(field(r, "cwd_after"));
}

int History::record(const J& r, RecordPolicy policy, int id) {
    const auto& task = execution(id);
    if (!task.busy || task.discard || paused || boolean(r, "discarded") || task.active_id != number(r, "id"))
        return 0;
    const int running = task.running;
    executions.erase(id);
    const auto command = field(r, "command");
    bool matched = running && cards.contains(running) && !boolean(r, "normalized") &&
                   command == cards.at(running).command;
    const bool secret = policy != RecordPolicy::trusted &&
                        (private_record(r) || (policy == RecordPolicy::review && private_path(r)));
    bool can_send = policy == RecordPolicy::redact && matched && auto_send && !secret &&
                    !needs_review(command) && !folder.empty() && cards.at(running).cwd == field(r, "cwd") &&
                    !private_path(r);
    if (running && cards.contains(running))
        cards.at(running).status = !matched ? "已改动 · 仅本地" : failed(r) ? "有错误" : "已完成";
    Message msg;
    msg.type = Message::record;
    msg.terminal = id;
    msg.suggested = matched;
    msg.review_on_export = policy == RecordPolicy::trusted;
    msg.action = ++seq;
    msg.result = r;
    if (secret)
        msg.result["private"] = true;
    if (secret && policy == RecordPolicy::redact) {
        msg.result["output"] = "";
        if (sensitive(command))
            msg.result["command"] = "";
    } else {
        const auto output = field(r, "output");
        msg.lines = std::count(output.begin(), output.end(), '\n') + !output.empty();
        if (failed(r))
            msg.excerpt = diagnostic_excerpt(output);
    }
    append(std::move(msg));
    if (id == terminal)
        choose(seq);
    return can_send ? seq : 0;
}

// A snapshot is independent of the running command and any pending editor offer.
const Message* History::snapshot(string_view text, size_t budget) {
    if (paused || text.empty() || sensitive(text))
        return nullptr;
    auto output = summarize(text, budget);
    Message msg;
    msg.type = Message::record;
    msg.terminal = terminal;
    msg.action = ++seq;
    msg.lines = 1 + std::count(output.begin(), output.end(), '\n');
    msg.result["kind"] = "snapshot";
    msg.result["truncated"] = output.size() < text.size();
    msg.result["output"] = std::move(output);
    append(std::move(msg));
    return latest();
}

Message* History::find_record(int id) {
    if (id)
        for (auto& m : entries)
            if (m.action == id)
                return &m;
    return nullptr;
}

static string diagnostic_excerpt(string_view s) {
    string out;
    vector<string_view> lines;
    for (size_t p = 0; p < s.size();) {
        auto end = s.find('\n', p);
        lines.push_back(s.substr(p, end - p));
        if (end == s.npos)
            break;
        p = end + 1;
    }
    size_t start = lines.size() > 4 ? lines.size() - 4 : 0;
    for (size_t i = 0; i < start; i++) {
        string a = lower(lines[i]);
        if (a.find("error") != a.npos || a.find("fatal") != a.npos || a.find("failed") != a.npos ||
            a.find("失败") != a.npos || a.find("错误") != a.npos) {
            start = i;
            break;
        }
    }
    for (size_t i = start; i < std::min(lines.size(), start + 4); i++) {
        if (!out.empty())
            out += '\n';
        out += prefix_bytes(lines[i], 300);
    }
    return out;
}

static Line pad(string_view s, Tone t, int flags = 0) {
    Line l;
    l.add(s, t, flags);
    return l;
}

vector<Row> History::layout(int cols) const {
    vector<Row> out;
    int index = 0;
    for (const auto& m : entries)
        render(out, cols, m, index++);
    return out;
}

void History::preview(vector<Row>& out, int cols, string_view text, bool clipped) const {
    // No append(), no card IDs and no export. Even a closed fence is provisional.
    Message msg;
    msg.type = Message::agent;
    msg.time = clipped ? "预览已截断" : "正在回复";
    msg.doc = markdown(text, {});
    render(out, cols, msg);
}

void History::render(vector<Row>& out, int cols, const Message& m, int index) const {
    int content = std::max(8, cols - 4);
    auto emit = [&](const Line& l, Surface bg = Base, int id = 0) {
        Line line;
        line.add("  ").append(l);
        out.push_back({std::move(line), bg, id});
    };
    auto multiline = [&](const Line& l, Surface bg = Base, int id = 0) {
        for (const auto& line : wrap(l, content))
            emit(line, bg, id);
    };
    const bool dock = command_policy == CommandPolicy::dock;
    auto heading = [&](Line name, Surface surface) {
        const bool tools = dock && index >= 0 && !m.incomplete && !m.text.starts_with("〔已回传终端");
        if (tools)
            name.add(m.type == Message::user ? "   编辑  复制" : "   引用  复制", Muted);
        emit(aligned(name, pad(m.time, Muted), content), surface);
        if (tools) {
            out.back().tool = RowTool::message;
            out.back().message = index;
        }
    };
    out.emplace_back();
    if (m.type == Message::user) {
        heading(pad("你", Lavender, Bold), Question);
        multiline(pad(m.text, Bright), Question);
    } else if (m.type == Message::notice) {
        multiline(pad("· " + m.text, Amber), Warning);
    } else if (m.type == Message::agent) {
        heading(pad("◆  助手", Cyan, Bold), Base);
        bool prior_list = false;
        for (const auto& b : m.doc) {
            if (b.kind != Block::list || !prior_list)
                out.emplace_back();
            prior_list = b.kind == Block::list;
            if (b.kind == Block::code) {
                int id = b.action;
                bool selected_card = id && id == selected;
                auto surface = selected_card ? Selected : Tile;
                string name = b.language.empty() ? "text" : b.language;
                Line header;
                header.add(selected_card ? "▸ " : "  ", Cyan).add(crop(name, 14), Cyan, Bold);
                string action = "只读";
                if (id) {
                    const auto& card = cards.at(id);
                    action = available() && id == picked ? "可取回"
                             : card.status.empty()       ? "选择"
                                                         : card.status;
                    if (card.cwd != folder)
                        header.add(" · 目录变化", Amber);
                }
                if (dock && id && !paused && !awaiting_command() && !busy())
                    action += "  仅填入";
                emit(aligned(header, pad(action, id ? Cyan : Muted), content), surface, id);
                if (dock && id && action.ends_with("仅填入"))
                    out.back().tool = RowTool::fill;
                for (const auto& l : split(b.source, '\n'))
                    multiline(id || name == "bash" || name == "sh" || name == "zsh" ? highlight(l)
                                                                                    : pad(l, Normal),
                              surface, id);
                if (id && command_policy != CommandPolicy::dock) {
                    Line info;
                    if (id == picked && available())
                        info.add("Ctrl+X Ctrl+A", Cyan, Bold).add("  在空提示符取回", Muted);
                    else
                        info.add("点击或按 Tab 选择", Muted);
                    emit(info, surface, id);
                }
                if (id && needs_review(b.source))
                    emit(pad("!  请核对影响范围 · 仅手动分享", Amber), surface, id);
            } else if (b.kind == Block::table) {
                for (const auto& line : table_lines(b.cells, content))
                    emit(line, Tile);
            } else if (b.kind == Block::divider)
                emit(pad(repeat("─", content), Rule));
            else if (b.kind == Block::quote) {
                for (auto& l : wrap(b.text, content - 2))
                    emit(Line{}.add("│ ", Lavender).append(l));
            } else
                multiline(b.text);
        }
        for (const auto& url : m.sources)
            multiline(pad("检索来源 · " + url, Muted));
    } else {
        const auto& r = m.result;
        int id = m.action;
        auto surface = id == selected ? Selected : Tile;
        bool bad = failed(r), secret = boolean(r, "private");
        if (!is_snapshot(r)) {
            string command = field(r, "command");
            if (command.empty())
                command = "已隐藏命令";
            Line a;
            a.add(bad ? "✗ " : "✓ ", bad ? Red : Green, Bold).add(visible(command, false), Muted);
            multiline(a, surface, id);
        }
        emit(pad(brief(r), bad ? Red : Muted), surface, id);
        if (bad && !m.excerpt.empty()) {
            auto excerpt = wrap(pad(m.excerpt, Normal), content);
            for (size_t i = 0; i < std::min<size_t>(5, excerpt.size()); i++)
                emit(excerpt[i], surface, id);
        }
        bool shown = false;
        if (!bad && !secret && m.lines && m.lines <= 2 && !boolean(r, "truncated") &&
            r["output"].asString().size() <= size_t(content) * 8) {
            auto lines = split(field(r, "output"), '\n');
            shown = std::all_of(lines.begin(), lines.end(),
                                [&](const string& line) { return width(line) <= content; });
            if (shown)
                for (const auto& line : lines)
                    emit(pad(line, Normal), surface, id);
        }
        string label = secret    ? "隐私 / 交互 · 未保留输出"
                       : shown   ? "查看详情"
                       : m.lines ? "展开 " + std::to_string(m.lines) + " 行"
                                 : "无输出 · 查看详情";
        const bool review = dock && !secret && !paused && !m.posted;
        emit(aligned(pad("› " + label, Muted),
                     pad(m.posted ? "已提交"
                         : review ? "预览回传"
                                  : "仅本地",
                         m.posted || review ? Cyan : Muted),
                     content),
             surface, id);
        if (review)
            out.back().tool = RowTool::review;
    }
}

string History::export_notes() const {
    auto path = fs::path(env("XDG_STATE_HOME", env("HOME") + "/.local/state")) / "vtepilot";
    fs::create_directories(path);
    path /= "notes-" + clock_text("%Y%m%d-%H%M%S") + "-" + random_id().substr(0, 6) + ".md";
    Fd f(open(path.c_str(), O_WRONLY | O_CLOEXEC | O_EXCL | O_NOFOLLOW | O_CREAT, 0600));
    if (!f)
        sys_error("导出");
    auto put = [&](const string& s) {
        if (!write_all(f.n, s))
            sys_error("导出");
    };
    auto literal = [&](const string& s) {
        size_t n = 0, largest = 2;
        for (auto c : s) {
            n = c == '~' ? n + 1 : 0;
            largest = std::max(n, largest);
        }
        string fence(largest + 1, '~');
        put(fence + "text\n" + visible(s) + "\n" + fence + "\n\n");
    };
    put("# vtepilot · " + clock_text("%Y-%m-%d") + "\n\n");
    for (const auto& m : entries) {
        if (m.type == Message::record) {
            put("## 终端 · " + m.time + " · " + brief(m.result) + "\n\n");
            if (boolean(m.result, "private") ||
                (m.review_on_export && (private_record(m.result) || private_path(m.result))))
                put("已省略私密记录。\n\n");
            else {
                if (!is_snapshot(m.result))
                    literal(field(m.result, "cwd") + " $ " + field(m.result, "command"));
                literal(field(m.result, "output"));
            }
        } else if (m.search_notice) {
            put("> " + m.text + "\n\n");
        } else if (m.type != Message::notice) {
            put(string("## ") + (m.type == Message::user ? "你" : "助手") + " · " + m.time + "\n\n" + m.text +
                "\n\n");
            for (const auto& url : m.sources)
                literal("检索来源 · " + url);
        }
    }
    return path;
}
} // namespace vtepilot
