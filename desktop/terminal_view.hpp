#pragma once
#include "terminal_touch.hpp"
#include "terminal_clipboard.hpp"
#include "links.hpp"
#include "paths.hpp"
#include <vte/vte.h>
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>

namespace vtepilot::ui {
// The scroller and VTE stay together in the stack for the life of a shell.
class TerminalView {
    TerminalTouch touch;
    TerminalClipboard clipboard;
    TouchMode press_mode;
    bool multi_click = false;
    double press_x = 0, press_y = 0;
    Fd mode_file;
    GtkEventController *pointer, *keys_ctrl;
    GtkGesture* click;
    string pressed_link;
    double link_x = 0, link_y = 0;
    GdkEventSequence* finger = nullptr;
    double start_x = 0, start_y = 0;
    std::function<void(const string&)> finished;
    vector<string> paths;
    size_t next_path = 0;

    void pointer_button(GdkEvent* event) {
        if (gdk_button_event_get_button(event) != GDK_BUTTON_PRIMARY)
            return;
        double x, y;
        if (gdk_event_get_event_type(event) == GDK_BUTTON_PRESS) {
            clipboard.reset();
            press_mode = {};
            if (!(gdk_event_get_modifier_state(event) & gtk_accelerator_get_default_mod_mask()) &&
                gdk_event_get_position(event, &press_x, &press_y))
                press_mode = TouchMode::read(mode_file);
        } else {
            auto mode = std::exchange(press_mode, {});
            if (mode.drag && gdk_event_get_position(event, &x, &y) &&
                (multi_click || gtk_drag_check_threshold(terminal, press_x, press_y, x, y)))
                clipboard.select(mode);
        }
    }

    void cycle_path() {
        if (paths.empty()) {
            auto* pos = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(terminal));
            if (gtk_adjustment_get_value(pos) + gtk_adjustment_get_page_size(pos) <
                gtk_adjustment_get_upper(pos) - 1) {
                paths = screen_paths(screen_text());
            } else {
                // The dock can be just two rows tall. Search recent output
                // above the cursor without including the active prompt.
                auto* vte = VTE_TERMINAL(terminal);
                long cursor = 0;
                vte_terminal_get_cursor_position(vte, nullptr, &cursor);
                const long first = std::max(0L, cursor - 256);
#if VTE_CHECK_VERSION(0, 72, 0)
                g_autofree char* text =
                    vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, first, 0, cursor, 0, nullptr);
#else
                g_autofree char* text =
                    vte_terminal_get_text_range(vte, first, 0, cursor, 0, nullptr, nullptr, nullptr);
#endif
                paths = screen_paths(text ? text : "");
            }
            next_path = 0;
        }
        if (paths.empty())
            return insert_path("");
        insert_path(paths[next_path]);
        next_path = (next_path + 1) % paths.size();
    }

    void open_link(const string& url) {
        auto* parent = GTK_WINDOW(gtk_widget_get_root(terminal));
#if GTK_CHECK_VERSION(4, 10, 0)
        g_autoptr(GtkUriLauncher) launcher = gtk_uri_launcher_new(url.c_str());
        gtk_uri_launcher_launch(
            launcher, parent, nullptr,
            [](GObject* source, GAsyncResult* result, gpointer data) {
                g_autoptr(GtkWidget) view = GTK_WIDGET(data);
                g_autoptr(GError) error = nullptr;
                if (gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(source), result, &error) ||
                    g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
                    !gtk_widget_get_root(view))
                    return;
                g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("无法打开链接");
                gtk_alert_dialog_set_detail(dialog, error->message);
                gtk_alert_dialog_show(dialog, GTK_WINDOW(gtk_widget_get_root(view)));
            },
            g_object_ref(terminal));
#else
        gtk_show_uri(parent, url.c_str(), GDK_CURRENT_TIME);
#endif
    }

    bool click_path(double x, double y) {
        // Matching on demand leaves VTE's normal selection and mouse events alone.
        static auto* pattern =
            vte_regex_new_for_match(path_pattern, -1, VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE, nullptr);
        g_autofree char* match = nullptr;
        if (!pattern ||
            !vte_terminal_check_regex_simple_at(VTE_TERMINAL(terminal), x, y, &pattern, 1, 0, &match))
            return false;
        const auto name = path_value(match);
        if (name.empty())
            return false;
        if (image_path(name))
            preview_image(name);
        else
            insert_path(path_argument(name));
        return true;
    }

    void send_touch(const string& bytes) {
        if (!bytes.empty())
            vte_terminal_feed_child(VTE_TERMINAL(terminal), bytes.data(), bytes.size());
    }

    void cancel_touch() {
        finger = nullptr;
        send_touch(touch.finish(TouchMode::read(mode_file), true));
    }

    void touch_event(GdkEvent* event) {
        const auto type = gdk_event_get_event_type(event);
        auto* sequence = gdk_event_get_event_sequence(event);
        double x, y;
        if (type == GDK_TOUCH_CANCEL ||
            (type == GDK_TOUCH_BEGIN && (finger || !gdk_touch_event_get_emulating_pointer(event))) ||
            !gdk_event_get_position(event, &x, &y))
            return cancel_touch();

        auto* term = VTE_TERMINAL(terminal);
        auto mode = TouchMode::read(mode_file);
        const auto time = gdk_event_get_time(event);
        if (type == GDK_TOUCH_BEGIN) {
            clipboard.reset();
            // Only the landing point needs translation. Motion stays relative to
            // the surface, even if a scrollbar appears while scrolling.
            auto* native = gtk_widget_get_native(terminal);
            double tx, ty;
            gtk_native_get_surface_transform(native, &tx, &ty);
            graphene_point_t point{float(x + tx), float(y + ty)}, local;
            if (!gtk_widget_compute_point(GTK_WIDGET(native), terminal, &point, &local))
                return;

            auto dimension = [](long n) { return int(std::max(1L, n)); };
            TerminalTouch::Grid grid{
                dimension(vte_terminal_get_char_width(term)), dimension(vte_terminal_get_char_height(term)),
                dimension(vte_terminal_get_column_count(term)), dimension(vte_terminal_get_row_count(term))};
            finger = sequence;
            start_x = x;
            start_y = y;
            touch.begin(terminal, mode, grid, local.x, local.y, time);
            return;
        }
        if (!finger || sequence != finger)
            return;
        string bytes = touch.move(terminal, mode, x - start_x, y - start_y, time);
        if (type == GDK_TOUCH_END) {
            finger = nullptr;
            if (touch.tap()) {
                gtk_widget_grab_focus(terminal);
                vte_terminal_unselect_all(term);
            } else if (touch.dragging()) {
                gtk_widget_grab_focus(terminal);
                clipboard.select(mode);
            }
            bytes += touch.finish(mode);
        }
        send_touch(bytes);
    }

    static gboolean keys(GtkEventControllerKey* ctrl, guint key, guint, GdkModifierType mods, gpointer data) {
        auto& self = *static_cast<TerminalView*>(data);
        const auto mask = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
        if ((mods & gtk_accelerator_get_default_mod_mask()) == mask &&
            gdk_keyval_to_lower(key) == GDK_KEY_p) {
            self.clipboard.reset();
            self.cycle_path();
            return true;
        }
        if (key == GDK_KEY_Control_L || key == GDK_KEY_Control_R || key == GDK_KEY_Shift_L ||
            key == GDK_KEY_Shift_R)
            return false;
        self.paths.clear();
        if ((mods & mask) == mask && gdk_keyval_to_lower(key) == GDK_KEY_c) {
            self.copy_selection();
            return true;
        }
        self.clipboard.reset();
        auto* term = VTE_TERMINAL(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl)));
        if ((mods & mask) == mask && gdk_keyval_to_lower(key) == GDK_KEY_v) {
            vte_terminal_paste_clipboard(term);
            return true;
        }
        if ((mods & GDK_CONTROL_MASK) &&
            (key == GDK_KEY_plus || key == GDK_KEY_equal || key == GDK_KEY_minus || key == GDK_KEY_0)) {
            double factor = vte_terminal_get_font_scale(term);
            factor = key == GDK_KEY_0 ? 1.0 : factor + (key == GDK_KEY_minus ? -0.1 : 0.1);
            vte_terminal_set_font_scale(term, std::clamp(factor, 0.6, 2.5));
            return true;
        }
        return false;
    }

public:
    Widget terminal, area;
    std::function<void(const string&)> insert_path, preview_image;

    explicit TerminalView(std::function<void(const string&)> callback) : finished(std::move(callback)) {
        terminal = style(vte_terminal_new(), "term-area");
        area = scroll(terminal, 0, 0);
        gtk_widget_set_vexpand(area, true);
        auto* term = VTE_TERMINAL(terminal);
        auto* font =
            pango_font_description_from_string("JetBrainsMono Nerd Font Mono,Adwaita Mono,monospace 11");
        vte_terminal_set_font(term, font);
        pango_font_description_free(font);
        vte_terminal_set_scrollback_lines(term, 30000);
        vte_terminal_set_scroll_unit_is_pixels(term, true);
        vte_terminal_set_scroll_on_keystroke(term, true);
        vte_terminal_set_scroll_on_output(term, false);
        vte_terminal_set_allow_hyperlink(term, true);
        static auto* links =
            vte_regex_new_for_match(web_pattern, -1, VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE, nullptr);
        const int tag = vte_terminal_match_add_regex(term, links, 0);
        vte_terminal_match_set_cursor_name(term, tag, "pointer");
        gtk_widget_set_has_tooltip(terminal, true);
        g_signal_connect(term, "query-tooltip",
                         G_CALLBACK(+[](GtkWidget*, int x, int y, gboolean keyboard, GtkTooltip* tip,
                                        gpointer data) -> gboolean {
                             if (keyboard)
                                 return false;
                             auto url = static_cast<TerminalView*>(data)->web_link_at(x, y);
                             if (url.empty())
                                 return false;
                             auto target = crop(url, 120);
                             if (target.size() < url.size())
                                 target += "…";
                             gtk_tooltip_set_text(tip, ("Ctrl+单击在浏览器中打开\n" + target).c_str());
                             return true;
                         }),
                         this);
        vte_terminal_set_size(term, 80, 8);
        g_signal_connect(term, "notify::has-focus", G_CALLBACK(+[](GtkWidget* w, GParamSpec*, gpointer data) {
                             if (!gtk_widget_has_focus(w))
                                 static_cast<TerminalView*>(data)->clipboard.reset();
                         }),
                         this);
        gtk_scrolled_window_set_kinetic_scrolling(GTK_SCROLLED_WINDOW(area), false);
        // VTE claims mouse drags before GtkGestureClick sees the release.
        // Observe the press and release, but only consume touchscreen sequences.
        pointer = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(pointer, GTK_PHASE_CAPTURE);
        g_signal_connect(
            pointer, "event",
            G_CALLBACK(+[](GtkEventControllerLegacy*, GdkEvent* event, gpointer data) -> gboolean {
                const auto type = gdk_event_get_event_type(event);
                if (type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE)
                    static_cast<TerminalView*>(data)->pointer_button(event);
                if (type != GDK_TOUCH_BEGIN && type != GDK_TOUCH_UPDATE && type != GDK_TOUCH_END &&
                    type != GDK_TOUCH_CANCEL)
                    return GDK_EVENT_PROPAGATE;
                static_cast<TerminalView*>(data)->touch_event(event);
                return GDK_EVENT_STOP;
            }),
            this);
        gtk_widget_add_controller(terminal, pointer);
        g_signal_connect(terminal, "unmap", G_CALLBACK(+[](GtkWidget*, gpointer data) {
                             auto& self = *static_cast<TerminalView*>(data);
                             self.press_mode = {};
                             self.pressed_link.clear();
                             self.clipboard.reset();
                             self.cancel_touch();
                         }),
                         this);
        keys_ctrl = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys_ctrl, GTK_PHASE_CAPTURE);
        g_signal_connect(keys_ctrl, "key-pressed", G_CALLBACK(keys), this);
        gtk_widget_add_controller(terminal, keys_ctrl);
        click = gtk_gesture_click_new();
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect(
            click, "pressed",
            G_CALLBACK(+[](GtkGestureClick* gesture, int count, double x, double y, gpointer data) {
                auto& self = *static_cast<TerminalView*>(data);
                self.paths.clear();
                self.pressed_link.clear();
                self.multi_click = count > 1;
                const auto mods = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
                if ((mods & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK)
                    return;
                self.pressed_link = self.web_link_at(x, y);
                self.link_x = x;
                self.link_y = y;
                if (!self.pressed_link.empty() || self.click_path(x, y))
                    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
            }),
            this);
        // Claim the press before VTE forwards it to a TUI, but launch only
        // when the user releases on the same link without dragging.
        g_signal_connect(click, "released",
                         G_CALLBACK(+[](GtkGestureClick*, int count, double x, double y, gpointer data) {
                             auto& self = *static_cast<TerminalView*>(data);
                             auto url = std::exchange(self.pressed_link, {});
                             if (count == 1 && !url.empty() &&
                                 !gtk_drag_check_threshold(self.terminal, self.link_x, self.link_y, x, y) &&
                                 self.web_link_at(x, y) == url)
                                 self.open_link(url);
                         }),
                         this);
        gtk_widget_add_controller(terminal, GTK_EVENT_CONTROLLER(click));
        g_object_set_data(G_OBJECT(term), "vtepilot-view", this);
        g_signal_connect(term, "child-exited", G_CALLBACK(+[](VteTerminal*, int, gpointer data) {
                             auto& self = *static_cast<TerminalView*>(data);
                             self.mode_file.reset();
                             self.cancel_touch();
                             self.finished("Shell 已退出，可在终端工具栏重新打开");
                         }),
                         this);
    }

    void disconnect() {
        g_object_set_data(G_OBJECT(terminal), "vtepilot-view", nullptr);
        g_signal_handlers_disconnect_by_data(pointer, this);
        g_signal_handlers_disconnect_by_data(keys_ctrl, this);
        g_signal_handlers_disconnect_by_data(click, this);
        g_signal_handlers_disconnect_by_data(terminal, this);
    }

    string web_link_at(double x, double y) const {
        // An OSC 8 label can itself look like a different URL.
        auto* term = VTE_TERMINAL(terminal);
        g_autofree char* target = vte_terminal_check_hyperlink_at(term, x, y);
        if (target)
            return valid_web_url(target) ? target : "";
        g_autofree char* match = vte_terminal_check_match_at(term, x, y, nullptr);
        return match ? plain_web_url(match) : "";
    }

    bool copy_selection() {
        auto* term = VTE_TERMINAL(terminal);
        if (vte_terminal_get_has_selection(term)) {
            clipboard.reset();
            g_autofree char* text = vte_terminal_get_text_selected(term, VTE_FORMAT_TEXT);
            if (!text || !*text)
                return false;
            gdk_clipboard_set_text(gtk_widget_get_clipboard(terminal), text);
            return true;
        }
        // A mouse-aware TUI can draw its own highlight and own CLIPBOARD already.
        // Forward Ctrl+Shift+C as CSI-u only after a TUI selection. The legacy
        // encoding of this chord is Ctrl+C, which could interrupt a command.
        if (!gtk_widget_has_focus(terminal) || !clipboard.request(TouchMode::read(mode_file)))
            return false;
        vte_terminal_feed_child(term, "\x1b[99;6u", -1);
        return true;
    }

    void receive_clipboard(const string& encoded, Millis sent) {
        if (!gtk_widget_has_focus(terminal) || !gtk_widget_get_mapped(terminal) ||
            vte_terminal_get_has_selection(VTE_TERMINAL(terminal)))
            return;
        auto text = clipboard.receive(TouchMode::read(mode_file), encoded, sent);
        if (!text.empty())
            gdk_clipboard_set_text(gtk_widget_get_clipboard(terminal), text.c_str());
    }

    void set_dark(bool dark) {
        auto* term = VTE_TERMINAL(terminal);
        auto color = [dark](const char* light, const char* night) {
            GdkRGBA rgba{};
            gdk_rgba_parse(&rgba, dark ? night : light);
            return rgba;
        };
        // Only replace the standard and bright ANSI colors. Keep the rest of xterm's palette.
        const GdkRGBA palette[] = {
            color("#202330", "#7e899e"), color("#b62f43", "#ff838f"), color("#087568", "#68d4ae"),
            color("#925600", "#eac27d"), color("#2857c7", "#89abff"), color("#8041a4", "#c29bf6"),
            color("#096983", "#70cadc"), color("#626e81", "#d4dae6"), color("#515d72", "#9da9bd"),
            color("#ce3549", "#ff9eaa"), color("#07815c", "#8fe7bf"), color("#a86008", "#ffdb98"),
            color("#365fe3", "#a4bfff"), color("#9b41bd", "#deafff"), color("#007a91", "#96e3f1"),
            color("#6e7685", "#f2f5fb"),
        };
        const auto fg = color("#1d304e", "#dce4f4"), bg = color("#ffffff", "#191b21");
        const auto cursor = color("#365fe3", "#91afff");
        const auto selection = color("#cbdcff", "#394f82"), selected_text = color("#152437", "#f4f7ff");
        vte_terminal_set_colors(term, &fg, &bg, palette, G_N_ELEMENTS(palette));
        vte_terminal_set_color_cursor(term, &cursor);
        vte_terminal_set_color_cursor_foreground(term, &bg);
        vte_terminal_set_color_highlight(term, &selection);
        vte_terminal_set_color_highlight_foreground(term, &selected_text);
    }

    void spawn(const Settings& s, const string& socket, const string& cwd, const string& ssh = {},
               const string& control = {}) {
        paths.clear();
        clipboard.reset();
        vector<string> args{s.bin, "shell", "--shell", s.shell, "--socket", socket};
        if (!ssh.empty())
            args.insert(args.end(), {"--ssh", ssh, control});
        vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        auto** envp = g_get_environ();
        for (const char* name :
             {"KITTY_PID", "KITTY_WINDOW_ID", "KITTY_LISTEN_ON", "KITTY_SHELL_INTEGRATION", "TERMINFO",
              "VTEPILOT_MODEL_KEY", "VTEPILOT_SEARCH_KEY", "VTEPILOT_SEARCH_TOKEN"})
            envp = g_environ_unsetenv(envp, name);
        envp = g_environ_setenv(envp, "TERM", "xterm-256color", true);
        envp = g_environ_setenv(envp, "COLORTERM", "truecolor", true);
        envp = g_environ_setenv(envp, "VTEPILOT_DESKTOP", "1", true);
        cancel_touch();
        mode_file = create_touch_mode();
        // VTE takes ownership of the duplicate. The child relay closes it before starting the shell.
        const int child_fd = mode_file ? fcntl(mode_file.n, F_DUPFD_CLOEXEC, 3) : -1;
        const int count = child_fd >= 0 ? 1 : 0;
        if (count)
            envp = g_environ_setenv(envp, "VTEPILOT_TOUCH_FD", std::to_string(touch_mode_fd).c_str(), true);
        else
            envp = g_environ_unsetenv(envp, "VTEPILOT_TOUCH_FD");
        vte_terminal_spawn_with_fds_async(
            VTE_TERMINAL(terminal), VTE_PTY_DEFAULT, cwd.empty() ? nullptr : cwd.c_str(), argv.data(), envp,
            &child_fd, count, &touch_mode_fd, count, static_cast<GSpawnFlags>(VTE_SPAWN_NO_PARENT_ENVV),
            nullptr, nullptr, nullptr, -1, nullptr,
            [](VteTerminal* t, GPid, GError* error, gpointer) {
                // A page can be closed while spawning, before the callback runs.
                if (!t || !error)
                    return;
                if (auto* self = static_cast<TerminalView*>(g_object_get_data(G_OBJECT(t), "vtepilot-view")))
                    self->finished(error->message);
            },
            nullptr);
        g_strfreev(envp);
    }

    string screen_text() const {
        // Read VTE's viewport, including the alternate screen, without touching the PTY or clipboard.
#if VTE_CHECK_VERSION(0, 76, 0)
        g_autofree char* text = vte_terminal_get_text_format(VTE_TERMINAL(terminal), VTE_FORMAT_TEXT);
#else
        g_autofree char* text = vte_terminal_get_text(VTE_TERMINAL(terminal), nullptr, nullptr, nullptr);
#endif
        return text ? text : "";
    }
};
} // namespace vtepilot::ui
