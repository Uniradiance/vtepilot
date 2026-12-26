#pragma once
#include "session.hpp"
#include "widgets.hpp"

namespace vtepilot::ui {
inline void find_next(Widget view, Widget entry) {
    const char* query = gtk_editable_get_text(GTK_EDITABLE(entry));
    if (!*query)
        return;
    auto* buf = buffer(view);
    GtkTextIter from, start, end;
    gtk_text_buffer_get_iter_at_mark(buf, &from, gtk_text_buffer_get_insert(buf));
    auto find = [&]() {
        return gtk_text_iter_forward_search(&from, query, GTK_TEXT_SEARCH_CASE_INSENSITIVE,
                                            &start, &end, nullptr);
    };
    if (!find()) {
        gtk_text_buffer_get_start_iter(buf, &from);
        if (!find()) {
            style(entry, "error");
            return;
        }
    }
    gtk_widget_remove_css_class(entry, "error");
    gtk_text_buffer_select_range(buf, &end, &start);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(view), &start, 0.12, true, 0, 0.4);
}

inline void show_log(Widget detail, const J& result) {
    if (boolean(result, "private") && !field(result, "command").empty())
        add(detail, prose("$ " + field(result, "command"), "command"));
    auto* bar = add(detail, row());
    const auto text = field(result, "output");
    auto* view = style(text_view(text), "output");
    auto* path = add(bar, grow(limit(label(field(result, "cwd"), "muted"))));
    gtk_widget_set_tooltip_text(path, field(result, "cwd").c_str());
    auto* entry = add(bar, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "查找输出");
    g_signal_connect(entry, "activate", G_CALLBACK(+[](GtkEntry* e, gpointer w) {
        find_next(GTK_WIDGET(w), GTK_WIDGET(e));
    }), view);
    add(bar, button(nullptr, "go-down-symbolic", "下一个匹配", [view, entry] { find_next(view, entry); }));
    add(bar, button(nullptr, "edit-copy-symbolic", "复制输出", [view] {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(view), contents(view).c_str());
    }));
    const int lines = 1 + std::count(text.begin(), text.end(), '\n');
    add(detail, scroll(view, std::clamp(20 + 20 * lines, 62, 215), 215));
}

inline void record(Widget parent, Session& session, const Message& msg) {
    const auto& r = msg.result;
    const int id = msg.action;
    const bool secret = boolean(r, "private");
    auto* pane = add(parent, column(0, "record"));
    auto* bar = add(pane, row());
    if (msg.terminal) {
        auto host = field(r, "ssh");
        auto* source =
            add(bar, label((host.empty() ? "#" : "SSH #") + std::to_string(msg.terminal), "muted"));
        auto title = host.empty() ? session.settings.shell : host;
        gtk_widget_set_tooltip_text(source, (title + " " + std::to_string(msg.terminal)).c_str());
    }
    if (is_snapshot(r)) {
        add(bar, style(icon("camera-photo-symbolic"), "term-icon"));
        add(bar, grow(limit(label(brief(r), "command"))));
        add(bar, label(msg.time, "muted"));
    } else {
        add(bar, style(icon(failed(r) ? "dialog-warning-symbolic" : "object-select-symbolic"),
                       failed(r) ? "warning" : "success"));
        auto cmd = field(r, "command");
        if (secret && sensitive(cmd))
            cmd = "已隐藏命令";
        auto* command = add(bar, grow(limit(label(cmd.empty() ? "命令未记录" : cmd, "command"))));
        if (!cmd.empty())
            gtk_widget_set_tooltip_text(command, cmd.c_str());
        if (secret)
            add(bar, label(boolean(r, "interactive") ? "交互输出" : "疑似敏感", "warning"));
        add(bar, label(brief(r), failed(r) ? "warning" : "muted"));
    }
    auto* detail = add(pane, column(5, "details"));
    auto* review = add(pane, column(6, "details"));
    gtk_widget_set_visible(detail, false);
    gtk_widget_set_visible(review, false);
    if (msg.lines) {
        string lines = std::to_string(msg.lines) + " 行";
        add(bar, button(lines.c_str(), "pan-down-symbolic", "展开或收起输出", [&session, id, detail] {
            const auto* m = session.history().find_record(id);
            if (!m)
                return session.notify("记录已过期");
            if (!gtk_widget_get_first_child(detail))
                show_log(detail, m->result);
            gtk_widget_set_visible(detail, !gtk_widget_get_visible(detail));
        }));
    } else
        add(bar, label("无输出", "muted"));
    auto* status = add(bar, label(msg.posted ? "已回传" : "仅本地", msg.posted ? "success" : "muted"));
    if (msg.posted)
        return;
    auto* open = add(bar, row());
    if (session.queued(id)) {
        set(status, "等待回传");
        gtk_widget_set_visible(open, false);
        struct Pending {
            Session& session;
            int id;
            Widget controls;
        };
        // Only wait while the record is on screen. GTK removes the callback
        // when the row is discarded, even if a reply is still streaming.
        gtk_widget_add_tick_callback(status, +[](Widget w, GdkFrameClock*, gpointer data) -> gboolean {
            auto& item = *static_cast<Pending*>(data);
            if (item.session.queued(item.id))
                return G_SOURCE_CONTINUE;
            const auto* m = item.session.history().find_record(item.id);
            if (m && m->posted) {
                set(w, "已回传");
                style(w, "success");
            } else {
                set(w, "仅本地");
                gtk_widget_set_visible(item.controls, true);
            }
            return G_SOURCE_REMOVE;
        }, new Pending{session, id, open}, [](gpointer data) { delete static_cast<Pending*>(data); });
    }
    add(open, button("预览回传", nullptr, "先检查将要发送的完整内容", [&session, id, review, open, status] {
        auto* m = session.history().find_record(id);
        if (!m || session.history().paused)
            return session.notify("记录已过期或已暂停采集");
        if (gtk_widget_get_visible(review)) {
            gtk_widget_set_visible(review, false);
            return;
        }
        clear(review);
        auto preview = session.preview(*m);
        if (boolean(m->result, "private"))
            add(review, label("可能含敏感信息，请核对命令、路径和输出后再回传", "warning"));
        else
            add(review, label(is_snapshot(m->result) ? "将发送以下终端截屏文字"
                                                     : "将发送以下内容，包含工作路径和输出摘要",
                              "muted"));
        add(review, scroll(style(text_view(preview), "output"), 148, 190));
        auto* actions = add(review, row());
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        add(actions, button("取消", nullptr, nullptr, [review] { gtk_widget_set_visible(review, false); }));
        add(actions, button("确认回传", nullptr, nullptr, [&session, id, preview, review, open, status] {
            if (!session.share(id, preview))
                return;
            set(status, "已回传");
            style(status, "success");
            gtk_widget_set_visible(open, false);
            gtk_widget_set_visible(review, false);
        }, "primary"));
        gtk_widget_set_visible(review, true);
    }, "insert"));
}
} // namespace vtepilot::ui
