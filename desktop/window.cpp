#include "dock.hpp"
#include "logs.hpp"
#include "service_dialog.hpp"
#include "theme.hpp"
#include "transcript.hpp"
#include <fcntl.h>
#include <sys/stat.h>

namespace vtepilot::ui {
namespace {
void selected(Widget w, bool active) {
    if (bool(gtk_widget_has_css_class(w, "selected")) == active)
        return;
    if (active)
        style(w, "selected");
    else
        gtk_widget_remove_css_class(w, "selected");
}

Widget search_icon() {
    auto* overlay = gtk_overlay_new();
    auto* globe = style(gtk_drawing_area_new(), "globe");
    gtk_widget_set_size_request(globe, 16, 16);
    gtk_widget_set_valign(overlay, GTK_ALIGN_CENTER);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(globe),
        [](GtkDrawingArea* area, cairo_t* c, int width, int height, gpointer) {
            GdkRGBA color;
            gtk_widget_get_color(GTK_WIDGET(area), &color);
            gdk_cairo_set_source_rgba(c, &color);
            cairo_scale(c, width / 24., height / 24.);
            cairo_set_line_width(c, 2);
            cairo_arc(c, 12, 12, 10, 0, 2 * G_PI);
            cairo_save(c);
            cairo_translate(c, 12, 12);
            cairo_scale(c, .4, 1);
            cairo_new_sub_path(c);
            cairo_arc(c, 0, 0, 10, 0, 2 * G_PI);
            cairo_restore(c);
            cairo_move_to(c, 2, 12);
            cairo_line_to(c, 22, 12);
            cairo_stroke(c);
        },
        nullptr, nullptr);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), globe);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), style(icon("object-select-symbolic"), "web-check"));
    return overlay;
}

Widget mark(int size) {
    auto* w = gtk_drawing_area_new();
    gtk_widget_set_size_request(w, size, size);
    gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(w), [](GtkDrawingArea*, cairo_t* c, int width, int height, gpointer) {
        cairo_scale(c, width / 40., height / 40.);
        cairo_set_source_rgb(c, .235, .405, .985);
        cairo_move_to(c, 3, 13);
        cairo_curve_to(c, 3, 6, 8, 3, 15, 3);
        cairo_line_to(c, 25, 3);
        cairo_curve_to(c, 33, 3, 37, 8, 37, 15);
        cairo_line_to(c, 37, 22);
        cairo_curve_to(c, 37, 29, 32, 34, 25, 34);
        cairo_line_to(c, 16, 34);
        cairo_line_to(c, 7, 38);
        cairo_line_to(c, 8, 32);
        cairo_curve_to(c, 4, 30, 3, 27, 3, 23);
        cairo_close_path(c);
        cairo_fill(c);
        cairo_set_source_rgb(c, 1, 1, 1);
        cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(c, 3.1);
        cairo_move_to(c, 12, 13);
        cairo_line_to(c, 17, 18);
        cairo_line_to(c, 12, 23);
        cairo_move_to(c, 21, 23);
        cairo_line_to(c, 28, 23);
        cairo_stroke(c);
    }, nullptr, nullptr);
    return w;
}

string title_of(const Conversation& c) {
    if (!c.title.empty())
        return c.title;
    if (!c.draft.empty()) {
        auto summary = visible(c.draft);
        std::replace(summary.begin(), summary.end(), '\n', ' ');
        return "草稿 · " + crop(trim(summary), 40);
    }
    return c.history.latest() ? "终端会话" : "新会话";
}

string fold_case(const string& text) {
    char* result = g_utf8_casefold(text.c_str(), -1);
    string folded(result);
    g_free(result);
    return folded;
}

bool matches(const Conversation& c, const string& query) {
    if (query.empty() || fold_case(title_of(c)).find(query) != string::npos ||
        fold_case(c.draft).find(query) != string::npos)
        return true;
    for (const auto& m : c.history.messages()) {
        if (fold_case(m.text).find(query) != string::npos ||
            fold_case(field(m.result, "command")).find(query) != string::npos)
            return true;
    }
    return false;
}
} // namespace

class Window {
    Session session;
    Dock dock;
    ScreenEditor screen_editor;
    GMainLoop* loop = nullptr;
    Widget window, title, status, brand, sidebar, shade, sessions, search, toggle_side, terminal_button;
    Widget page, intro, starters, head_space, foot_space, tabs, all_tab, records_tab, empty_records;
    Widget timeline, feed, composer, hint, editor, send, placeholder, input_scroll;
    Widget live = nullptr, preview, stream, clipped;
    Transcript transcript_view;
    Widget controls, model_name, thinking, share_menu, share_label, pause, share_options, keep_collapsed,
        retry, folder, workspace_title;
    Widget web_toggle, settings_menu, model_menu, model_arrow;
    Widget review_button = nullptr;
    Status previous = Status::connecting;
    Millis until = 0, since = 0, painted = 0;
    uint64_t revision = 0;
    bool closing = false, logs_only = false, composing = false, sidebar_open = false;
    size_t rendered = 0, records = 0;

    void notify(const string& note) {
        until = note.empty() ? 0 : now() + 5500;
        set(hint, visible(note, false));
        gtk_widget_set_tooltip_text(hint, note.empty() ? nullptr : visible(note, false).c_str());
    }

    void draft(const string& text) {
        gtk_text_buffer_set_text(buffer(editor), text.c_str(), -1);
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer(editor), &end);
        gtk_text_buffer_place_cursor(buffer(editor), &end);
        gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(editor), gtk_text_buffer_get_insert(buffer(editor)));
        gtk_widget_grab_focus(editor);
    }

    void ask() {
        if (!composing && session.submit(contents(editor))) {
            draft("");
            notify("");
            filter(false);
        }
    }

    void suggest(const string& text) {
        if (!contents(editor).empty())
            return notify("输入框已有草稿，已为你保留");
        draft(text);
    }

    bool recall() {
        if (gtk_text_buffer_get_char_count(buffer(editor)) != 0)
            return false;
        const auto& messages = session.history().messages();
        for (auto it = messages.rbegin(); it != messages.rend(); ++it)
            if (it->type == Message::user) {
                draft(it->text);
                return true;
            }
        return false;
    }

    void quote(const string& text) {
        auto value = contents(editor);
        if (!value.empty())
            value += "\n\n";
        for (auto& line : split(text, '\n'))
            value += "> " + line + "\n";
        if (value.size() + 1 > max_prompt)
            return notify("引用太长，请选中需要的段落复制");
        draft(value + "\n");
    }

    void update_layout() {
        const bool use_terminal_bar = dock.terminal_only();
        gtk_widget_set_visible(page, !dock.maximized());
        gtk_widget_set_visible(gtk_window_get_titlebar(GTK_WINDOW(window)), !use_terminal_bar);
        dock.set_titlebar(use_terminal_bar);
        gtk_widget_set_visible(sidebar, sidebar_open && !use_terminal_bar);
        gtk_widget_set_visible(brand, sidebar_open);
        selected(toggle_side, sidebar_open);
        gtk_widget_set_tooltip_text(toggle_side, sidebar_open ? "收起侧栏   Ctrl+B" : "显示侧栏   Ctrl+B");
    }

    void side(bool open) {
        sidebar_open = open;
        update_layout();
    }

    void dismiss_overlay() {
        if (gtk_widget_get_mapped(shade))
            side(false);
    }

    void switch_to(const string& id) {
        if ((id == session.current().id && session.current().available()) ||
            (id.empty() && !session.history().latest() && contents(editor).empty() &&
             session.current().title.empty() && !session.owns_task(session.current()))) {
            dismiss_overlay();
            dock.restore();
            gtk_widget_grab_focus(editor);
            return;
        }
        if (session.activate(id, contents(editor)))
            restore_chat();
    }

    void restore_chat() {
        dismiss_overlay();
        cancel_review();
        dock.restore();
        notify("");
        gtk_editable_set_text(GTK_EDITABLE(search), "");
        draft(std::exchange(session.current().draft, {}));
        rebuild();
    }

    void listing() {
        session.relist = false;
        clear(sessions);
        string query = fold_case(gtk_editable_get_text(GTK_EDITABLE(search)));
        for (auto& c : session.chats) {
            if (!matches(c, query))
                continue;
            const auto title_text = title_of(c);
            auto* entry = add(sessions, button(nullptr, nullptr, title_text.c_str(),
                [this, id = c.id] { switch_to(id); }, "session"));
            auto* bar = row(9);
            if (&c == session.restoring())
                gtk_spinner_start(GTK_SPINNER(add(bar, gtk_spinner_new())));
            else
                add(bar, icon(c.draft.empty() ? "chat-message-new-symbolic" : "document-edit-symbolic"));
            auto* name = add(bar, grow(limit(label(title_text))));
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(name), 12);
            const auto* last = c.history.latest();
            auto stamp = last && c.available() ? last->time : c.stamp;
            if (stamp.size() > 10)
                stamp = stamp.substr(5, 5);
            if (!stamp.empty())
                add(bar, label(stamp, "time"));
            gtk_button_set_child(GTK_BUTTON(entry), bar);
            selected(entry, &c == &session.current());
        }
        if (!gtk_widget_get_first_child(sessions))
            add(sessions, label("没有匹配的会话", "muted"));
        if (session.loading_list)
            add(sessions, label("正在载入会话…", "muted"));
        else if (session.list_offset > 0 || session.list_failed)
            add(sessions, button(session.list_failed ? "加载失败，重试" : "加载更多会话",
                                 session.list_failed ? "view-refresh-symbolic" : "go-down-symbolic", nullptr,
                                 [this] { session.load_more(); }));
        set(title, title_of(session.current()));
    }

    void navigation() {
        sidebar = column(12, "sidebar");
        gtk_widget_set_size_request(sidebar, 234, -1);
        auto* actions = add(sidebar, column(7, "nav-actions"));
        add(actions, button("新会话", "list-add-symbolic", "新建会话   Ctrl+N",
            [this] { switch_to(""); }, "new-chat"));
        search = add(actions, style(gtk_search_entry_new(), "lookup"));
        g_object_set(search, "placeholder-text", "搜索会话", nullptr);
        gtk_editable_set_width_chars(GTK_EDITABLE(search), 8);
        g_signal_connect(search, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer data) {
            static_cast<Window*>(data)->listing();
        }), this);
        on_action(search, "stop-search", [this] {
            gtk_editable_set_text(GTK_EDITABLE(search), "");
            dismiss_overlay();
            gtk_widget_grab_focus(editor);
        });
        on_action(search, "activate", [this] {
            const auto query = fold_case(gtk_editable_get_text(GTK_EDITABLE(search)));
            for (const auto& chat : session.chats)
                if (matches(chat, query)) {
                    const string id = chat.id;
                    gtk_editable_set_text(GTK_EDITABLE(search), "");
                    switch_to(id);
                    break;
                }
        });
        add(sidebar, label("最近会话", "nav-caption"));
        sessions = column(3, "nav-list");
        auto* scroller = add(sidebar, scroll(sessions, 50, 0));
        gtk_widget_set_vexpand(scroller, true);
        auto* workspace = add(sidebar, row(10, "workspace"));
        add(workspace, style(icon("folder-symbolic"), "workspace-icon"));
        auto* names = add(workspace, grow(column(1)));
        workspace_title = add(names, limit(label("本机工作区", "workspace-title")));
        gtk_label_set_max_width_chars(GTK_LABEL(workspace_title), 16);
        folder = add(names, limit(label("", "muted")));
        gtk_label_set_max_width_chars(GTK_LABEL(folder), 14);
        gtk_widget_set_tooltip_text(workspace, "每个会话记住上次使用的终端");
    }

    void reconnect() {
        try {
            if (session.backend->status() == Status::busy)
                session.stop();
            else
                session.reconnect();
            if (session.backend->status() == Status::connecting)
                rebuild();
            gtk_widget_grab_focus(editor);
        } catch (const std::exception& e) {
            notify(e.what());
        }
    }

    void toggle_terminal() {
        dock.toggle();
        if (!dock.open())
            gtk_widget_grab_focus(editor);
    }

    void chat_options(Widget head) {
        auto* toggle = add(head, style(gtk_menu_button_new(), "chat-options"));
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(toggle), "view-more-symbolic");
        gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(toggle, "更多选项 · 重命名、下载或移除会话");
        auto* menu = gtk_popover_new();
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(toggle), menu);
        auto* items = column(9, "choices");
        gtk_popover_set_child(GTK_POPOVER(menu), items);
        add(items, label("会话名称", "muted"));
        auto* name_row = add(items, row(6));
        auto* name = add(name_row, grow(gtk_entry_new()));
        gtk_editable_set_width_chars(GTK_EDITABLE(name), 24);
        gtk_entry_set_max_length(GTK_ENTRY(name), 80);
        auto rename = [this, name, menu] {
            auto value = trim(visible(gtk_editable_get_text(GTK_EDITABLE(name)), false));
            if (value.empty())
                return;
            session.rename(value);
            listing();
            gtk_popover_popdown(GTK_POPOVER(menu));
            gtk_widget_grab_focus(editor);
        };
        add(name_row, button("保存", nullptr, nullptr, rename, "insert"));
        on_action(name, "activate", rename);
        add(items, button("下载会话", "document-save-symbolic", "导出当前会话为 Markdown", [this, menu] {
                gtk_popover_popdown(GTK_POPOVER(menu));
                try {
                    notify("笔记已保存到 " + session.history().export_notes());
                } catch (const std::exception& e) {
                    notify(e.what());
                }
            }));
        add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        auto* confirm = add(items, column(6));
        add(confirm, label("移除本窗口的记录和草稿？后端数据将保留。", "muted"));
        add(confirm, button("确认移除", nullptr, nullptr, [this, menu] {
            gtk_popover_popdown(GTK_POPOVER(menu));
            if (session.forget_current())
                restore_chat();
        }, "remove"));
        auto* remove = add(items, button("从窗口移除", "user-trash-symbolic", nullptr, {}, "remove"));
        on_action(remove, "clicked", [confirm, remove] {
            gtk_widget_set_visible(remove, false);
            gtk_widget_set_visible(confirm, true);
        });
        on_action(menu, "show", [this, name, remove, confirm] {
            gtk_widget_set_visible(remove, true);
            gtk_widget_set_visible(confirm, false);
            gtk_editable_set_text(GTK_EDITABLE(name), title_of(session.current()).c_str());
            gtk_editable_select_region(GTK_EDITABLE(name), 0, -1);
            gtk_widget_grab_focus(name);
        });
    }

    void apply_service(Services& book, bool quote) {
        const string next = quote ? session.history().with_recent_dialog(contents(editor)) : "";
        session.apply_services(book);
        cancel_review();
        share_caption();
        rebuild();
        refresh();
        if (quote)
            draft(next);
        else
            gtk_widget_grab_focus(editor);
        const string name = book.items[book.active].name;
        notify(quote ? "已切换到 " + name + " · 请检查草稿中的引用后再发送"
                     : "正在连接 " + name + " · " + session.settings.model);
    }

    void model_services() {
        cancel_review();
        try {
            ServiceDialog::open(window, session.settings,
                                [this](Services& services) { apply_service(services, false); });
        } catch (const std::exception& e) {
            notify(e.what());
        }
    }

    void switch_service(size_t index, bool quote = false, std::optional<string> expected = {}) {
        try {
            Services book(session.settings);
            if (index >= book.items.size() || (expected && book.items[index].id != *expected))
                return notify("服务列表已变化或没有对应服务，请打开模型菜单选择");
            book.active = index;
            if (book.items[index].id == session.settings.service_id &&
                session.backend->status() != Status::failed)
                return;
            apply_service(book, quote);
        } catch (const std::exception& e) {
            notify(e.what());
        }
    }

    void service_options(Widget box, Widget menu) {
        clear(box);
        try {
            Services book(session.settings);
            if (book.items.size() < 2)
                return;
            add(box, label("切换服务", "muted"));
            auto* choices = column(2);
            gtk_widget_set_size_request(add(box, scroll(choices, 0, 188)), 340, -1);
            auto* quote = add(box, gtk_check_button_new_with_label("将最近问答引用到草稿"));
            gtk_widget_set_tooltip_text(quote, "最多引用最近 6 条问答，跳过终端记录。确认发送前可编辑。");
            gtk_widget_set_visible(quote, session.history().latest() != nullptr);
            for (size_t n = 1; n <= book.items.size(); ++n) {
                const size_t i = n % book.items.size();
                const auto& entry = book.items[i];
                const bool current = session.settings.service_id == entry.id;
                auto* choice = add(choices, button(
                                                nullptr, nullptr, entry.endpoint.c_str(),
                                                [this, menu, quote, i, id = entry.id] {
                                                    const bool include =
                                                        gtk_check_button_get_active(GTK_CHECK_BUTTON(quote));
                                                    gtk_popover_popdown(GTK_POPOVER(menu));
                                                    switch_service(i, include, id);
                                                },
                                                "service-choice"));
                auto* line = row(10);
                auto* name_label = add(line, limit(label(entry.name, "option-name")));
                gtk_label_set_max_width_chars(GTK_LABEL(name_label), 15);
                auto* model_label = add(
                    line, grow(limit(label(current ? session.backend->choice.model : entry.model, "muted"))));
                gtk_label_set_max_width_chars(GTK_LABEL(model_label), 24);
                if (current) {
                    selected(choice, true);
                    add(line, icon("object-select-symbolic"));
                }
                if (i <= 9)
                    add(line, label("Ctrl+" + std::to_string(i), "muted"));
                gtk_button_set_child(GTK_BUTTON(choice), line);
            }
            add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        } catch (const std::exception& e) {
            add(box, limit(label(e.what(), "warning")));
        }
    }

    Widget service_button(Widget menu) {
        return button(
            "模型服务设置", "preferences-system-symbolic", "添加或切换服务   Ctrl+,",
            [this, menu] {
                gtk_popover_popdown(GTK_POPOVER(menu));
                model_services();
            },
            "insert");
    }

    void session_settings(Widget head) {
        settings_menu = add(head, style(gtk_menu_button_new(), "chat-options"));
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(settings_menu), "emblem-system-symbolic");
        gtk_widget_set_valign(settings_menu, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(settings_menu, "模型服务与会话设置   Ctrl+,");
        auto* menu = gtk_popover_new();
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(settings_menu), menu);
        auto* items = column(9, "choices");
        gtk_popover_set_child(GTK_POPOVER(menu), items);
        on_action(menu, "show", [this, menu, items] {
            clear(items);
            const auto& b = *session.backend;
            add(items, service_button(menu));
            add(items, limit(label(session.settings.service_name.empty() ? "启动配置"
                                                                         : session.settings.service_name,
                                   "option-name")));
            add(items, limit(label(session.settings.endpoint, "muted")));
            if (!session.ready() || (!b.can_limit && !b.can_compact))
                return;
            add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
            add(items, label("会话设置", "option-name"));
            add(items, label("上下文窗口 " + std::to_string(b.current_model().context) + " tokens", "muted"));
            if (b.can_limit) {
                add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
                auto* enabled = add(items, gtk_check_button_new_with_label("限制单次输出"));
                auto* line = add(items, row(7));
                int cap = b.current_model().limit_ceiling();
                auto* input = add(line, gtk_spin_button_new_with_range(1, std::max(1, cap), 1));
                gtk_spin_button_set_value(GTK_SPIN_BUTTON(input),
                                          b.choice.max_tokens ? b.choice.max_tokens : std::min(2048, cap));
                gtk_check_button_set_active(GTK_CHECK_BUTTON(enabled), b.choice.max_tokens > 0);
                gtk_widget_set_sensitive(enabled, cap > 0);
                g_object_bind_property(enabled, "active", input, "sensitive", G_BINDING_SYNC_CREATE);
                add(line, grow(label("tokens", "muted")));
                add(line, button(
                              "应用", nullptr, nullptr,
                              [this, menu, enabled, input] {
                                  gtk_spin_button_update(GTK_SPIN_BUTTON(input));
                                  int value = gtk_check_button_get_active(GTK_CHECK_BUTTON(enabled))
                                                  ? gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(input))
                                                  : 0;
                                  if (!session.limit_output(value))
                                      notify("暂时无法设置输出上限");
                                  gtk_popover_popdown(GTK_POPOVER(menu));
                                  gtk_widget_grab_focus(editor);
                              },
                              "insert"));
                add(items,
                    label(cap ? "关闭时由模型服务决定回复长度。" : "当前模型的上下文窗口过小。", "muted"));
            }
            if (b.can_compact) {
                add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
                add(items, label("用当前服务总结较早的对话，保留聊天原文。", "muted"));
                auto* compact = add(items, button(
                                               "压缩上下文", nullptr, nullptr,
                                               [this, menu] {
                                                   if (!session.compact())
                                                       notify("当前会话暂时无法压缩");
                                                   gtk_popover_popdown(GTK_POPOVER(menu));
                                                   gtk_widget_grab_focus(editor);
                                               },
                                               "insert"));
                gtk_widget_set_sensitive(compact, session.current().link == Conversation::live &&
                                                      session.history().latest());
            }
        });
    }

    void header() {
        auto* handle = gtk_window_handle_new();
        gtk_window_set_titlebar(GTK_WINDOW(window), handle);
        auto* bar = row(0);
        brand = row(9, "brand");
        add(brand, mark(28));
        add(brand, grow(label("vtepilot", "appname")));
        add(brand, button(nullptr, "sidebar-show-symbolic", "收起侧栏   Ctrl+B", [this] { side(false); }));
        toggle_side = button(nullptr, "sidebar-show-symbolic", nullptr, [this] { side(!sidebar_open); });
        gtk_widget_set_margin_start(toggle_side, 17);
        auto* top = style(SidebarRow{bar, brand, toggle_side}.build(), "top");
        gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), screen_editor.cover(top));
        auto* head = add(bar, grow(row(7, "head")));
        add(head, button(nullptr, "chat-message-new-symbolic", "新建会话   Ctrl+N", [this] { switch_to(""); }));
        title = add(head, grow(limit(label("新会话", "title"))));
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        status = add(head, limit(label("", "muted")));
        retry = add(
            head, button("重连", "view-refresh-symbolic", "重启助手并尝试恢复会话", [this] { reconnect(); }));
        terminal_button = add(head, button(nullptr, "utilities-terminal-symbolic", "显示或隐藏终端   Ctrl+`",
                                           [this] { toggle_terminal(); }));
        auto* terminal_mode = add(head, button(nullptr, "zoom-fit-best-symbolic",
                                               "进入终端模式，最大化终端并隐藏应用标题栏和侧栏",
                                               [this] { dock.enter_terminal_mode(); }));
        gtk_accessible_update_property(GTK_ACCESSIBLE(terminal_mode), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "终端模式", -1);
        gtk_widget_set_focus_on_click(terminal_mode, false);
        session_settings(head);
        chat_options(head);
        add(bar, gtk_window_controls_new(GTK_PACK_END));
    }

    void welcome() {
        head_space = add(page, column());
        gtk_widget_set_vexpand(head_space, true);
        intro = add(page, row(12, "welcome"));
        gtk_widget_set_halign(intro, GTK_ALIGN_CENTER);
        add(intro, mark(40));
        add(intro, label("有什么可以帮你？", "welcome-title"));
    }

    void shortcuts() {
        starters = add(page, row(9, "prompts"));
        gtk_widget_set_halign(starters, GTK_ALIGN_CENTER);
        add(starters, button("检查磁盘空间", "drive-harddisk-symbolic", nullptr, [this] {
            suggest("怎么检查根分区还剩多少磁盘空间？");
        }, "chip"));
        add(starters, button("编译项目", "folder-symbolic", nullptr, [this] {
            suggest("我刚下载了一个 GitHub 项目，应该怎么编译？");
        }, "chip"));
        add(starters, button("分析日志", "text-x-generic-symbolic", nullptr, [this] {
            suggest("怎样查看和搜索一份长日志？");
        }, "chip"));
        foot_space = add(page, column());
        gtk_widget_set_vexpand(foot_space, true);
    }

    void transcript() {
        tabs = add(page, row(17, "tabs"));
        all_tab = add(tabs, button("对话", nullptr, nullptr, [this] { filter(false); }, "tab"));
        records_tab = add(tabs, button("执行记录", nullptr, nullptr, [this] { filter(true); }, "tab"));
        auto* sheet = column(16);
        feed = add(sheet, column(18, "transcript"));
        empty_records = add(sheet, label("暂无执行记录", "muted"));
        gtk_widget_set_halign(empty_records, GTK_ALIGN_CENTER);
        timeline = add(page, transcript_view.build(window, sheet, tabs));
        gtk_widget_set_vexpand(timeline, true);
    }

    void show_page() {
        const bool started = rendered > 0;
        for (auto* w : {intro, starters, head_space, foot_space})
            gtk_widget_set_visible(w, !started);
        gtk_widget_set_visible(tabs, started);
        gtk_widget_set_visible(timeline, started);
        gtk_widget_set_visible(empty_records, logs_only && !records);
        string caption = "执行记录";
        if (records)
            caption += "  " + std::to_string(records);
        gtk_button_set_label(GTK_BUTTON(records_tab), caption.c_str());
    }

    void filter(bool logs) {
        logs_only = logs;
        selected(all_tab, !logs);
        selected(records_tab, logs);
        for (auto* w = gtk_widget_get_first_child(feed); w; w = gtk_widget_get_next_sibling(w))
            gtk_widget_set_visible(w, !logs || gtk_widget_has_css_class(w, "execution"));
        show_page();
        transcript_view.to_bottom();
    }

    void cancel_review() {
        session.cancel();
        if (review_button) {
            gtk_button_set_label(GTK_BUTTON(review_button), "终端执行");
            gtk_widget_remove_css_class(review_button, "armed");
            g_clear_object(&review_button);
        }
    }

    void command_buttons(Widget bar, int id, const string& code) {
        add(bar, button("仅填入", "document-edit-symbolic", "填入后可编辑，按回车执行", [this, id, code] {
            cancel_review();
            dock.request(id, code, Intent::edit);
        }));
        auto* run = add(bar, button("终端执行", nullptr, nullptr, {}, "insert"));
        on_action(run, "clicked", [this, run, id, code] {
            if (review_button != run)
                cancel_review();
            dock.request(id, code, Intent::run);
            if (session.confirming() != id) {
                cancel_review();
                return;
            }
            gtk_widget_grab_focus(run);
            g_set_object(&review_button, run);
            const auto& dest = session.terminal().ssh;
            gtk_button_set_label(GTK_BUTTON(run), dest.empty() ? "确认执行" : "确认远程执行");
            style(run, "armed");
        });
        g_signal_connect(run, "notify::has-focus", G_CALLBACK(+[](Widget w, GParamSpec*, gpointer data) {
            auto* self = static_cast<Window*>(data);
            if (self->review_button == w && !gtk_widget_has_focus(w))
                self->cancel_review();
        }), this);
    }

    void append(const Message& m, bool replay = false) {
        const bool log = m.type == Message::record;
        ++rendered;
        records += log;
        // History owns the message and byte limits. Drop the corresponding
        // rows here so the view never retains an expired command card.
        while (rendered > session.history().messages().size()) {
            auto* first = gtk_widget_get_first_child(feed);
            if (gtk_widget_has_css_class(first, "execution"))
                --records;
            gtk_box_remove(GTK_BOX(feed), first);
            --rendered;
        }
        // Complete the live turn in place so focus, selection and nested scroll
        // positions survive the transition from preview to final Markdown.
        const bool finish = live && m.type == Message::agent;
        auto* box = finish ? std::exchange(live, nullptr) : column(6, log ? "execution" : "turn");
        if (finish) {
            gtk_box_remove(GTK_BOX(box), stream);
            gtk_box_remove(GTK_BOX(box), clipped);
        } else if (live)
            gtk_box_insert_child_after(GTK_BOX(feed), box, gtk_widget_get_prev_sibling(live));
        else
            add(feed, box);
        gtk_widget_set_visible(box, !logs_only || log);
        if (log) {
            record(box, session, m);
        } else if (m.type == Message::notice) {
            add(box, prose(m.text, "notice"));
        } else {
            const bool user = m.type == Message::user;
            if (user) {
                gtk_widget_set_halign(box, GTK_ALIGN_END);
                auto* bubble = add(box, markup_prose(web_markup(m.text), "question"));
                gtk_label_set_max_width_chars(GTK_LABEL(bubble), 54);
            } else {
                auto* body = finish ? preview : add(box, column(10, "reply"));
                if (m.incomplete)
                    document(body, m.doc, {});
                else
                    document(body, m.doc, [this](Widget bar, int id, const string& code) {
                        command_buttons(bar, id, code);
                    });
                if (!m.sources.empty()) {
                    auto caption = "检索来源 · " + std::to_string(m.sources.size());
                    auto* expander = add(box, style(gtk_expander_new(caption.c_str()), "muted"));
                    auto* links = column(5);
                    for (const auto& url : m.sources) {
                        if (!m.incomplete && valid_web_url(url))
                            add(links, markup_prose(url_markup(url), "muted"));
                        else
                            add(links, prose(url, "muted"));
                    }
                    gtk_expander_set_child(GTK_EXPANDER(expander), links);
                }
            }
            auto* actions = add(box, row(4, "message-actions"));
            gtk_widget_set_halign(actions, user ? GTK_ALIGN_END : GTK_ALIGN_START);
            if (user)
                add(actions, label(m.time, "time"));
            add(actions, button(nullptr, "edit-copy-symbolic", user ? "复制问题" : "复制 Markdown 原文",
                [this, text = m.text] {
                    gdk_clipboard_set_text(gtk_widget_get_clipboard(window), text.c_str());
                    notify("已复制");
                }));
            if (user) {
                add(actions, button(nullptr, "document-edit-symbolic", "将问题放回输入框", [this, text = m.text] {
                    if (!contents(editor).empty())
                        return notify("请先处理输入框里的草稿");
                    draft(text);
                }));
            } else {
                add(actions, button(nullptr, "mail-reply-sender-symbolic", "引用到输入框",
                                    [this, text = m.text] { quote(text); }));
                add(actions, label(m.time, "time"));
            }
        }
        if (!replay) {
            show_page();
            listing();
        }
    }

    void rebuild() {
        live = nullptr;
        clear(feed);
        rendered = records = 0;
        for (const auto& m : session.history().messages())
            append(m, true);
        filter(false);
        listing();
    }

    void import_file(GFile* file) {
        char* path = g_file_get_path(file);
        if (!path)
            return notify("请选择本地文本文件");
        string name(path);
        g_free(path);
        Fd fd(open(name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        struct stat meta{};
        if (!fd || fstat(fd.n, &meta) || !S_ISREG(meta.st_mode))
            return notify("无法读取该文本文件");
        string data(max_prompt + 1, 0);
        size_t n = 0;
        while (n < data.size()) {
            ssize_t count = read(fd.n, data.data() + n, data.size() - n);
            if (count < 0)
                return notify("读取文件失败");
            if (!count) break;
            n += count;
        }
        data.resize(n);
        if (n > max_prompt)
            return notify("文本超过 32 KiB，请分开发送");
        if (!n || !g_utf8_validate(data.c_str(), n, nullptr))
            return notify("请选择非空 UTF-8 文本文件");
        auto text = contents(editor);
        text += (text.empty() ? "" : "\n\n") + visible(fs::path(name).filename().string(), false) + "\n" + data;
        if (text.size() > max_prompt)
            return notify("加上文件内容超过 32 KiB，请分开发送");
        draft(text);
        notify("文本已加入草稿，请检查后再发送");
    }

    void attach_text() {
        auto* dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "将文本文件加入草稿");
        gtk_file_dialog_open(dialog, GTK_WINDOW(window), nullptr, [](GObject* obj, GAsyncResult* result, gpointer data) {
            auto* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(obj), result, nullptr);
            if (file) {
                static_cast<Window*>(data)->import_file(file);
                g_object_unref(file);
            }
        }, this);
        g_object_unref(dialog);
    }

    void share_caption() {
        set(share_label, session.history().paused                ? "已暂停采集"
                         : session.sharing() == Sharing::manual  ? "手动回传"
                         : session.sharing() == Sharing::trusted ? "完全信任"
                         : session.sharing() == Sharing::all     ? "自动回传全部"
                                                                 : "自动回传建议");
        if (!session.history().paused && session.sharing() == Sharing::trusted)
            style(share_label, "warning");
        else
            gtk_widget_remove_css_class(share_label, "warning");
        gtk_button_set_label(GTK_BUTTON(pause), session.history().paused ? "恢复采集" : "暂停采集");
        gtk_widget_set_sensitive(share_options, !session.history().paused);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(keep_collapsed), session.keep_collapsed());
        gtk_widget_set_sensitive(keep_collapsed, session.can_keep_collapsed());
        gtk_widget_set_tooltip_text(keep_collapsed,
                                    session.can_keep_collapsed()
                                        ? "确认执行时不展开已收起的终端。“仅填入”仍会打开终端。"
                                        : "选择“自动回传全部”或“完全信任”后可用");
    }

    void sharing_options() {
        share_menu = add(controls, style(gtk_menu_button_new(), "chooser"));
        gtk_menu_button_set_direction(GTK_MENU_BUTTON(share_menu), GTK_ARROW_UP);
        auto* bar = row(5);
        add(bar, icon("emblem-synchronizing-symbolic"));
        share_label = add(bar, label(""));
        add(bar, icon("pan-down-symbolic"));
        gtk_menu_button_set_child(GTK_MENU_BUTTON(share_menu), bar);
        auto* menu = gtk_popover_new();
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(share_menu), menu);
        auto* items = column(4, "choices");
        gtk_popover_set_child(GTK_POPOVER(menu), items);
        add(items, label("终端结果回传", "muted"));
        share_options = add(items, column(3));
        auto choice = [&](Sharing mode, const char* name, const char* details) {
            auto* w = add(share_options, button(nullptr, nullptr, nullptr, [this, mode, details, menu] {
                session.sharing(mode);
                share_caption();
                gtk_popover_popdown(GTK_POPOVER(menu));
                notify(details);
            }, "option"));
            auto* lines = column(3);
            add(lines, label(name, "option-name"));
            add(lines, label(details, "muted"));
            gtk_button_set_child(GTK_BUTTON(w), lines);
        };
        choice(Sharing::manual, "手动预览", "逐条检查并确认要发送的内容");
        choice(Sharing::suggestions, "自动回传建议", "原样执行的建议免预览，包括带风险提示的命令");
        choice(Sharing::all, "自动回传全部", "包括手输和修改过的命令，敏感或交互内容仍需确认");
        choice(Sharing::trusted, "完全信任", "跳过检查，密码、密钥和交互输出也会自动回传");
        g_signal_connect(menu, "show", G_CALLBACK(+[](GtkPopover*, gpointer data) {
            auto* self = static_cast<Window*>(data);
            int i = 0;
            for (auto* w = gtk_widget_get_first_child(self->share_options); w; w = gtk_widget_get_next_sibling(w))
                selected(w, i++ == static_cast<int>(self->session.sharing()));
        }), this);
        add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        pause = add(items, button("暂停采集", nullptr, "暂停记录终端命令、输出和目录上下文", [this, menu] {
            try {
                session.pause();
                share_caption();
                gtk_popover_popdown(GTK_POPOVER(menu));
            } catch (const std::exception& e) { notify(e.what()); }
        }));
        keep_collapsed = add(controls, style(gtk_toggle_button_new_with_label("保持收起"), "keep-collapsed"));
        gtk_widget_set_valign(keep_collapsed, GTK_ALIGN_CENTER);
        on_action(keep_collapsed, "toggled", [this] {
            session.keep_collapsed(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(keep_collapsed)));
        });
        share_caption();
    }

    void model_options() {
        model_menu = add(controls, grow(style(gtk_menu_button_new(), "model-menu")));
        gtk_widget_set_halign(model_menu, GTK_ALIGN_END);
        gtk_widget_set_valign(model_menu, GTK_ALIGN_CENTER);
        gtk_menu_button_set_direction(GTK_MENU_BUTTON(model_menu), GTK_ARROW_UP);
        auto* bar = row(3);
        model_name = add(bar, limit(label(session.settings.model, "model")));
        model_arrow = add(bar, icon("pan-down-symbolic"));
        gtk_menu_button_set_child(GTK_MENU_BUTTON(model_menu), bar);
        auto* menu = gtk_popover_new();
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(model_menu), menu);
        auto* items = column(5, "choices");
        gtk_popover_set_child(GTK_POPOVER(menu), items);
        auto* services = add(items, column(5));
        add(items, label("当前服务的模型", "muted"));
        auto* models = column(3);
        add(items, scroll(models, 0, 165));
        add(items, service_button(menu));
        on_action(menu, "show", [this, models, menu, services] {
            service_options(services, menu);
            clear(models);
            const auto& b = *session.backend;
            for (const auto& m : b.models) {
                auto* option = add(models, button(
                                               nullptr, nullptr, m.id.c_str(),
                                               [this, menu, id = m.id] {
                                                   session.choose_model(id);
                                                   gtk_popover_popdown(GTK_POPOVER(menu));
                                                   gtk_widget_grab_focus(editor);
                                               },
                                               "option"));
                gtk_widget_set_sensitive(option, session.ready());
                auto* line = row(12);
                auto* info = add(line, grow(column(3)));
                add(info, limit(label(m.id, "option-name")));
                string details = "上下文 " + std::to_string(m.context) + " tokens";
                if (m.efforts.size() > 1)
                    details += " · 可切换思考";
                if (m.tools)
                    details += " · 工具";
                add(info, label(details, "muted"));
                if (m.id == b.choice.model) {
                    selected(option, true);
                    add(line, icon("object-select-symbolic"));
                }
                gtk_button_set_child(GTK_BUTTON(option), line);
            }
        });
    }

    void change_effort() {
        auto& b = *session.backend;
        const auto& levels = b.current_model().efforts;
        if (!session.ready() || levels.size() < 2)
            return;
        auto it = std::find(levels.begin(), levels.end(), b.choice.effort);
        if (it == levels.end() || ++it == levels.end())
            it = levels.begin();
        if (!b.select_effort(*it))
            notify("当前模型无法切换思考模式");
        gtk_widget_grab_focus(editor);
    }

    void search_button() {
        web_toggle = add(controls, style(gtk_toggle_button_new(), "web-toggle"));
        gtk_widget_set_valign(web_toggle, GTK_ALIGN_CENTER);
        auto* content = row(5);
        add(content, search_icon());
        add(content, label("联网搜索"));
        gtk_button_set_child(GTK_BUTTON(web_toggle), content);
        gtk_accessible_update_property(GTK_ACCESSIBLE(web_toggle), GTK_ACCESSIBLE_PROPERTY_LABEL, "联网搜索",
                                       -1);
        gtk_widget_set_tooltip_text(web_toggle, "允许模型在本会话中按需发送搜索词，可能产生费用");
        on_action(web_toggle, "toggled", [this] {
            const bool enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(web_toggle));
            if (session.current().search_enabled == enabled)
                return;
            session.current().search_enabled = enabled;
            notify("");
            gtk_widget_grab_focus(editor);
        });
    }

    void composer_area() {
        composer = column(9, "composer");
        add(page, centered(composer));
        auto* card = add(composer, column(12, "field"));
        auto* overlay = add(card, gtk_overlay_new());
        editor = text_view("", true);
        auto* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
        g_signal_connect(drop, "drop", G_CALLBACK(+[](GtkDropTarget*, const GValue* value, double, double,
                                                     gpointer data) -> gboolean {
            auto* list = static_cast<GdkFileList*>(g_value_get_boxed(value));
            auto* files = gdk_file_list_get_files(list);
            auto* self = static_cast<Window*>(data);
            if (!files || files->next)
                self->notify("请一次添加一个文本文件");
            else
                self->import_file(G_FILE(files->data));
            return true;
        }), this);
        gtk_widget_add_controller(card, GTK_EVENT_CONTROLLER(drop));
        input_scroll = scroll(editor, 46, 130);
        gtk_overlay_set_child(GTK_OVERLAY(overlay), input_scroll);
        placeholder = label("输入消息，或添加文本文件…", "placeholder");
        gtk_widget_set_can_target(placeholder, false);
        gtk_widget_set_valign(placeholder, GTK_ALIGN_START);
        gtk_label_set_yalign(GTK_LABEL(placeholder), 0);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), placeholder);
        controls = add(card, row(7, "toolbar-row"));
        add(controls, button(nullptr, "list-add-symbolic", "将本地文本文件加入草稿",
                             [this] { attach_text(); }, "attach"));
        sharing_options();
        model_options();
        thinking = add(controls, button("深度思考", nullptr, "切换当前会话的思考模式，从下一条消息生效",
                                        [this] { change_effort(); }, "thinking"));
        search_button();
        send = add(controls, button(nullptr, "go-up-symbolic", "发送消息   Enter", [this] {
            if (session.backend->status() == Status::busy)
                reconnect();
            else
                ask();
        }, "send"));
        hint = add(composer, limit(label("", "hint")));
        gtk_label_set_xalign(GTK_LABEL(hint), .5);
        g_signal_connect(buffer(editor), "changed", G_CALLBACK(+[](GtkTextBuffer* buf, gpointer data) {
            auto* self = static_cast<Window*>(data);
            gtk_widget_set_visible(self->placeholder, gtk_text_buffer_get_char_count(buf) == 0);
            int lines = std::min(gtk_text_buffer_get_line_count(buf), 6);
            gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->input_scroll),
                                                       std::clamp(lines * 22, 46, 130));
        }), this);
        g_signal_connect(editor, "preedit-changed", G_CALLBACK(+[](GtkTextView* view, const char* input, gpointer data) {
            auto* self = static_cast<Window*>(data);
            self->composing = input && *input;
            gtk_widget_set_visible(self->placeholder, !self->composing &&
                                   !gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(view)));
        }), this);
        auto* keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint,
                                                            GdkModifierType mods, gpointer data) -> gboolean {
            auto* self = static_cast<Window*>(data);
            if (key == GDK_KEY_Up && !self->composing && !(mods & (GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_CONTROL_MASK)))
                return self->recall();
            if (self->composing || (mods & (GDK_SHIFT_MASK | GDK_ALT_MASK)) ||
                (key != GDK_KEY_Return && key != GDK_KEY_KP_Enter))
                return false;
            self->ask();
            return true;
        }), this);
        gtk_widget_add_controller(editor, keys);
    }

    void update_controls() {
        auto& b = *session.backend;
        const bool busy = b.status() == Status::busy;
        const auto& model = b.current_model();
        const auto& service = session.settings.service_name;
        set(model_name, b.changing && b.changing->model != model.id ? "正在切换…"
                        : service.empty() || service == model.id    ? model.id
                                                                    : service + " · " + model.id);
        string info = "切换服务与模型   Ctrl+M\n" + session.settings.endpoint + "\n" + model.id +
                      "\n上下文 " + std::to_string(model.context) + " tokens";
        if (b.choice.max_tokens)
            info += " · 单次输出上限 " + std::to_string(b.choice.max_tokens) + " tokens";
        const auto* tip = gtk_widget_get_tooltip_text(model_menu);
        if (!tip || info != tip)
            gtk_widget_set_tooltip_text(model_menu, info.c_str());
        const bool pending = b.changing && b.changing->effort != b.choice.effort;
        bool active = !b.choice.effort.empty() && b.choice.effort != "off";
        gtk_widget_set_visible(thinking, model.efforts.size() >= 2);
        gtk_widget_set_sensitive(thinking, session.ready());
        string caption = pending ? "正在切换…" : active ? "✓ 深度思考" : "深度思考";
        if (!pending && model.efforts.size() > 2)
            caption += " · " + b.choice.effort;
        if (caption != gtk_button_get_label(GTK_BUTTON(thinking)))
            gtk_button_set_label(GTK_BUTTON(thinking), caption.c_str());
        selected(thinking, active);
        gtk_widget_set_visible(web_toggle, b.can_search && model.tools);
        gtk_widget_set_sensitive(web_toggle, session.ready());
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(web_toggle), session.current().search_enabled);
        selected(terminal_button, dock.open());
        gtk_widget_set_sensitive(send, busy ? !b.cancelling :
            session.ready() && !composing && gtk_text_buffer_get_char_count(buffer(editor)) > 0);
        string dir = session.history().current();
        const auto home = env("HOME");
        const auto& host = session.terminal().ssh;
        set(workspace_title, host.empty() ? "本机工作区" : "SSH · " + host);
        if (host.empty() && !home.empty() && (dir == home || dir.starts_with(home + "/")))
            dir.replace(0, home.size(), "~");
        set(folder, session.history().paused ? "已暂停采集"
                    : !dir.empty()           ? dir
                    : host.empty()           ? "本机终端"
                                             : "远程终端");
    }

    void clear_draft() {
        if (live)
            gtk_box_remove(GTK_BOX(feed), std::exchange(live, nullptr));
    }

    void refresh(bool next_turn = false) {
        const auto& backend = *session.backend;
        const auto state = backend.status();
        if (std::exchange(session.switched, false))
            restore_chat();
        else if (session.relist)
            listing();
        if (previous != state || next_turn) {
            if (next_turn)
                clear_draft();
            if (state == Status::failed) {
                session.history().notice("连接失败 · " + backend.failure());
                append(*session.history().latest());
            }
            bool busy = state == Status::busy;
            gtk_widget_set_visible(retry, state == Status::failed);
            gtk_button_set_icon_name(GTK_BUTTON(send), busy ? "media-playback-stop-symbolic" : "go-up-symbolic");
            gtk_widget_set_tooltip_text(send, backend.compacting ? "停止压缩"
                                              : busy             ? "停止生成"
                                                                 : "发送消息   Enter");
            since = now();
            revision = 0;
            previous = state;
        }
        string activity = state == Status::ready ? "" : state == Status::failed ? "连接失败" : "连接中…";
        if (session.restoring())
            activity = "正在恢复会话…";
        else if (state == Status::ready && !session.current().available())
            activity = "点击当前会话重试恢复";
        transcript_view.update();
        if (backend.compacting)
            activity = backend.cancelling ? "正在停止压缩…" : "正在压缩上下文…";
        if (state == Status::busy && !backend.compacting) {
            if (!live) {
                live = add(feed, column(6, "turn"));
                preview = add(live, column(10, "reply"));
                clipped = add(live, label("仅显示部分预览，等待完整回复", "muted"));
                gtk_widget_set_visible(clipped, false);
                stream = add(live, label("", "muted"));
            }
            gtk_widget_set_visible(live, !logs_only);
            const auto& draft = backend.live();
            activity = backend.cancelling     ? "正在停止"
                       : draft.compacting     ? "正在压缩上下文"
                       : draft.searching      ? "正在搜索"
                       : !draft.text.empty()  ? "正在回复"
                       : draft.thinking_chars ? "正在思考"
                                              : "等待回复";
            if (draft.thinking_chars)
                activity += "  ·  思考 " + std::to_string(draft.thinking_chars) + " 字";
            activity += "  ·  " + std::to_string((now() - since) / 1000) + " s";
            set(stream, activity);
            activity.clear();
            if (revision != draft.revision && now() - painted > 90 && !transcript_view.selecting(preview)) {
                revision = draft.revision;
                painted = now();
                gtk_widget_set_visible(clipped, draft.clipped);
                document(preview, markdown(draft.text, session.settings.shell), {});
            }
        } else
            clear_draft();
        set(status, activity);
        update_controls();
        if (review_button && (!session.confirming() || !gtk_window_is_active(GTK_WINDOW(window))))
            cancel_review();
        if (now() >= until) {
            const auto* card = session.history().card(session.confirming());
            string confirmation;
            if (card) {
                if (!session.terminal().ssh.empty())
                    confirmation = "SSH · " + session.terminal().ssh + " · ";
                else if (session.terminals.size() > 1)
                    confirmation =
                        session.settings.shell + " " + std::to_string(session.current().terminal) + " · ";
                confirmation +=
                    card->cwd != session.history().current() ? "工作目录已变，请核对后再次点击执行 · Esc 取消"
                    : session.terminal().ssh.empty()         ? "8 秒内再次点击，在本机执行    ·    Esc 取消"
                                                             : "8 秒内再次点击，在远程执行    ·    Esc 取消";
            }
            set(hint, session.history().paused           ? "采集已暂停，提问不附带终端目录"
                      : card                             ? confirmation
                      : session.terminal().staged        ? "核对命令后在终端按 Enter 执行，Ctrl+C 放弃"
                      : session.current().search_enabled ? "模型按需联网搜索    ·    终端回传不触发搜索"
                      : session.terminal().owner && !dock.open() ? "终端运行中    ·    按 Ctrl+` 展开终端"
                                                                 : "Enter 发送    ·    Shift + Enter 换行");
            if (until)
                gtk_widget_set_tooltip_text(hint, nullptr);
            until = 0;
        }
        dock.update();
    }

    gboolean close() {
        if (!session.terminal_busy()) {
            g_main_loop_quit(loop);
            return true;
        }
        if (closing)
            return true;
        closing = true;
        auto* dialog = GTK_WINDOW(gtk_window_new());
        g_object_bind_property(window, "css-classes", dialog, "css-classes", G_BINDING_SYNC_CREATE);
        gtk_window_set_transient_for(dialog, GTK_WINDOW(window));
        gtk_window_set_modal(dialog, true);
        gtk_window_set_destroy_with_parent(dialog, true);
        gtk_window_set_title(dialog, "终端仍在运行");
        auto* body = column(16, "confirm");
        gtk_window_set_child(dialog, body);
        add(body, label("关闭窗口会中断所有终端的任务。确定关闭吗？"));
        auto* bar = add(body, row());
        gtk_widget_set_halign(bar, GTK_ALIGN_END);
        auto* keep = add(bar, button("继续运行", nullptr, nullptr, [dialog] { gtk_window_close(dialog); }));
        add(bar, button("关闭窗口", nullptr, nullptr, [this] { g_main_loop_quit(loop); }, "destructive-action"));
        g_signal_connect(dialog, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            static_cast<Window*>(data)->closing = false;
            return false;
        }), this);
        gtk_window_present(dialog);
        gtk_widget_grab_focus(keep);
        return true;
    }

public:
    explicit Window(Settings s) : session(std::move(s)), dock(session) {}

    int run(const fs::path& css) {
        auto* provider = gtk_css_provider_new();
        gtk_css_provider_load_from_path(provider, css.c_str());
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(provider);
        loop = g_main_loop_new(nullptr, false);
        session.display = [this](const Message& m) { append(m); };
        session.editor_text = [this] { return contents(editor); };
        session.notify = [this](const string& note) { notify(note); };
        window = style(gtk_window_new(), "vtepilot");
        auto* seat = gdk_display_get_default_seat(gtk_widget_get_display(window));
        if (seat && (gdk_seat_get_capabilities(seat) & GDK_SEAT_CAPABILITY_TOUCH))
            style(window, "touch");
        gtk_window_set_title(GTK_WINDOW(window), "vtepilot");
        gtk_window_set_default_size(GTK_WINDOW(window), 1160, 840);
        g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
                             return static_cast<Window*>(data)->close();
                         }),
                         this);

        auto* keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType mods,
                                        gpointer data) -> gboolean {
                             auto* self = static_cast<Window*>(data);
                             if (self->screen_editor.open())
                                 return self->screen_editor.key(key, mods);
                             if (key == GDK_KEY_Escape && self->review_button) {
                                 self->cancel_review();
                                 return true;
                             }
                             if (!(mods & GDK_CONTROL_MASK) || (mods & (GDK_SHIFT_MASK | GDK_ALT_MASK)))
                                 return false;
                             if (key == GDK_KEY_grave)
                                 self->toggle_terminal();
                             else if (gdk_keyval_to_lower(key) == GDK_KEY_t) {
                                 self->cancel_review();
                                 self->dock.new_terminal();
                             } else if (self->dock.focused() || self->dock.terminal_only())
                                 return false;
                             else if (key >= GDK_KEY_0 && key <= GDK_KEY_9)
                                 self->switch_service(key - GDK_KEY_0);
                             else if (key == GDK_KEY_m)
                                 gtk_menu_button_popup(GTK_MENU_BUTTON(self->model_menu));
                             else if (key == GDK_KEY_comma)
                                 self->model_services();
                             else if (key == GDK_KEY_b)
                                 self->side(!self->sidebar_open);
                             else if (key == GDK_KEY_n)
                                 self->switch_to("");
                             else if (key == GDK_KEY_k) {
                                 self->side(true);
                                 gtk_widget_grab_focus(self->search);
                             } else
                                 return false;
                             return true;
                         }),
                         this);
        gtk_widget_add_controller(window, keys);
        navigation();
        auto* panes = GTK_PANED(gtk_paned_new(GTK_ORIENTATION_VERTICAL));
        shade = dismiss_shade("收起侧栏", [this] { side(false); });
        auto* content = SidebarRow{GTK_WIDGET(panes), sidebar, nullptr, shade}.build();
        gtk_window_set_child(GTK_WINDOW(window),
                             screen_editor.build(GTK_WINDOW(window), content, [this] { dock.focus(); }));
        header();
        auto* group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
        gtk_size_group_add_widget(group, brand);
        gtk_size_group_add_widget(group, sidebar);
        g_object_unref(group);
        gtk_paned_set_wide_handle(panes, true);
        page = column(0);
        gtk_paned_set_start_child(panes, page);
        gtk_paned_set_shrink_start_child(panes, false);
        gtk_paned_set_resize_start_child(panes, true);
        dock.attach(
            panes, screen_editor, [this] { update_layout(); },
            [this] {
                // Read before restoring a maximized terminal changes the size of the TUI.
                auto text = dock.screen_text();
                dock.restore();
                if (session.share_screen(text))
                    filter(false);
            });
        if (session.settings.start_in_terminal)
            dock.enter_terminal_mode();
        else
            update_layout();
        SystemTheme theme([this](bool dark) {
            if (dark)
                style(window, "dark");
            else
                gtk_widget_remove_css_class(window, "dark");
            dock.set_dark(dark);
        });
        welcome();
        transcript();
        composer_area();
        shortcuts();
        rebuild();
        refresh();
        gtk_window_present(GTK_WINDOW(window));
        if (!dock.open())
            gtk_widget_grab_focus(editor);
        dock.spawn();
        auto timer = g_timeout_add(35, +[](gpointer data) -> gboolean {
            auto* self = static_cast<Window*>(data);
            try {
                if (stopping)
                    g_main_loop_quit(self->loop);
                else {
                    const bool next_turn = self->session.pump();
                    self->refresh(next_turn);
                }
            } catch (const std::exception& e) {
                self->notify(e.what());
            }
            return G_SOURCE_CONTINUE;
        }, this);
        g_main_loop_run(loop);
        g_source_remove(timer);
        cancel_review();
        g_signal_handlers_disconnect_by_data(search, this);
        transcript_view.disconnect();
        g_signal_handlers_disconnect_by_data(buffer(editor), this);
        g_signal_handlers_disconnect_by_data(editor, this);
        g_signal_handlers_disconnect_by_data(window, &screen_editor);
        dock.disconnect();
        gtk_window_destroy(GTK_WINDOW(window));
        g_main_loop_unref(loop);
        return 0;
    }
};
} // namespace vtepilot::ui

namespace vtepilot {
int panel_main(const Settings& options) {
    Settings s = options;
    const auto css = fs::path(s.data) / "desktop/window.css";
    if (!fs::is_regular_file(css))
        throw std::runtime_error("找不到桌面资源，请保留 vtepilot 目录中的 desktop、shell 和 agents");
    if (env("DISPLAY").empty() && env("WAYLAND_DISPLAY").empty() && env("WAYLAND_SOCKET").empty())
        throw std::runtime_error("需要在桌面会话中打开窗口");
    struct Temp {
        string path = "/tmp/vtepilot-window-XXXXXX";
        ~Temp() { rmdir(path.c_str()); }
    } dir;
    if (!mkdtemp(dir.path.data()))
        sys_error("mkdtemp");
    s.socket = dir.path + "/bridge";
    ui::Window app(std::move(s));
    g_set_prgname("vtepilot");
    g_set_application_name("vtepilot");
    if (!gtk_init_check())
        throw std::runtime_error("无法连接桌面显示器");
    return app.run(css);
}
} // namespace vtepilot
