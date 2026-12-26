#pragma once
#include "session.hpp"
#include "screen_editor.hpp"
#include "remote_files.hpp"
#include "ssh_picker.hpp"
#include <cmath>

namespace vtepilot::ui {
// The VTE child runs the same PTY relay as the Kitty frontend. The only
// simulated input is the fixed key binding for an explicitly selected offer.
class Dock {
    enum class View { hidden, normal, maximized, terminal_only };

    Session& session;
    GtkPaned* split;
    Widget panel, bar, picker, arrow, name, path, state, snapshot, placement, collapse, zoom, restart;
    Action update_window;
    GtkStack* stack;
    GtkPopover* menu;
    std::map<int, TerminalView> pages;
    std::map<int, std::weak_ptr<RemoteFiles>> file_windows;

    struct Entry {
        Widget path, status;
    };

    std::map<int, Entry> entries;
    View view = View::hidden;
    bool dark = false;
    int split_size = 0;
    double other_share = 0.5;
    string home = env("HOME");

    TerminalView& page() { return pages.at(session.current().terminal); }

    const TerminalView& page() const { return pages.at(session.current().terminal); }

    string title(int id) const {
        const auto& host = session.terminals.at(id).ssh;
        return host.empty() ? session.settings.shell + " " + std::to_string(id)
                            : "SSH " + std::to_string(id) + " · " + host;
    }

    string directory(const LocalTerminal& t) const {
        string dir = t.bridge.connected() ? t.cwd : "";
        if (t.ssh.empty() && !home.empty() && (dir == home || dir.starts_with(home + "/")))
            dir.replace(0, home.size(), "~");
        return dir;
    }

    void update_status(Widget label, int id) {
        const auto& t = session.terminals.at(id);
        auto status = [label](const char* text, const char* tone) {
            set(label, text);
            if (!gtk_widget_has_css_class(label, tone)) {
                const char* classes[] = {"term-state", tone, nullptr};
                gtk_widget_set_css_classes(label, classes);
            }
        };
        if (t.exited)
            status("已退出", "muted");
        else if (!t.bridge.connected() || (!t.ssh.empty() && !t.at_prompt && !t.owner))
            status("连接中", "muted");
        else if (session.history().paused)
            status("已暂停采集", "warning");
        else if (t.owner)
            status("运行中", "active");
        else if (t.staged)
            status("等待回车", "active");
        else
            status("就绪", "success");
    }

    void file_action(Transfer::Mode mode, const string& file) {
        const auto& t = session.terminal();
        if (t.exited || !t.at_prompt || !t.bridge.connected())
            return session.notify("请先回到 Shell 提示符");
        const auto target = resolve_file(file, t.cwd, !t.ssh.empty());
        if (target.empty())
            return session.notify("请输入文件路径");
        if (t.ssh.empty()) {
            auto* parent = GTK_WINDOW(gtk_widget_get_root(page().terminal));
            return PicturePreview::local(parent, target, session.notify);
        }
        auto job =
            std::make_unique<Transfer>(mode, page().terminal, t.ssh, t.control, target, session.notify);
        if (mode == Transfer::preview)
            return PicturePreview::remote(std::move(job));
        Transfer::choose(std::move(job));
    }

    bool fill_path(int id, const string& value) {
        if (session.current().terminal != id || !session.offer_path(value))
            return false;
        vte_terminal_feed_child(VTE_TERMINAL(page().terminal), "\x18\x10", 2);
        return true;
    }

    void open_files() {
        gtk_popover_popdown(menu);
        const int id = session.current().terminal;
        const auto& t = session.terminal();
        if (auto files = file_windows[id].lock())
            return files->present();
        if (t.ssh.empty() || t.exited || !t.bridge.connected() || !t.at_prompt)
            return session.notify("请先回到远程 Shell 提示符");
        auto* parent = GTK_WINDOW(gtk_widget_get_root(page().terminal));
        file_windows[id] = RemoteFiles::open(
            parent, id, t.ssh, t.control, t.cwd, [this, id, socket = t.control, parent](const string& value) {
                if (session.terminal().control != socket || !fill_path(id, value))
                    return false;
                if (!open())
                    layout(View::normal);
                gtk_window_present(parent);
                focus();
                return true;
            });
    }

    void close_files(int id) {
        if (auto node = file_windows.extract(id))
            if (auto files = node.mapped().lock())
                files->close();
    }

    void add_page(int id) {
        auto finished = [this, id](const string& reason) {
            close_files(id);
            auto& t = session.terminals.at(id);
            t.exited = true;
            t.at_prompt = false;
            if (session.current().terminal == id)
                session.cancel();
            session.notify(title(id) + " · " + reason);
            update();
        };
        auto& item = pages.try_emplace(id, std::move(finished)).first->second;
        session.terminals.at(id).bridge.clipboard = [&item](const string& data, Millis sent) {
            item.receive_clipboard(data, sent);
        };
        item.insert_path = [this, id](const string& value) {
            if (session.current().terminal != id)
                return;
            if (value.empty())
                return session.notify("当前屏幕没有找到路径");
            if (!fill_path(id, value))
                session.notify("请回到 Shell 提示符再填入路径");
        };
        item.preview_image = [this, id](const string& file) {
            if (session.current().terminal == id)
                file_action(Transfer::preview, file);
        };
        gtk_stack_add_child(stack, item.area);
        item.set_dark(dark);
        update();
    }

    void close_page(int id) {
        gtk_popover_popdown(menu);
        if (!session.close_terminal(id))
            return;
        close_files(id);
        entries.erase(id);
        auto& item = pages.at(id);
        item.disconnect();
        gtk_stack_set_visible_child(stack, page().area);
        gtk_stack_remove(stack, item.area);
        pages.erase(id);
        update();
        focus();
    }

    void confirm_close(Widget footer, int id) {
        if (session.terminals.at(id).exited)
            return close_page(id);
        clear(footer);
        add(footer, label("关闭 " + title(id) + " 会结束该终端的进程。", "warning"));
        auto* actions = add(footer, row(6));
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        add(actions, button("取消", nullptr, nullptr, [this, footer] { new_button(footer); }));
        add(actions, button("确认关闭", nullptr, nullptr, [this, id] { close_page(id); }, "remove"));
    }

    void connect_ssh(Widget footer) {
        ssh_picker(
            footer, fs::path(home) / ".ssh/config", [this, footer] { new_button(footer); },
            [this](const string& host) { new_terminal(host); });
    }

    void transfer_menu(Widget footer) {
        clear(footer);
        auto* line = add(footer, row(4));
        add(line, button(nullptr, "go-previous-symbolic", "返回", [this, footer] { new_button(footer); }));
        add(line, button(
                      "上传到当前目录", "go-up-symbolic", nullptr,
                      [this] {
                          gtk_popover_popdown(menu);
                          file_action(Transfer::upload, session.terminal().cwd);
                      },
                      "option"));
        auto* download = add(footer, row(4));
        auto* entry = add(download, grow(gtk_entry_new()));
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "远程文件路径");
        g_autofree char* text =
            vte_terminal_get_text_selected(VTE_TERMINAL(page().terminal), VTE_FORMAT_TEXT);
        if (text)
            gtk_editable_set_text(GTK_EDITABLE(entry), path_value(trim(text)).c_str());
        auto save = [this, entry] {
            auto file = trim(gtk_editable_get_text(GTK_EDITABLE(entry)));
            if (file.empty())
                return;
            gtk_popover_popdown(menu);
            file_action(Transfer::download, file);
        };
        on_action(entry, "activate", save);
        add(download, button("下载", nullptr, nullptr, save, "option"));
        gtk_widget_grab_focus(entry);
    }

    void new_button(Widget footer) {
        clear(footer);
        auto* create = add(footer, button(nullptr, nullptr, nullptr, [this] { new_terminal(); }, "option"));
        gtk_widget_set_sensitive(create, session.can_add_terminal());
        auto* line = row(8);
        add(line, icon("list-add-symbolic"));
        add(line, grow(label("新建终端", "option-name")));
        add(line, label("Ctrl+T", "muted"));
        gtk_button_set_child(GTK_BUTTON(create), line);
        auto action = [footer](const string& text, const char* symbol, Action fn) {
            auto* b = add(footer, button(nullptr, nullptr, nullptr, std::move(fn), "option"));
            auto* content = row(8);
            add(content, icon(symbol));
            add(content, grow(label(text, "option-name")));
            add(content, icon("go-next-symbolic"));
            gtk_button_set_child(GTK_BUTTON(b), content);
            return b;
        };
        auto* remote = action("连接 SSH", "network-server-symbolic", [this, footer] { connect_ssh(footer); });
        gtk_widget_set_sensitive(remote, session.can_add_terminal());
        if (!session.terminal().ssh.empty() && !session.terminal().exited) {
            action("远程文件管理", "folder-remote-symbolic", [this] { open_files(); });
            action("SCP 传文件", "document-send-symbolic", [this, footer] { transfer_menu(footer); });
        }
    }

    void switch_page(int id) {
        gtk_popover_popdown(menu);
        if (id != session.current().terminal)
            session.select_terminal(id);
        update();
        focus();
    }

    // The popover builds its rows before the viewport has been laid out.
    static gboolean reveal_choice(Widget choice, GdkFrameClock*, gpointer data) {
        if (!gtk_widget_get_height(choice))
            return G_SOURCE_CONTINUE;
        auto* list = GTK_WIDGET(data);
        auto* pos = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(gtk_widget_get_parent(list)));
        graphene_rect_t bounds;
        if (gtk_widget_compute_bounds(choice, list, &bounds))
            gtk_adjustment_set_value(pos, bounds.origin.y +
                                              (bounds.size.height - gtk_adjustment_get_page_size(pos)) / 2);
        return G_SOURCE_REMOVE;
    }

    void add_choice(Widget list, Widget footer, int id, const LocalTerminal& t) {
        auto* line = add(list, row(3));
        auto select = [this, id] { switch_page(id); };
        auto* choose = add(line, grow(button(nullptr, nullptr, nullptr, select, "option")));
        auto* content = row(8);
        auto* info = add(content, grow(column(3)));
        auto* heading = add(info, limit(label(title(id), "option-name")));
        gtk_label_set_max_width_chars(GTK_LABEL(heading), 24);
        gtk_widget_set_tooltip_text(heading, title(id).c_str());
        auto* dir = add(info, limit(label(directory(t), "muted")));
        gtk_label_set_max_width_chars(GTK_LABEL(dir), 20);
        auto* badge = add(content, label("", "term-state"));
        gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
        entries.emplace(id, Entry{dir, badge});
        update_status(badge, id);
        auto* check = add(content, icon("object-select-symbolic"));
        gtk_button_set_child(GTK_BUTTON(choose), content);
        if (id == session.current().terminal) {
            style(choose, "selected");
            gtk_widget_grab_focus(choose);
            gtk_widget_add_tick_callback(choose, reveal_choice, list, nullptr);
        } else
            gtk_widget_set_opacity(check, 0);
        if (session.terminals.size() > 1) {
            auto close = [this, footer, id] { confirm_close(footer, id); };
            add(line, button(nullptr, "window-close-symbolic", ("关闭 " + title(id)).c_str(), close,
                             "close-terminal"));
        }
    }

    void terminal_picker() {
        picker = add(bar, grow(style(gtk_menu_button_new(), "terminal-picker")));
        gtk_widget_set_halign(picker, GTK_ALIGN_START);
        gtk_widget_set_valign(picker, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(
            picker,
            "切换终端或连接 SSH · Ctrl+T 新建本机终端\nCtrl+Shift+P 向上选路径 · Ctrl+单击打开网址或预览图片");
        gtk_menu_button_set_direction(GTK_MENU_BUTTON(picker), GTK_ARROW_UP);
        auto* caption = row(6);
        add(caption, style(icon("utilities-terminal-symbolic"), "term-icon"));
        name = add(caption, limit(label(session.settings.shell, "shell-name")));
        gtk_label_set_max_width_chars(GTK_LABEL(name), 24);
        path = add(caption, limit(label("", "path")));
        arrow = add(caption, icon("pan-up-symbolic"));
        gtk_menu_button_set_child(GTK_MENU_BUTTON(picker), caption);
        menu = GTK_POPOVER(gtk_popover_new());
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(picker), GTK_WIDGET(menu));
        gtk_widget_set_halign(GTK_WIDGET(menu), GTK_ALIGN_START);
        auto* items = column(7, "choices");
        gtk_widget_set_size_request(items, 310, -1);
        gtk_popover_set_child(menu, items);
        add(items, label("切换终端", "option-name"));
        auto* list = column(3);
        add(items, scroll(list, 0, 300));
        add(items, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        auto* footer = add(items, column(5));
        on_action(GTK_WIDGET(menu), "show", [this, list, footer] {
            entries.clear();
            clear(list);
            new_button(footer);
            for (const auto& [id, t] : session.terminals)
                add_choice(list, footer, id, t);
        });
    }

    // GtkPaned expands its touch target into both panes. Decline the resize
    // before it claims a press on a button, including its icon or padding.
    static void divider_begin(GtkGesture* gesture, GdkEventSequence* sequence, gpointer) {
        double x, y;
        if (!gtk_gesture_get_point(gesture, sequence, &x, &y))
            return;
        auto* panes = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
        auto* target = gtk_widget_pick(panes, x, y, GTK_PICK_INSENSITIVE);
        if (target && gtk_widget_get_ancestor(target, GTK_TYPE_BUTTON))
            gtk_gesture_set_state(gesture, GTK_EVENT_SEQUENCE_DENIED);
    }

    void picker_direction() {
        const bool down = maximized() ||
                          gtk_orientable_get_orientation(GTK_ORIENTABLE(split)) == GTK_ORIENTATION_HORIZONTAL;
        gtk_menu_button_set_direction(GTK_MENU_BUTTON(picker), down ? GTK_ARROW_DOWN : GTK_ARROW_UP);
        gtk_image_set_from_icon_name(GTK_IMAGE(arrow), down ? "pan-down-symbolic" : "pan-up-symbolic");
    }

    // With --terminal the window has no size yet. Set the divider once GTK
    // first allocates both panes, using the space below the application titlebar.
    static void initial_divider(GtkPaned* panes, GParamSpec*, gpointer) {
        g_signal_handlers_disconnect_by_func(panes, reinterpret_cast<gpointer>(initial_divider), nullptr);
        const bool bottom = gtk_orientable_get_orientation(GTK_ORIENTABLE(panes)) == GTK_ORIENTATION_VERTICAL;
        const int position = bottom ? gtk_widget_get_height(GTK_WIDGET(panes)) - 225
                                    : gtk_widget_get_width(GTK_WIDGET(panes)) / 2;
        int low, high;
        g_object_get(panes, "min-position", &low, "max-position", &high, nullptr);
        gtk_paned_set_position(panes, std::clamp(position, low, high));
    }

    void layout(View next) {
        // GtkPaned keeps the divider position while either child is hidden.
        if (view == View::normal) {
            auto axis = gtk_orientable_get_orientation(GTK_ORIENTABLE(split));
            split_size = gtk_paned_get_position(split) + gtk_widget_get_size(panel, axis);
        }
        view = next;
        gtk_widget_set_visible(panel, open());
        update_window();
        picker_direction();
        gtk_button_set_icon_name(GTK_BUTTON(zoom),
                                 maximized() ? "view-restore-symbolic" : "view-fullscreen-symbolic");
        gtk_widget_set_tooltip_text(zoom, maximized() ? "恢复聊天与终端" : "放大终端");
        if (open())
            focus();
    }

    void redock() {
        layout(View::normal);
        auto* panes = GTK_ORIENTABLE(split);
        const bool right = gtk_orientable_get_orientation(panes) == GTK_ORIENTATION_VERTICAL;
        // GtkPaned scales positions from the last split allocation, excluding the handle.
        // Swap the two proportions so each orientation remembers its own divider.
        if (split_size > 0) {
            const double current = double(gtk_paned_get_position(split)) / split_size;
            gtk_paned_set_position(split, std::lround(other_share * split_size));
            other_share = current;
        }
        gtk_orientable_set_orientation(panes, right ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
        picker_direction();
        gtk_widget_set_tooltip_text(placement, right ? "将终端停靠到底部" : "将终端停靠到右侧");
        gtk_button_set_icon_name(GTK_BUTTON(collapse), right ? "pan-end-symbolic" : "pan-down-symbolic");
    }

public:
    explicit Dock(Session& s) : session(s) {}

    void attach(GtkPaned* panes, ScreenEditor& editor, Action update_layout, Action capture) {
        split = panes;
        update_window = std::move(update_layout);
        panel = column(0, "dock");
        gtk_widget_set_visible(panel, false);
        gtk_paned_set_end_child(split, panel);
        gtk_paned_set_resize_end_child(split, true);
        gtk_paned_set_shrink_end_child(split, false);
        g_signal_connect(split, "notify::max-position", G_CALLBACK(initial_divider), nullptr);
        g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(split));
        for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
            g_autoptr(GtkEventController) ctrl = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
            if (GTK_IS_GESTURE_PAN(ctrl))
                g_signal_connect(ctrl, "begin", G_CALLBACK(divider_begin), nullptr);
        }
        bar = add(panel, row(6, "dockbar"));
        terminal_picker();
        state = add(bar, label("正在启动", "term-state"));
        gtk_widget_set_valign(state, GTK_ALIGN_CENTER);
        restart = add(bar, button("重新打开", "view-refresh-symbolic", "启动新的 Shell", [this] {
                          spawn();
                          focus();
                      }));
        gtk_widget_set_visible(restart, false);
        snapshot = add(bar, button(nullptr, "camera-photo-symbolic",
                                   "截屏回传 · 直接发送当前这一屏的文字给助手", std::move(capture)));
        gtk_accessible_update_property(GTK_ACCESSIBLE(snapshot), GTK_ACCESSIBLE_PROPERTY_LABEL, "截屏回传",
                                       -1);
        gtk_widget_set_focus_on_click(snapshot, false);
        auto* copy = add(bar, button(nullptr, "edit-copy-symbolic",
                                     "复制选中内容   Ctrl+Shift+C\n未选中时，点此编辑和复制当前屏幕文字",
                                     [this, &editor] { editor.copy(page()); }));
        gtk_accessible_update_property(GTK_ACCESSIBLE(copy), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "复制选中内容或编辑当前屏幕文字", -1);
        gtk_widget_set_focus_on_click(copy, false);
        add(bar, button(nullptr, "edit-paste-symbolic", "从剪贴板粘贴   Ctrl+Shift+V", [this] {
                if (!session.terminal().exited)
                    vte_terminal_paste_clipboard(VTE_TERMINAL(page().terminal));
            }));
        placement = add(
            bar, button(nullptr, "sidebar-show-right-symbolic", "将终端停靠到右侧", [this] { redock(); }));
        style(placement, "dock-position");
        zoom = add(bar, button(nullptr, "view-fullscreen-symbolic", "放大终端",
                               [this] { layout(maximized() ? View::normal : View::maximized); }));
        collapse =
            add(bar, button(nullptr, "pan-down-symbolic", "收起终端，保持 Shell 运行", [this] { toggle(); }));
        stack = GTK_STACK(add(panel, gtk_stack_new()));
        gtk_widget_set_vexpand(GTK_WIDGET(stack), true);
        gtk_stack_set_hhomogeneous(stack, false);
        gtk_stack_set_vhomogeneous(stack, false);
        add_page(session.current().terminal);
    }

    // Wrap just the toolbar while the application titlebar is hidden.
    // Keep the controls alive across the parent change and leave VTE in place.
    void set_titlebar(bool enabled) {
        auto* parent = gtk_widget_get_parent(bar);
        if (GTK_IS_WINDOW_HANDLE(parent) == enabled)
            return;
        g_object_ref(bar);
        if (enabled) {
            gtk_box_remove(GTK_BOX(panel), bar);
            auto* handle = gtk_window_handle_new();
            gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), bar);
            gtk_box_prepend(GTK_BOX(panel), handle);
        } else {
            gtk_window_handle_set_child(GTK_WINDOW_HANDLE(parent), nullptr);
            gtk_box_remove(GTK_BOX(panel), parent);
            gtk_box_prepend(GTK_BOX(panel), bar);
        }
        g_object_unref(bar);
    }

    void set_dark(bool value) {
        dark = value;
        for (auto& [id, page] : pages)
            page.set_dark(dark);
    }

    void new_terminal(const string& host = {}) {
        gtk_popover_popdown(menu);
        auto cwd = host.empty() && session.terminal().ssh.empty() ? session.terminal().cwd : "";
        if (!cwd.starts_with('/') || !g_file_test(cwd.c_str(), G_FILE_TEST_IS_DIR) ||
            access(cwd.c_str(), X_OK))
            cwd.clear();
        try {
            const int id = session.new_terminal(host);
            if (!id) {
                session.notify("最多同时打开 " + std::to_string(Session::terminal_limit) +
                               " 个终端，请先关闭一个");
                return;
            }
            add_page(id);
        } catch (const std::exception& e) {
            session.notify(e.what());
            return;
        }
        if (!open())
            layout(View::normal);
        spawn(cwd);
        focus();
    }

    void spawn(const string& cwd = {}) {
        auto& t = session.terminal();
        if (t.exited)
            session.notify("");
        t.exited = false;
        gtk_widget_set_visible(restart, false);
        if (!t.ssh.empty())
            t.control = t.channel.path + ".ssh-" + random_id().substr(0, 12);
        pages.at(session.current().terminal).spawn(session.settings, t.channel.path, cwd, t.ssh, t.control);
    }

    bool open() const { return view != View::hidden; }

    bool terminal_only() const { return view == View::terminal_only; }

    bool maximized() const { return view == View::maximized || terminal_only(); }

    void focus() { gtk_widget_grab_focus(page().terminal); }

    bool focused() const { return gtk_widget_has_focus(page().terminal); }

    string screen_text() const { return open() && !session.history().paused ? page().screen_text() : ""; }

    void toggle() { layout(open() ? View::hidden : View::normal); }

    void enter_terminal_mode() { layout(View::terminal_only); }

    void restore() {
        update();
        if (maximized())
            layout(View::normal);
    }

    void update() {
        const int id = session.current().terminal;
        const auto& t = session.terminal();
        if (gtk_stack_get_visible_child(stack) != page().area)
            gtk_stack_set_visible_child(stack, page().area);
        gtk_widget_set_sensitive(snapshot, !session.history().paused);
        gtk_widget_set_visible(restart, t.exited);
        set(name, t.ssh.empty() && pages.size() == 1 && id == 1 ? session.settings.shell : title(id));
        set(path, directory(t));
        update_status(state, id);
        for (const auto& [key, weak] : file_windows)
            if (auto files = weak.lock(); files && session.terminals.at(key).at_prompt)
                files->sync_directory(session.terminals.at(key).cwd);
        if (gtk_widget_get_visible(GTK_WIDGET(menu)))
            for (auto& [key, item] : entries) {
                set(item.path, directory(session.terminals.at(key)));
                update_status(item.status, key);
            }
    }

    void request(int id, const string& code, Intent intent) {
        if (session.terminal().exited) {
            session.notify("请先重新打开终端");
            return;
        }
        if (!session.request(id, code, intent))
            return;
        if (open())
            focus();
        else if (intent == Intent::edit || !session.keep_collapsed())
            layout(View::normal);
        // No trailing CR: only the editor can decide whether to accept the line.
        vte_terminal_feed_child(VTE_TERMINAL(page().terminal),
                                intent == Intent::run ? "\x18\x1d" : "\x18\x01", 2);
    }

    void disconnect() {
        for (auto& [id, item] : pages) {
            session.terminals.at(id).bridge.clipboard = {};
            close_files(id);
            item.disconnect();
        }
    }
};
} // namespace vtepilot::ui
