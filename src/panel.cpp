#include "service_picker.hpp"
#include "chat_menu.hpp"
#include "tui_shell.hpp"

#include <cerrno>
#include <climits>
#include <poll.h>

namespace vtepilot {
namespace {
enum class Page { chat, help, log, preview };

Line text(string_view t, Tone c = Normal, int flags = 0) {
    Line l;
    l.add(t, c, flags);
    return l;
}

Row row(const Line& l, Surface bg = Base, int action = 0) {
    Row r;
    r.line.add("  ").append(l);
    r.bg = bg;
    r.action = action;
    return r;
}

void flow(vector<Row>& rows, const Line& l, int cols, Surface bg = Base) {
    for (auto& wrapped : wrap(l, cols))
        rows.push_back(row(wrapped, bg));
}

void guide(vector<Row>& rows, int cols, bool embedded) {
    auto item = [&](string_view key, string_view description) {
        Line line;
        line.add(key, Cyan, Bold).add("  ").add(description);
        flow(rows, line, cols);
    };
    auto heading = [&](string_view title) {
        rows.emplace_back();
        rows.push_back(row(text(title, Lavender, Bold)));
    };
    heading("提问与终端");
    item("Enter", "发送问题，Ctrl+J 换行，↑ ↓ 找回之前的问题");
    if (embedded) {
        item("Enter（空草稿）", "将选中的建议填入空命令行，核对后在终端再按回车执行");
        item("Ctrl+T", "切换对话和终端。保留两边的输入，也可点击切换");
        item("F8", "切换终端布局，下方、右侧（至少 80 列）、全屏、收起");
    } else
        item("Ctrl+X Ctrl+A", "在配对 Shell 的空提示符取回建议，核对后按回车执行");
    item("Ctrl+C", "在终端取消输入或中断命令，在对话中清空草稿");
    item("Tab / Shift+Tab", "选择下一条或上一条命令、记录");
    item("PgUp / PgDn", "浏览对话或日志，Ctrl+L 回到底部");
    item("F6", "切换联网搜索。开启后，模型可按需搜索，可能产生费用");
    heading("执行记录");
    item("Enter / 单击", "展开所选记录。Esc 返回时间线");
    item("Ctrl+F", "搜索记录，Enter 跳到下一处");
    item("F4 / Ctrl+R", "预览并确认发送选中的记录");
    item("Tab", "在预览中切换排版视图与待发送原文");
    item("F3", "切换自动回传。只作用于原样执行且无需复核的已取回建议");
    item("F2", "暂停 / 恢复本地归档。处理隐私内容之前请先暂停");
    item("Ctrl+S", "将当前时间线导出为 Markdown，文件仅当前用户可读");
    heading("会话");
    item("F7", "切换或管理模型服务。数字直接切换，Tab 可将最近问答引用到草稿");
    item("Ctrl+B / Ctrl+K", "会话列表与搜索，Enter 打开。Ctrl+N 新建会话");
    item("Ctrl+P", "对话操作 · 切换模型、思考强度、限制输出、压缩上下文或管理会话");
    item("Ctrl+Y", "编辑之前的问题或引用回复。Ctrl+O 将 UTF-8 文件加入草稿");
    item("F9", "选择当前会话的模型");
    item("F5", embedded ? "停止回复或压缩，空闲时重连。Esc 也可停止生成" : "重启后端");
    item("Ctrl+Q", embedded ? "退出助手并关闭内置终端" : "退出面板");
    item("F1 / Esc", "退出帮助");
}

class Panel {
    const bool embedded;
    Screen screen;
    ui::Session session;
    Settings& s = session.settings;
    std::unique_ptr<Backend>& backend = session.backend;
    ui::LocalTerminal& terminal = session.terminal();

    History& history() { return session.history(); }

    const History& history() const { return session.history(); }

    std::optional<TuiShell> shell;
    Placement placement = Placement::bottom;
    DockLayout layout{};
    bool focused = false, filling = false;
    Status previous = Status::connecting;
    Decoder decoder;
    Editor editor, query;
    std::optional<ServicePicker> picker;
    ChatMenu menu{session, editor, screen};
    size_t history_pos = 0;
    string toast, preview;
    Millis until = 0;
    Millis since = now();
    Page page = Page::chat;
    vector<Row> body, frame;
    size_t history_rows = 0;
    uint64_t preview_revision = 0;

    // Keep one copy of the log and offsets into it. Only paint the rows in
    // view, even when a build produces hundreds of thousands of short lines.
    struct LogLine {
        size_t start, length;
        int number;
        Tone tone;
    };

    vector<LogLine> log_lines;
    string log_text;
    int gutter = 0;
    bool raw_preview = false;
    bool rebuild = true, follow = true, searching = false, jump = false;
    bool dirty = true, offer_visible = false;
    int scroll = 0, height = 1, saved_scroll = 0, detail = 0, found = -1;
    bool saved_follow = true;
    string last_query;

    int content() const { return std::max(8, layout.chat_cols - 4); }

    void say(string note, Millis duration = 3800) {
        toast = visible(note, false);
        until = now() + duration;
        dirty = true;
    }

    void changed(bool latest = false) {
        dirty = true;
        if (page == Page::chat) {
            rebuild = true;
            if (latest)
                follow = true;
        }
    }

    void switched() {
        menu.open(ChatMenu::closed);
        editor.set(session.current().draft);
        history_pos = 0;
        jump = false;
        until = 0;
        to_chat();
        changed(true);
    }

    void open_shell() {
        if (shell)
            return;
        placement = Placement::bottom;
        auto area = DockLayout::fit(screen.cols, screen.rows, placement, true);
        shell.emplace(
            s, screen.initial(), std::max(2, area.cols - 2), std::max(2, area.rows - 1),
            [this](const J& ev) {
                if (field(ev, "kind") == "start")
                    until = 0;
                session.shell_event(ev);
            },
            [this] { return !history().paused; });
    }

    void focus_shell(bool enable) {
        if (enable) {
            open_shell();
            if (placement == Placement::hidden)
                placement = Placement::bottom;
        } else if (placement == Placement::full)
            placement = Placement::bottom;
        focused = enable;
        until = 0;
    }

    void change_layout() {
        if (!shell)
            return open_shell();
        if (placement == Placement::bottom && screen.cols >= 80)
            placement = Placement::right;
        else if (placement == Placement::bottom || placement == Placement::right) {
            placement = Placement::full;
            focused = true;
        } else if (placement == Placement::full) {
            placement = Placement::hidden;
            focused = false;
        } else
            placement = Placement::bottom;
    }

    void pump() {
        if (shell && !shell->pump(dirty)) {
            shell.reset();
            focused = false;
            J event;
            event["kind"] = "disconnect";
            session.shell_event(event);
            history().notice("终端已退出 · Ctrl+T 重新打开");
            changed(true);
        }
        const bool had_search = backend->can_search;
        session.pump();
        if (std::exchange(session.switched, false))
            switched();
        if (std::exchange(session.relist, false) || had_search != backend->can_search)
            changed();
        if (backend->status() != previous) {
            dirty = true;
            since = now();
            previous = backend->status();
            if (previous == Status::failed) {
                history().notice("连接中断 · " + backend->failure() + "\nF5 重试，F7 切换或设置服务。");
                changed(true);
            }
        }
    }

    void to_chat() {
        page = Page::chat;
        rebuild = true;
        scroll = saved_scroll;
        follow = saved_follow;
        searching = false;
        query.clear();
        last_query.clear();
        found = -1;
        preview.clear();
    }

    void show(Page p, int id = 0) {
        if (page == Page::chat) {
            saved_scroll = scroll;
            saved_follow = follow;
        }
        page = p;
        detail = id;
        follow = false;
        scroll = 0;
        rebuild = true;
        searching = false;
        found = -1;
        query.clear();
        last_query.clear();
        until = 0;
    }

    void review() {
        int id = page == Page::log ? detail : history().selected;
        auto* m = history().find_record(id);
        if (!m) {
            say("先用 Tab 选一条执行记录");
            return;
        }
        if (history().paused || m->posted)
            return say(history().paused ? "归档已暂停 · F2 恢复" : "这条记录已经回传");
        if (boolean(m->result, "private")) {
            say("未采集私密或全屏输出");
            return;
        }
        preview = session.preview(*m);
        raw_preview = false;
        show(Page::preview, id);
    }

    void details() {
        auto* m = history().find_record(detail);
        if (!m) {
            body.push_back(row(text("这条记录已移出时间线", Amber)));
            return;
        }
        int w = content();
        J submitted;
        if (page == Page::preview) {
            submitted = parse(string_view(preview).substr(preview.find('\n') + 1));
            flow(body, text("请检查将发送的目录、命令和输出。", Amber), w);
            body.emplace_back();
        }
        const auto& r = page == Page::preview ? submitted : m->result;
        flow(body, text(brief(r), failed(r) ? Red : Green, Bold), w);
        auto from = visible(field(r, "cwd"), false), to = visible(field(r, "cwd_after"), false);
        flow(body, text(from + (to == from ? "" : " → " + to), Muted), w);
        body.emplace_back();
        flow(body, highlight(visible(field(r, "command"))), w, Tile);
        body.emplace_back();
        if (boolean(r, "private")) {
            flow(body, text("此记录涉及交互界面、隐藏的命令或敏感信息。没有保留输出。", Amber), w);
            return;
        }
        log_text = field(r, "output");
        if (log_text.empty()) {
            body.push_back(row(text("（无输出）", Muted)));
            return;
        }
        auto view = string_view(log_text);
        gutter = int(std::to_string(1 + std::count(view.begin(), view.end(), '\n')).size()) + 3;
        int lineno = 0;
        size_t i = 0;
        while (i <= view.size()) {
            auto n = view.find('\n', i);
            auto fragment = view.substr(i, n - i);
            Tone tone = Normal;
            if (auto v = lower(fragment); v.find("error") != string::npos ||
                                          v.find("fatal") != string::npos || v.find("错误") != string::npos)
                tone = Red;
            else if (v.find("warning") != string::npos || v.find("警告") != string::npos)
                tone = Amber;
            int line = ++lineno;
            size_t pos = 0;
            do {
                const auto start = pos;
                int space = std::max(2, w - gutter);
                while (pos < fragment.size()) {
                    auto ch = rune(fragment, pos);
                    if (space < ch.columns)
                        break;
                    space -= ch.columns;
                    pos += ch.len;
                }
                log_lines.push_back({i + start, pos - start, line, tone});
                line = 0;
            } while (pos < fragment.size());
            if (n == view.npos)
                break;
            i = n + 1;
        }
    }

    int body_size() const { return int(body.size() + log_lines.size()); }

    Row body_row(int i) const {
        if (i < int(body.size()))
            return body[i];
        if (i >= body_size())
            return {};
        const auto& l = log_lines[i - body.size()];
        string label = l.number ? std::to_string(l.number) : "";
        Line line;
        line.add(string(gutter - 3 - label.size(), ' ') + label + " │ ", Dim);
        line.add(string_view(log_text).substr(l.start, l.length), l.tone);
        return row(line);
    }

    void locate(int action) {
        for (int i = 0; i < int(body.size()); ++i)
            if (body[i].action == action) {
                follow = false;
                scroll = std::max(0, i - std::max(1, height / 3));
                break;
            }
    }

    void find_next() {
        if (query.value.empty())
            return;
        if (rebuild)
            prepare();
        if (query.value != last_query)
            found = -1;
        last_query = query.value;
        auto needle = lower(last_query);
        const auto haystack = lower(log_text);
        int count = body_size();
        for (int n = 1; n <= count; n++) {
            int i = (found + n) % count;
            bool matches = false;
            if (i < int(body.size()))
                matches = lower(body[i].line.plain()).find(needle) != string::npos;
            else {
                const auto& l = log_lines[i - body.size()];
                if (l.length && needle.size() <= log_text.size() - l.start) {
                    auto sample = string_view(haystack).substr(l.start, l.length + needle.size() - 1);
                    matches = sample.find(needle) < l.length;
                }
            }
            if (matches) {
                found = i;
                scroll = std::max(0, i - height / 3);
                until = 0;
                return;
            }
        }
        found = -1;
        say("没有匹配的内容");
    }

    void prepare() {
        body.clear();
        log_text.clear();
        log_lines.clear();
        switch (page) {
        case Page::chat:
            body = history().layout(layout.chat_cols);
            if (body.empty()) {
                body.emplace_back();
                flow(body, text("想在终端里做什么？", Bright, Bold), content());
                body.emplace_back();
                flow(body, text("试试问「我想看根分区还剩多少空间」", Muted), content());
                body.emplace_back();
                if (embedded) {
                    flow(body, Line{}.add("Enter  ", Cyan).add("空草稿时填入建议，核对后再按回车执行。"),
                         content());
                    flow(body, Line{}.add("Ctrl+T ", Cyan).add("切换到终端，手动输入命令。"), content());
                } else
                    flow(body, text("在配对终端的空提示符按 Ctrl+X 再按 Ctrl+A 填入建议。"), content());
                flow(body, Line{}.add("F2     ", Cyan).add("处理敏感信息前暂停归档。"), content());
            }
            break;
        case Page::help:
            guide(body, content(), embedded);
            break;
        case Page::log:
            details();
            break;
        case Page::preview:
            if (raw_preview)
                flow(body, text(visible(preview), Normal), content(), Tile);
            else
                details();
            break;
        }
        history_rows = body.size();
        preview_revision = 0;
        rebuild = false;
    }

    void scroll_by(int delta) {
        int limit = std::max(0, body_size() - height);
        scroll = std::clamp(scroll + delta, 0, limit);
        follow = page == Page::chat && scroll == limit;
    }

    void toggle_search() {
        if (page == Page::chat) {
            if (!history().find_record(history().selected)) {
                say("请先选择一条记录");
                return;
            }
            show(Page::log, history().selected);
        }
        if (page == Page::log)
            searching = true;
    }

    void pick(int id, bool open) {
        history().choose(id);
        if (history().is_card(id))
            say(embedded ? "输入框留空，按 Enter 填入终端" : "在配对终端按 Ctrl+X Ctrl+A 取回");
        else if (open && history().find_record(id))
            show(Page::log, id);
        changed();
    }

    void fill_card() {
        if (!shell)
            return say("终端已退出 · Ctrl+T 重新打开");
        if (history().awaiting_command())
            return focus_shell(true);
        if (history().paused)
            return say("归档已暂停 · F2 恢复");
        if (!terminal.at_prompt || backend->status() == Status::busy)
            return say("请等待终端和回复就绪");
        if (!history().available())
            return say("按 Tab 重新选择建议");
        if (!session.request(history().selected, history().card(history().selected)->command,
                             ui::Intent::edit))
            return;
        focus_shell(true);
        say("只填入空提示符，已有输入会保留");
        shell->request_offer();
        filling = true;
        changed();
    }

    void send_user() {
        string msg = trim(editor.value);
        if (msg.empty()) {
            if (!embedded || !history().is_card(history().selected)) {
                if (history().selected)
                    pick(history().selected, true);
                return;
            }
            return fill_card();
        }
        if (!session.submit(msg))
            return;
        history_pos = 0;
        if (embedded)
            history().choose(0);
        changed(true);
        editor.clear();
        until = 0;
    }

    void toggle_pause() {
        try {
            session.pause();
        } catch (const std::exception& e) {
            say(e.what());
            return;
        }
        if (shell && history().paused)
            shell->discard();
        say(history().paused ? "已暂停归档和取回" : "已恢复归档 · 选中命令后可取回");
        changed();
    }

    void switch_service(Services& book, bool quote) {
        if (history().awaiting_command())
            throw std::runtime_error("请先处理已填入的命令");
        const string updated = quote ? history().with_recent_dialog(editor.value) : "";
        session.apply_services(book);
        previous = Status::connecting;
        since = now();
        history().choose(0);
        if (quote)
            editor.set(updated);
        say("已切换到 " + book.items[book.active].name + (quote ? " · 请检查引用后再发送" : ""));
        changed(true);
    }

    void key(const Key& k) {
        auto& a = k.name;
        if (a == "quit" && (!focused || !terminal.owner)) {
            stopping = 1;
            return;
        }
        if (screen.cols < 26 || screen.rows < 10)
            return;
        if (embedded && !picker && !menu.active() && page == Page::chat) {
            if (a == "toggle") {
                if (!shell || placement == Placement::hidden)
                    focus_shell(true);
                else {
                    focused = false;
                    placement = Placement::hidden;
                }
                return;
            }
            if (a == "terminal")
                return focus_shell(!focused);
            if (a == "dock")
                return change_layout();
            if (a == "click") {
                const bool target = layout.contains(k.x, k.y);
                if (target) {
                    const int first = layout.right() ? layout.chat_cols : 0;
                    if (k.y == (layout.right() ? 0 : layout.chat_rows) && k.x >= first + layout.cols - 9 &&
                        layout.cols >= 30)
                        return change_layout();
                    return focus_shell(true);
                }
                if (focused)
                    focus_shell(false);
            }
            if (focused && terminal.at_prompt && a == "f4") {
                focus_shell(false);
                return review();
            }
            if (focused) {
                if (a != "wheelup" && a != "wheeldown" && !shell->input(k))
                    say("输入过长或终端不支持多行粘贴");
                return;
            }
        }
        if (picker || (a == "f7" && page == Page::chat)) {
            try {
                if (!picker) {
                    menu.open(ChatMenu::closed);
                    picker.emplace(s);
                } else if (picker->handle(
                               k, [this](Services& book, bool quote) { switch_service(book, quote); }))
                    picker.reset();
            } catch (const std::exception& e) {
                if (picker)
                    picker->error = e.what();
                else
                    say(e.what());
            }
            return;
        }
        if (page == Page::chat) {
            try {
                if (a == "new-chat") {
                    if (session.activate("", editor.value))
                        switched();
                    return;
                }
                if (menu.active() && a != "search-chats") {
                    until = 0;
                    menu.handle(k);
                    if (std::exchange(session.switched, false))
                        switched();
                    return;
                }
                if (a == "sessions" || a == "search-chats" || a == "messages" || a == "actions" ||
                    a == "models" || a == "attach") {
                    until = 0;
                    return menu.open(a == "actions"    ? ChatMenu::actions
                                     : a == "messages" ? ChatMenu::messages
                                     : a == "models"   ? ChatMenu::models
                                     : a == "attach"   ? ChatMenu::attach
                                                       : ChatMenu::conversations);
                }
            } catch (const std::exception& e) {
                return say(e.what());
            }
            if (embedded && a == "esc" && backend->status() == Status::busy)
                return key(Key("f5"));
        }
        if (a == "pgup" || a == "pgdown" || a == "wheelup" || a == "wheeldown") {
            const int step = (a == "wheelup" || a == "wheeldown") ? 3 : std::max(2, height - 2);
            scroll_by((a == "pgup" || a == "wheelup") ? -step : step);
            return;
        }
        if (a == "bottom") {
            scroll_by(INT_MAX / 2);
            return;
        }
        if (a == "esc" || a == "cancel") {
            if (searching) {
                searching = false;
                found = -1;
            } else if (page != Page::chat)
                to_chat();
            else {
                editor.clear();
                history_pos = 0;
                history().choose(0);
                changed();
                until = 0;
            }
            return;
        }
        if (a == "f1") {
            if (page == Page::help)
                to_chat();
            else
                show(Page::help);
            return;
        }
        if (a == "find") {
            toggle_search();
            return;
        }
        if (a == "f2") {
            toggle_pause();
            return;
        }
        if (a == "f3") {
            session.sharing(history().auto_send ? ui::Sharing::manual : ui::Sharing::suggestions);
            say(history().auto_send ? "原样执行的普通建议自动回传" : "仅本地归档 · F4 手动发送");
            return;
        }
        if (a == "f6" && page == Page::chat) {
            if (!backend->can_search || !backend->current_model().tools)
                return say("当前模型不支持联网搜索");
            session.current().search_enabled = !session.current().search_enabled;
            say(session.current().search_enabled ? "联网已开启 · 模型按需发送搜索词，可能产生费用"
                                                 : "联网搜索已关闭");
            return;
        }
        if (a == "f4" || a == "review") {
            review();
            return;
        }
        if (a == "save") {
            try {
                say("已保存 " + history().export_notes(), 8000);
            } catch (const std::exception& e) {
                say(e.what());
            }
            return;
        }
        if (a == "click") {
            if (k.y < 0 || k.y >= int(frame.size()))
                return;
            auto action = frame[k.y].action;
            const auto label = frame[k.y].line.plain();
            const auto right = [&](string_view suffix) {
                return label.ends_with(suffix) && k.x >= width(label) - width(suffix) && k.x < width(label);
            };
            const auto hit = [&](string_view button) {
                auto pos = label.find(button);
                if (pos == string::npos)
                    return false;
                int left = width(string_view(label).substr(0, pos));
                return k.x >= left && k.x < left + width(button);
            };
            const auto& r = frame[k.y];
            if (r.tool == RowTool::message && r.message >= 0 &&
                r.message < int(history().messages().size())) {
                const auto& m = history().messages()[r.message];
                if (hit("编辑") || hit("引用"))
                    menu.reuse_message(m);
                else if (hit("复制"))
                    say(screen.copy_text(m.text));
            } else if (r.tool == RowTool::fill && right("仅填入") && history().is_card(action)) {
                pick(action, false);
                fill_card();
            } else if (r.tool == RowTool::review && right("预览回传")) {
                pick(action, false);
                review();
            } else if (action == -1 && right("F1 帮助"))
                key(Key("f1"));
            else if (action == -1 && embedded && hit("+ 新建"))
                key(Key("new-chat"));
            else if (action == -5 && right("F2 恢复"))
                key(Key("f2"));
            else if (action == -2 && (right("F3 自动回传") || right("F3 仅本地")))
                key(Key("f3"));
            else if (action == -3) {
                if (page == Page::chat) {
                    if (k.x >= 2 && k.x < 8)
                        key(Key(embedded && backend->status() == Status::busy ? "f5" : "enter"));
                    else if (hit("Ctrl+B 会话"))
                        key(Key("sessions"));
                    else if (hit("Ctrl+P 操作"))
                        key(Key("actions"));
                    else if (hit("F7 服务"))
                        key(Key("f7"));
                    else if (hit("F6 联网[开]") || hit("F6 联网[关]"))
                        key(Key("f6"));
                    else if (right("Ctrl+Q 关闭"))
                        key(Key("quit"));
                } else if (right("Esc 取消"))
                    key(Key("esc"));
                else if (k.x >= 2 && k.x < 16)
                    key(Key("enter"));
            } else if (action == -4 && right("Esc 返回"))
                key(Key("esc"));
            else if (action > 0 && page == Page::chat)
                pick(action, true);
            return;
        }
        if (page != Page::chat) {
            if (page == Page::preview && a == "tab") {
                raw_preview = !raw_preview;
                scroll = 0;
                rebuild = true;
                return;
            }
            if (searching) {
                if (a == "enter")
                    find_next();
                else
                    query.edit(k);
            } else if (a == "enter") {
                if (page == Page::preview) {
                    if (backend->status() != Status::ready) {
                        say("后端尚未就绪");
                        return;
                    }
                    if (!session.share(detail, preview))
                        return;
                    say("已发送选中的结果");
                }
                to_chat();
            } else if (a == "up" || a == "down")
                scroll_by(a == "up" ? -1 : 1);
            else if (a == "home")
                scroll = 0;
            else if (a == "end")
                scroll_by(INT_MAX / 2);
            return;
        }
        if (a == "f5") {
            if (embedded && backend->status() == Status::busy) {
                session.stop();
                say("正在停止回复");
            } else {
                if (session.restoring() || backend->changing || history().awaiting_command())
                    return say("请先完成当前操作");
                session.reconnect();
                if (!embedded)
                    history().notice("后端重启 · 以下为新会话，旧内容仅供本地查看");
                else
                    say("正在重新连接后端");
            }
            previous = backend->status();
            since = now();
            changed(true);
            return;
        }
        if (a == "enter") {
            send_user();
            return;
        }
        if (a == "tab" || a == "backtab") {
            history().cycle(a == "tab" ? 1 : -1);
            changed();
            jump = true;
            return;
        }
        if (a == "up" || a == "down") {
            // Only recall the active conversation's retained questions. Never
            // replace an edited draft, even after using the message menu.
            vector<const string*> questions;
            for (const auto& m : history().messages())
                if (m.type == Message::user && !m.text.starts_with("〔已回传终端") &&
                    m.text.size() <= max_prompt)
                    questions.push_back(&m.text);
            if (questions.empty())
                return;
            if (history_pos > questions.size() ||
                (history_pos && editor.value != *questions[questions.size() - history_pos]))
                history_pos = 0;
            if (!history_pos && !editor.value.empty())
                return;
            if (a == "up" && history_pos < questions.size())
                ++history_pos;
            else if (a == "down" && history_pos)
                --history_pos;
            editor.set(history_pos ? *questions[questions.size() - history_pos] : "");
            return;
        }
        if (editor.edit(k)) {
            history_pos = 0;
            until = 0;
            if (editor.value.size() > max_prompt - 4)
                say("输入接近 32 KiB 上限，请检查末尾");
        }
    }

    void draw_chat(int& x, int& y) {
        int w = content(), h = layout.chat_rows;
        if (rebuild)
            prepare();
        const auto& live = backend->live();
        // Reflow only the provisional tail, at the existing animation tick.
        // Scrolling back, reading a log or editing a draft never forces follow.
        if (page == Page::chat && preview_revision != live.revision) {
            body.resize(history_rows);
            if (!live.text.empty())
                history().preview(body, layout.chat_cols, live.text, live.clipped);
            preview_revision = live.revision;
        }
        Line brand;
        if (embedded && page == Page::chat) {
            brand.add("+ 新建", Cyan, Bold);
            if (w >= 54) {
                const auto& title = session.current().title;
                brand.add("   " + crop(title.empty() ? "新会话" : title, std::min(w / 3, 32)), Bright, Bold);
            }
        } else
            brand.add("◆ ", Cyan, Bold).add("vtepilot", Bright, Bold);
        if (page == Page::chat) {
            const auto& choice = backend->choice;
            string model = s.service_name.empty() ? choice.model : s.service_name + " · " + choice.model;
            if (!choice.effort.empty())
                model += " · " + choice.effort;
            if (choice.max_tokens > 0)
                model += " · " + std::to_string(choice.max_tokens);
            const int room = w - brand.columns() - 10;
            if (room > 3)
                brand.add("  " + crop(visible(model, false), room), Muted);
        } else
            brand.add(page == Page::preview ? "  发送预览"
                      : page == Page::log   ? "  执行记录"
                                            : "  帮助",
                      Lavender);
        frame.push_back(row(aligned(brand, text(page == Page::chat ? "F1 帮助" : "Esc 返回", Muted), w), Top,
                            page == Page::chat ? -1 : -4));
        Line state;
        if (session.restoring())
            state.add("正在恢复会话…", Cyan);
        else if (!session.current().available() && backend->status() == Status::ready)
            state.add("请重新打开会话或 Ctrl+N 新建", Amber);
        else if (backend->changing)
            state.add("正在更新模型设置…", Cyan);
        else if (backend->status() == Status::busy || backend->status() == Status::connecting) {
            static const char* spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
            bool thinking = live.thinking_chars && live.text.empty();
            state.add(spin[now() / 100 % 10], Cyan)
                .add(backend->status() == Status::connecting    ? " 连接中"
                     : backend->cancelling                      ? " 正在停止"
                     : (backend->compacting || live.compacting) ? " 正在压缩上下文"
                     : live.searching                           ? " 搜索中"
                     : thinking                                 ? " 思考中"
                     : live.text.empty()                        ? " 等待回复"
                                                                : " 回复中",
                     Cyan)
                .add(" " + std::to_string((now() - since) / 1000) + "s", Muted);
            if (thinking)
                state.add(" · " + std::to_string(live.thinking_chars) + " 字", Muted);
        } else if (backend->status() == Status::failed)
            state.add("● 后端离线", Red);
        else if (history().paused)
            state.add("Ⅱ 已暂停", Amber);
        else if (embedded && !shell)
            state.add("终端已退出", Amber);
        else if (!terminal.bridge.connected() || (embedded && !terminal.at_prompt && !terminal.owner))
            state.add("等待终端", Muted);
        else
            state.add("● ", Green).add(s.shell, Normal).add(terminal.owner ? " · 运行中" : " · 就绪", Muted);
        auto label = history().paused ? "F2 恢复" : history().auto_send ? "F3 自动回传" : "F3 仅本地";
        frame.push_back(row(aligned(state, text(label, history().auto_send ? Cyan : Amber), w), Top,
                            history().paused ? -5 : -2));
        vector<Line> inputs;
        if ((page == Page::chat && (!focused || !editor.value.empty())) || searching) {
            auto& active = searching ? query : editor;
            inputs = active.lines(w - 2, std::min(4, h / 4), x, y);
            if (active.value.empty())
                inputs[0].add(searching ? "查找输出…" : "输入问题…", Dim);
        }
        height = std::max(1, h - (focused ? 3 : 4) - int(inputs.size()));
        int limit = std::max(0, body_size() - height);
        if (jump) {
            locate(history().selected);
            jump = false;
        }
        scroll = follow ? limit : std::clamp(scroll, 0, limit);
        for (int i = 0; i < height; ++i) {
            int idx = scroll + i;
            Row r = body_row(idx);
            if (idx == found)
                r.bg = Warning;
            frame.push_back(std::move(r));
        }
        Line hint;
        if (until > now())
            hint.add(crop(toast, w), Amber);
        else if (page == Page::preview)
            hint.add(raw_preview ? "Tab 排版视图" : "Tab 查看待发送原文", Amber, Bold);
        else if (focused && history().awaiting_command())
            hint.add("核对终端中的命令 · Enter 执行 · Ctrl+C 取消", Amber);
        else if (page == Page::chat && backend->status() == Status::busy && !focused) {
            if (!follow && scroll < limit)
                hint.add("Ctrl+L 查看最新回复 · F5 中止", Cyan);
            else if (!live.text.empty())
                hint.add("生成中，命令暂只读 · F5 中止", Muted);
            else
                hint.add("等待正文 · F5 中止", Muted);
        } else if (page == Page::log)
            hint.add("Ctrl+F 查找   F4 分享", Muted);
        else if (page == Page::help)
            hint.add("滚轮或 PgDn 阅读", Muted);
        else if (history().paused)
            hint.add("本地归档已暂停", Amber);
        else if (focused) {
            const auto* selected = history().find_record(history().selected);
            if (terminal.owner)
                hint.add("Ctrl+C 中断命令", Muted);
            else if (selected && !selected->posted && !boolean(selected->result, "private"))
                hint.add("F4 预览并回传结果", Cyan);
            else
                hint.add("Ctrl+T 返回对话", Muted);
        } else if (history().available())
            hint.add(embedded ? "Enter 填入终端 · Tab 切换建议" : "在终端按 Ctrl+X Ctrl+A 取回", Cyan);
        else if (auto* record = history().find_record(history().selected))
            hint.add(record->posted || boolean(record->result, "private") ? "Enter 查看详情"
                                                                          : "Enter 查看 · F4 分享",
                     Muted);
        else
            hint.add(embedded ? (layout.rows ? "↑ ↓ 历史问题" : "Ctrl+T 打开终端 · F8 布局")
                              : "Tab 选择命令或记录",
                     Muted);
        Line position;
        if (limit > 0)
            position.add(std::to_string(100LL * scroll / limit) + "%", Dim);
        frame.push_back(row(aligned(hint, position, w), Top));
        if (!inputs.empty()) {
            y += int(frame.size());
            x += 4;
            for (size_t i = 0; i < inputs.size(); i++) {
                Line entry;
                entry.add(i ? "  " : searching ? "/ " : "› ", focused ? Dim : Cyan, Bold).append(inputs[i]);
                frame.push_back(row(entry, Compose));
            }
        }
        if (focused)
            return;
        if (page == Page::chat) {
            Line foot;
            foot.add(embedded && backend->status() == Status::busy ? "■ 停止" : "↵ 发送", Cyan);
            if (embedded) {
                foot.add("  Ctrl+B 会话", Muted);
                if (w >= 36)
                    foot.add("  Ctrl+P 操作", Muted);
            }
            if (backend->can_search && backend->current_model().tools && w >= foot.columns() + 14)
                foot.add(session.current().search_enabled ? "  F6 联网[开]" : "  F6 联网[关]",
                         session.current().search_enabled ? Cyan : Muted);
            if (w >= foot.columns() + 9)
                foot.add("  F7 服务", Muted);
            if (w >= (embedded ? 80 : 56))
                foot.add("  Ctrl+J 换行", Muted);
            frame.push_back(row(aligned(foot, text("Ctrl+Q 关闭", Muted), w), Compose, -3));
        } else if (searching)
            frame.push_back(row(text("Enter 下一处 · Esc 结束", Muted), Compose));
        else
            frame.push_back(row(text(page == Page::preview ? "Enter 确认发送 · Esc 取消" : "Enter 返回时间线",
                                     page == Page::preview ? Amber : Cyan, Bold),
                                Top, -3));
    }

    void draw() {
        if (resized) {
            screen.resize();
            rebuild = true;
            found = -1;
        }
        frame.clear();
        if (screen.cols < 26 || screen.rows < 10) {
            frame.push_back(row(text("vtepilot", Cyan, Bold)));
            frame.push_back(row(text("至少需要 26×10", Muted)));
            return screen.draw(frame, -1, -1);
        }
        if (picker)
            return picker->draw(screen, s);
        if (menu.active()) {
            // On a wide screen keep the transcript beside the focused panel.
            const int width = screen.cols >= 80 ? std::clamp(screen.cols / 3, 36, 54) : screen.cols;
            vector<Row> sidebar;
            int x = -1, y = -1;
            menu.render(sidebar, width, screen.rows, x, y, until > now() ? toast : "");
            if (width == screen.cols)
                return screen.draw(sidebar, x, y);
            if (layout.chat_cols != screen.cols - width)
                rebuild = true;
            layout = {screen.cols - width, screen.rows};
            int unused_x = -1, unused_y = -1;
            draw_chat(unused_x, unused_y);
            return screen.draw(sidebar, x, y, width, frame);
        }
        auto area = DockLayout::fit(screen.cols, screen.rows,
                                    shell && page == Page::chat ? placement : Placement::hidden, focused);
        if (area.chat_cols != layout.chat_cols)
            rebuild = true;
        layout = area;
        int x = -1, y = -1;
        if (area.chat_rows)
            draw_chat(x, y);
        vector<Row> right;
        if (area.rows) {
            shell->resize(area.cols - 2, area.rows - 1);
            auto& dest = area.right() ? right : frame;
            Line title;
            title.add(focused ? "▶ " : "  ", Cyan).add(s.shell, focused ? Cyan : Muted, Bold);
            title.add(focused ? "  Ctrl+T 对话" : "  Ctrl+T 终端", focused ? Bright : Muted);
            if (area.cols >= 55 && !history().paused && !sensitive(history().current())) {
                string path = history().current();
                const auto home = env("HOME");
                if (!home.empty() && (path == home || path.starts_with(home + "/")))
                    path.replace(0, home.size(), "~");
                title.add("   " + crop(path, area.cols - 38), Muted);
            }
            dest.push_back(
                row(aligned(title, text("F8 布局", Muted), area.cols - 4), focused ? Selected : Top));
            shell->render(dest, area.right(), focused, x, y);
            if (focused && area.right() && x >= 0)
                x += area.chat_cols;
        }
        screen.draw(frame, x, y, area.right() ? area.chat_cols : 0, right);
    }

public:
    Panel(const Settings& config, CommandPolicy policy)
        : embedded(policy == CommandPolicy::dock), session(config, policy) {
        session.editor_text = [this] { return editor.value; };
        session.notify = [this](const string& note) {
            if (note.empty())
                until = 0;
            else
                say(note);
        };
        session.display = [this](const Message&) { changed(); };
        history().auto_send = s.auto_send;
        history().pause(terminal.bridge.paused());
        if (embedded)
            open_shell();
    }

    int run() {
        Millis last_tick = 0;
        while (!stopping) {
            pump();
            const bool active = previous == Status::busy || previous == Status::connecting ||
                                backend->changing || session.restoring();
            if (until && now() >= until) {
                until = 0;
                dirty = true;
            }
            if (offer_visible != history().available()) {
                offer_visible = history().available();
                changed();
            }
            if (dirty || resized || (active && now() / 100 != last_tick)) {
                draw();
                dirty = false;
                last_tick = now() / 100;
            }
            vector<pollfd> fds;
            fds.reserve(8);
            fds.push_back({0, POLLIN, 0});
            if (shell)
                shell->watch(fds);
            terminal.bridge.watch(fds);
            backend->watch(fds);
            int timeout = decoder.pending_escape() ? 65 : active ? 100 : 1000;
            if (until > 0)
                timeout = std::clamp<int>(int(until - now()), 0, timeout);
            int n = poll(fds.data(), fds.size(), timeout);
            auto p = fds[0];
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || (p.revents & (POLLHUP | POLLERR)))
                break;
            char data[8192];
            ssize_t size = 0;
            if (p.revents & POLLIN) {
                size = read(0, data, sizeof data);
                if (size <= 0)
                    break;
            }
            for (auto& k : decoder.feed({data, size_t(size)})) {
                key(k);
                dirty = true;
                // An Enter meant for chat must never also accept the shell line.
                if (filling || stopping) {
                    filling = false;
                    break;
                }
            }
        }
        return 0;
    }
};
} // namespace

int panel_main(const Settings& s) {
    if (!s.socket.empty())
        return Panel(s, CommandPolicy::sidebar).run();
    if (!fs::is_regular_file(fs::path(s.data) / (s.shell == "bash" ? "shell/bash.rc" : "shell/zsh/.zshrc")))
        throw std::runtime_error("找不到随程序安装的 Shell 配置");
    Settings local = s;

    struct Directory {
        string path = "/tmp/vtepilot-XXXXXX";

        Directory() {
            if (!mkdtemp(path.data()))
                sys_error("mkdtemp");
        }

        ~Directory() { rmdir(path.c_str()); }
    } dir;

    local.socket = dir.path + "/bridge";
    return Panel(local, CommandPolicy::dock).run();
}
} // namespace vtepilot
