#pragma once
#include "session.hpp"
#include <charconv>
#include <utf8proc.h>

namespace vtepilot {
// One transient keyboard focus, independent of the shell and chat editors.
class ChatMenu {
public:
    enum View {
        closed,
        conversations,
        actions,
        messages,
        models,
        efforts,
        limit,
        rename,
        attach,
        remove,
        compact
    };

private:
    struct Item {
        string label;
        std::function<void()> apply;
        string text = {};
    };

    ui::Session& session;
    Editor& draft;
    Screen& screen;
    View view = closed;
    Editor field;
    int index = 0, start = 0, height = 1, width = 0;
    vector<Item> items;
    string title, hint;
    bool editing = false;

    void done(const string& note = {}) {
        open(closed);
        session.notify(note);
    }

    void add(string label, std::function<void()> apply) {
        items.push_back({std::move(label), std::move(apply)});
    }

    void action(string label, View target) {
        add(std::move(label), [this, target] { open(target); });
    }

    static bool matches(const ui::Conversation& chat, const string& input, const string& query) {
        if (query.empty())
            return true;
        auto found = [&](const string& text) { return lower(text).find(query) != string::npos; };
        if (found(chat.title) || found(input))
            return true;
        for (const auto& m : chat.history.messages())
            if (found(m.text) || (m.type == Message::record && found(vtepilot::field(m.result, "command"))))
                return true;
        return false;
    }

    void list() {
        items.clear();
        const auto query = lower(trim(field.value));
        for (const auto& chat : session.chats) {
            const bool active = &chat == &session.current();
            const auto& input = active ? draft.value : chat.draft;
            if (!matches(chat, input, query))
                continue;
            string name = chat.title;
            if (name.empty())
                name = input.empty() ? "新会话" : "草稿 · " + crop(visible(input, false), 48);
            string label = active ? "● " : chat.available() ? "  " : "↺ ";
            if (!chat.stamp.empty())
                label += chat.stamp + "  ";
            if (session.owns_task(chat))
                label += "运行中 · ";
            if (!input.empty() && !chat.title.empty())
                label += "草稿 · ";
            add(label + name, [this, id = chat.id] {
                if (session.current().id == id && session.current().available())
                    return done();
                if (session.activate(id, draft.value))
                    session.switched = true;
                if (session.switched || session.restoring())
                    done();
            });
        }
        if (session.backend->can_history && session.list_offset >= 0 && !session.loading_list)
            add(session.list_failed ? "重试读取最近会话" : "加载更多会话", [this] { session.load_more(); });
    }

    void reuse(bool user, const string& text) {
        if (user && !draft.value.empty())
            return session.notify("输入框已有草稿，已为你保留");
        string next;
        if (user)
            next = text;
        else {
            next = draft.value;
            if (!next.empty())
                next += "\n\n";
            for (const auto& line : split(text, '\n'))
                next += "> " + line + "\n";
            next += "\n";
        }
        if (next.size() > max_prompt)
            return session.notify("合计超过 32 KiB，草稿已保留");
        draft.set(std::move(next));
        done(user ? "可编辑后再发送" : "回复已引用到草稿");
    }

    void attach_text(const string& name) {
        fs::path path = name;
        if (name.starts_with("~/"))
            path = fs::path(env("HOME")) / name.substr(2);
        else if (path.is_relative())
            path = fs::path(session.history().current()) / path;
        if (!fs::is_regular_file(path))
            return session.notify("请输入普通文本文件的路径");
        const auto data = read_file(path, max_prompt);
        if (data.empty())
            return session.notify("文件为空");
        for (size_t pos = 0; pos < data.size();) {
            utf8proc_int32_t ch;
            auto n = utf8proc_iterate(reinterpret_cast<const unsigned char*>(data.data() + pos),
                                      data.size() - pos, &ch);
            if (n < 0 || !ch)
                return session.notify("仅支持 UTF-8 文本");
            pos += n;
        }
        string next = draft.value;
        if (!next.empty())
            next += "\n\n";
        next += visible(path.filename().string(), false) + "\n" + visible(data);
        if (next.size() > max_prompt)
            return session.notify("加入文件后超过 32 KiB，草稿已保留");
        draft.set(std::move(next));
        done("文本已加入草稿，请检查后再发送");
    }

    void accept() {
        const string value = trim(field.value);
        switch (view) {
        case attach:
            return attach_text(value);
        case rename:
            if (value.empty() || value.size() > 256)
                return session.notify("名称需为 1 到 256 字节");
            session.rename(value);
            return open(closed);
        case limit: {
            int tokens;
            const auto end = value.data() + value.size();
            auto [ptr, ec] = std::from_chars(value.data(), end, tokens);
            if (ec != std::errc{} || ptr != end || tokens < 0 ||
                tokens > session.backend->current_model().limit_ceiling())
                return session.notify("请输入范围内的整数，0 表示关闭");
            if (!session.limit_output(tokens))
                return session.notify("当前无法修改输出上限");
            return done();
        }
        case remove:
            if (session.forget_current()) {
                session.switched = true;
                done();
            }
            return;
        case compact:
            if (!session.compact())
                return session.notify("请先完成一轮问答，再压缩上下文");
            return done();
        default:
            if (index >= 0 && index < int(items.size())) {
                // The callback can replace its own menu.
                auto apply = items[index].apply;
                apply();
            }
        }
    }

public:
    ChatMenu(ui::Session& state, Editor& editor, Screen& tty) : session(state), draft(editor), screen(tty) {}

    void reuse_message(const Message& item) { reuse(item.type == Message::user, item.text); }

    bool active() const { return view != closed; }

    bool listing() const { return view == conversations; }

    void open(View next) {
        view = next;
        index = start = 0;
        items.clear();
        field.clear();
        editing = view == conversations || view == limit || view == rename || view == attach;
        auto& backend = *session.backend;
        const auto& choice = backend.choice;
        const auto& model = backend.current_model();
        hint = "↑ ↓ 选择 · Enter 确认 · Esc 返回";
        switch (view) {
        case closed:
            return;
        case conversations:
            title = "会话列表";
            hint = "Ctrl+N 新建 · Enter 打开 · Esc 返回";
            return list();
        case actions:
            title = "对话操作";
            add("新建会话   Ctrl+N", [this] {
                if (session.activate("", draft.value)) {
                    session.switched = true;
                    done();
                }
            });
            action("搜索会话   Ctrl+K", conversations);
            action("编辑问题或引用回复   Ctrl+Y", messages);
            action("添加文本文件   Ctrl+O", attach);
            action("模型   " + model.id, models);
            if (!model.efforts.empty())
                action("思考强度   " + choice.effort, efforts);
            if (backend.can_limit)
                action("单次输出上限   " +
                           (choice.max_tokens ? std::to_string(choice.max_tokens) : string("关闭")),
                       limit);
            if (backend.can_compact)
                action("压缩上下文", compact);
            action("重命名当前会话", rename);
            add("导出 Markdown   Ctrl+S", [this] { done("已保存 " + session.history().export_notes()); });
            action("从窗口移除当前会话", remove);
            break;
        case messages: {
            title = "编辑问题或引用回复";
            const auto& history = session.history().messages();
            for (auto it = history.rbegin(); it != history.rend(); ++it) {
                const bool user = it->type == Message::user;
                if (it->incomplete || (!user && it->type != Message::agent) ||
                    it->text.starts_with("〔已回传终端"))
                    continue;
                add((user ? "编辑  " : "引用  ") + crop(visible(prefix_bytes(it->text, 512), false), 100),
                    [this, user] { reuse(user, items[index].text); });
                items.back().text = it->text;
            }
            hint = "Enter 加入草稿 · Ctrl+Y 复制";
            break;
        }
        case models:
            title = "当前会话的模型";
            for (const auto& m : backend.models) {
                if (m.id == choice.model)
                    index = int(items.size());
                add((m.id == choice.model ? "● " : "  ") + m.id + "  ·  " + std::to_string(m.context),
                    [this, id = m.id] {
                        if (session.backend->choice.model == id || session.choose_model(id))
                            done();
                        else if (!session.ready())
                            session.notify("请等待助手就绪");
                    });
            }
            hint = "Enter 切换 · F7 管理服务";
            break;
        case efforts:
            title = "思考强度";
            for (const auto& effort : model.efforts) {
                if (choice.effort == effort)
                    index = int(items.size());
                add((effort == choice.effort ? "● " : "  ") + effort, [this, effort] {
                    if (effort == session.backend->choice.effort ||
                        (session.ready() && session.backend->select_effort(effort)))
                        done();
                    else
                        session.notify("当前无法修改思考强度");
                });
            }
            break;
        case limit:
            title = "单次输出上限";
            field.set(std::to_string(choice.max_tokens));
            hint = "0 关闭 · 最大 " + std::to_string(model.limit_ceiling()) + " · Ctrl+U 清空";
            break;
        case rename:
            title = "重命名当前会话";
            field.set(session.current().title);
            hint = "Ctrl+U 清空 · Enter 保存";
            break;
        case attach:
            title = "添加 UTF-8 文本文件";
            hint = "输入路径 · 合计最多 32 KiB";
            break;
        case remove:
            title = "移除当前会话和草稿？";
            hint = "Enter 移除 · 保留 dsh 存档";
            break;
        case compact:
            title = "让模型压缩对话上下文？";
            hint = "Enter 确认 · 可能产生费用";
            break;
        }
    }

    void handle(const Key& key) {
        const auto& a = key.name;
        if (a == "esc" || a == "cancel" || (a == "sessions" && listing()) ||
            (a == "actions" && view == actions)) {
            if (a == "esc" && listing() && !field.value.empty()) {
                field.clear();
                index = 0;
                list();
            } else
                done();
        } else if (a == "messages" && view == messages && !items.empty())
            done(screen.copy_text(items[index].text));
        else if (a == "up" || a == "wheelup")
            index = std::max(0, index - 1);
        else if (a == "down" || a == "wheeldown")
            index = std::min(std::max(0, int(items.size()) - 1), index + 1);
        else if (a == "enter")
            accept();
        else if (a == "click") {
            if (key.x >= width)
                return done();
            const int pos = key.y - (editing ? 3 : 2);
            if (pos >= 0 && pos < height && start + pos < int(items.size())) {
                index = start + pos;
                accept();
            }
        } else if (editing && a != "newline" && key.text.find('\n') == string::npos && field.edit(key)) {
            index = 0;
            if (listing())
                list();
        }
    }

    void render(vector<Row>& out, int cols, int rows, int& x, int& y, const string& note) {
        width = cols;
        const int room = cols - 4;
        auto line = [&](const string& label, Tone tone, Surface surface = Base) {
            Line l;
            l.add("  ").add(crop(label, room), tone);
            out.push_back({std::move(l), surface});
        };
        line(title, Cyan, Top);
        if (editing) {
            auto lines = field.lines(room - 2, 1, x, y);
            x += 4;
            y = 1;
            string label = field.value.empty() && listing() ? "搜索标题、正文、草稿或命令" : lines[0].plain();
            line("› " + label, field.value.empty() ? Muted : Bright, Compose);
        }
        out.emplace_back();
        if (listing())
            list();
        height = rows - int(out.size()) - 2;
        index = std::clamp(index, 0, std::max(0, int(items.size()) - 1));
        start = std::clamp(start, std::max(0, index - height + 1), index);
        for (int i = start; i < int(items.size()) && i < start + height; ++i)
            line(items[i].label, i == index ? Bright : Normal, i == index ? Selected : Base);
        if (items.empty() && (listing() || view == messages))
            line(session.loading_list ? "正在加载…" : "没有匹配的消息", Muted);
        if (view == remove || view == compact)
            line(session.current().title, Amber);
        out.resize(rows - 2);
        line(note.empty() && listing() && session.loading_list ? "正在加载会话…" : note, Amber);
        line(hint, Cyan, Top);
    }
};
} // namespace vtepilot
