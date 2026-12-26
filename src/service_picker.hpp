#pragma once
#include "services.hpp"
#include "terminal.hpp"
#include <array>
#include <charconv>

namespace vtepilot {
class ServicePicker {
    enum Field { name, endpoint, model, auth, key, context, tokens, runtime, harness, box, image, count };

    const std::array<string, count> labels{"服务名称", "API 地址", "模型 ID",  "密钥来源",
                                           "API Key",  "上下文",   "输出上限", "运行环境",
                                           "dsh 目录", "容器名称", "本机镜像"};
    const vector<string> methods{"none", "key", "env", "dsh"};
    vector<string> runtimes{"docker", "podman", "bwrap", "distrobox"};
    std::array<Editor, count> fields;
    int focus = name, top = 0;
    bool editing = false, deleting = false;
    size_t selected;
    Service draft;

    bool shown(int i) const {
        const auto& env = fields[runtime].value;
        if (i == key)
            return fields[auth].value == "key";
        if (i == harness)
            return env == "bwrap" || env == "distrobox";
        if (i == box)
            return env == "distrobox";
        if (i == image)
            return env == "docker" || env == "podman";
        return true;
    }

    void begin(Service value) {
        draft = std::move(value);
        editing = true;
        focus = name;
        fields[name].set(draft.name);
        fields[endpoint].set(draft.endpoint);
        fields[model].set(draft.model);
        fields[context].set(std::to_string(draft.context));
        fields[tokens].set(std::to_string(draft.max_tokens));
        fields[auth].set(draft.auth);
        fields[key].clear();
        fields[runtime].set(draft.runtime);
        fields[harness].set(draft.harness);
        fields[box].set(draft.box);
        fields[image].set(draft.image);
    }

    int numeric(Field i) const {
        const auto text = trim(fields[i].value);
        int value = 0;
        auto [end, status] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (status != std::errc{} || end != text.data() + text.size())
            throw std::runtime_error(labels[i] + "需要整数");
        return value;
    }

    void edit(const Key& k) {
        auto& current = fields[focus];
        const auto& a = k.name;
        if (a == "up" || a == "backtab" || a == "down" || a == "tab" || a == "enter") {
            const int step = a == "up" || a == "backtab" ? -1 : 1;
            do {
                focus = (focus + step + count) % count;
            } while (!shown(focus));
        } else if (focus == auth || focus == runtime) {
            if (a != "left" && a != "right" && k.text != " ")
                return;
            const auto& values = focus == auth ? methods : runtimes;
            auto i = std::find(values.begin(), values.end(), current.value) - values.begin();
            current.set(values[(i + int(values.size()) + (a == "left" ? -1 : 1)) % values.size()]);
        } else if (a != "newline" && k.text.find('\n') == string::npos)
            current.edit(k);
    }

    void read(Services& next) const {
        auto entry = draft;
        entry.name = trim(fields[name].value);
        entry.endpoint = trim(fields[endpoint].value);
        entry.model = trim(fields[model].value);
        entry.auth = fields[auth].value;
        entry.key = trim(fields[key].value);
        entry.context = numeric(context);
        entry.max_tokens = numeric(tokens);
        entry.runtime = fields[runtime].value;
        entry.harness = trim(fields[harness].value);
        entry.image = trim(fields[image].value);
        entry.box = trim(fields[box].value);
        if (!selected && entry != draft && entry.name == draft.name)
            entry.name = entry.model;
        next.select(selected, entry);
    }

public:
    Services book;
    bool quote = false;
    string error;

    explicit ServicePicker(const Settings& settings) : selected(0), book(settings) {
        if (book.items.front().runtime.empty())
            runtimes.push_back("");
        for (size_t i = 0; i < book.items.size(); ++i)
            if (settings.service_id == book.items[i].id)
                selected = i;
    }

    // Only an explicit selection or Ctrl+S commits. The editor and all
    // credentials are kept out of chat history, exports and the shell.
    bool handle(const Key& k, const std::function<void(Services&, bool)>& apply) {
        error.clear();
        const auto& a = k.name;
        if (a == "esc" || a == "cancel" || a == "f7") {
            if (!editing)
                return true;
            editing = false;
            fields[key].clear();
            selected = std::min(selected, book.items.size() - 1);
            return false;
        }
        if (editing) {
            if (a != "save") {
                edit(k);
                return false;
            }
            auto next = book;
            read(next);
            apply(next, quote);
            return true;
        }
        const string shortcut = lower(k.text);
        const bool confirm = deleting;
        deleting = false;
        if (a == "up" || a == "down") {
            selected = (selected + book.items.size() + (a == "up" ? -1 : 1)) % book.items.size();
        } else if (a == "tab")
            quote = !quote;
        else if (shortcut == "e")
            begin(book.draft(selected));
        else if (shortcut == "n" || shortcut == "u" || shortcut == "d" || shortcut == "f") {
            selected = book.items.size();
            begin(book.create(shortcut == "d"   ? "DeepSeek"
                              : shortcut == "f" ? "FLM"
                              : shortcut == "u" ? "Unsloth"
                                                : ""));
        } else if (a == "delete" && selected) {
            if (!confirm) {
                deleting = true;
                error = "再按 Delete 移除并保存，保留原会话文件";
                return false;
            }
            auto next = book;
            next.items.erase(next.items.begin() + selected);
            if (next.active == selected)
                next.active = 0;
            else if (next.active > selected)
                --next.active;
            apply(next, false);
            return true;
        } else {
            if (shortcut.size() == 1 && shortcut[0] >= '0' && shortcut[0] <= '9') {
                size_t i = shortcut[0] - '0';
                if (i >= book.items.size())
                    return false;
                selected = i;
            } else if (a == "click" && k.y > 0 && size_t(top + k.y - 1) < book.items.size())
                selected = top + k.y - 1;
            else if (a != "enter")
                return false;
            book.active = selected;
            apply(book, quote);
            return true;
        }
        return false;
    }

    void draw(Screen& screen, const Settings& settings) {
        vector<Row> rows;
        const int w = screen.cols - 4;
        auto add = [&](string text, Tone tone = Normal, Surface bg = Base) {
            rows.push_back({Line{}.add("  ").add(crop(visible(text, false), w), tone), bg});
        };
        int x = -1, y = -1;
        add(editing ? "模型服务设置    Esc 取消" : "切换模型服务    Esc 返回", Cyan, Top);
        if (!editing) {
            const bool narrow = w < 55;
            int room = screen.rows - (narrow ? 7 : 6);
            top = std::max(0, int(selected) - room + 1);
            for (int i = top; i < int(book.items.size()) && i < top + room; ++i) {
                const auto& item = book.items[i];
                const bool current = settings.service_id == item.id;
                add(std::to_string(i) + (current ? " ✓ " : "   ") + item.name + " · " + item.model,
                    current ? Cyan : Bright, i == int(selected) ? Selected : Base);
            }
            add(book.items[selected].endpoint, Muted);
            if (narrow) {
                add("N 新增 E 改 Del 移除", Muted);
                add(w < 26 ? "U Unsloth F FLM D DS" : "U Unsloth F FLM D DeepSeek", Muted);
            } else
                add("N 新增  U Unsloth  F FLM  D DeepSeek  E 编辑  Del 移除", Muted);
            add(quote ? "Tab 已选 · 引用到草稿" : "Tab 引用最近问答到草稿", quote ? Amber : Muted);
            add(error.empty() ? "切换后新对话，手动回传" : error, Amber);
            add(w < 36 ? "数字切换 · ↑↓ 回车" : "数字直接切换 · ↑↓ 选择 · Enter 使用", Cyan, Compose);
        } else {
            vector<int> visible_fields;
            for (int i = 0; i < count; ++i)
                if (shown(i))
                    visible_fields.push_back(i);
            int at = std::find(visible_fields.begin(), visible_fields.end(), focus) - visible_fields.begin();
            int room = screen.rows - 4;
            int start = std::max(0, at - room + 1);
            for (int i = start; i < int(visible_fields.size()) && i < start + room; ++i) {
                int f = visible_fields[i];
                const auto& editor = fields[f];
                string title = labels[f] + string(11 - width(labels[f]), ' ');
                string value = f == key ? string(editor.value.size(), '*') : editor.value;
                if (f == auth || f == runtime) {
                    if (f == auth)
                        value = value == "dsh"   ? "dsh 的 API Key"
                                : value == "env" ? "VTEPILOT_MODEL_KEY"
                                : value == "key" ? "填写密钥"
                                                 : "无需密钥";
                    value = "‹ " + (value.empty() ? "沿用启动命令" : value) + " ›";
                } else if (f == focus) {
                    size_t offset = 0;
                    auto before = string_view(value).substr(0, editor.cursor);
                    int len = width(before);
                    while (len >= w - 11 && offset < before.size()) {
                        auto r = rune(before, offset);
                        len -= r.columns;
                        offset += r.len;
                    }
                    value.erase(0, offset);
                    x = 13 + len;
                    y = rows.size();
                }
                add(title + value, f == focus ? Bright : Normal, f == focus ? Selected : Base);
            }
            add("Tab 下一项 · ←→ 选项 · Ctrl+U 清空", Muted);
            add(error.empty() ? (focus == key ? "本机 0600 明文保存，留空沿用该地址的密钥"
                                              : "输出上限 0 为默认，远程建议使用 HTTPS")
                              : error,
                Amber);
            add("Ctrl+S 保存并使用    Esc 取消", Cyan, Compose);
        }
        screen.draw(rows, x, y);
    }
};
} // namespace vtepilot
