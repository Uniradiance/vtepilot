#pragma once
#include "terminal_view.hpp"
#include "touch_selection.hpp"

namespace vtepilot::ui {
// A local, editable copy of the viewport. It never enters the conversation or the PTY.
class ScreenEditor {
    Widget panel = nullptr, editor, status;
    TouchSelection touch;
    Action focus_terminal;
    static constexpr auto hint = "长按拖选或直接编辑，关闭后不保留修改";

    void copy_text(bool selected) {
        auto text = selected ? TextSelection(editor).text : contents(editor);
        if (text.empty())
            return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(editor), text.c_str());
        set(status, selected ? "已复制选中内容" : "已复制全部文字");
    }

    void dismiss() {
        if (!open())
            return;
        gtk_widget_set_visible(panel, false);
        gtk_text_buffer_set_text(buffer(editor), "", 0);
    }

    void close() {
        dismiss();
        focus_terminal();
    }

    static gboolean position(GtkOverlay* overlay, Widget child, GtkAllocation* rect, gpointer data) {
        if (child != data)
            return false;
        const int width = gtk_widget_get_width(GTK_WIDGET(overlay));
        const int height = gtk_widget_get_height(GTK_WIDGET(overlay));
        rect->width = std::clamp(width - 32, 1, 800);
        rect->height = std::clamp(height - 32, 1, 550);
        rect->x = (width - rect->width) / 2;
        rect->y = (height - rect->height) / 2;
        return true;
    }

public:
    // The titlebar and content occupy separate parts of the same GTK window.
    // Cover both so the dismissing tap cannot also activate a control underneath.
    Widget cover(Widget child) {
        auto* layer = gtk_overlay_new();
        gtk_overlay_set_child(GTK_OVERLAY(layer), child);
        auto* shade = dismiss_shade("关闭终端文字", [this] { close(); });
        g_object_bind_property(panel, "visible", shade, "visible", G_BINDING_SYNC_CREATE);
        gtk_overlay_add_overlay(GTK_OVERLAY(layer), shade);
        return layer;
    }

    Widget build(GtkWindow* window, Widget content, Action restore_focus) {
        focus_terminal = std::move(restore_focus);
        panel = column(12, "screen-editor");
        gtk_widget_set_visible(panel, false);
        auto* layer = cover(content);
        gtk_overlay_add_overlay(GTK_OVERLAY(layer), panel);
        g_signal_connect(layer, "get-child-position", G_CALLBACK(position), panel);

        auto* bar = add(panel, row(8));
        auto* heading = add(bar, grow(column(2)));
        add(heading, limit(label("终端文字", "title")));
        status = add(heading, limit(label("", "muted")));
        editor = text_view("", true);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        touch.attach(editor);
        gtk_accessible_update_property(GTK_ACCESSIBLE(editor), GTK_ACCESSIBLE_PROPERTY_LABEL, "终端文字", -1);
        auto* all = add(bar, button("复制全部", nullptr, nullptr, [this] { copy_text(false); }, "chip"));
        auto* selected = add(
            bar, button("复制选中", "edit-copy-symbolic", nullptr, [this] { copy_text(true); }, "insert"));
        for (auto* b : {all, selected})
            gtk_widget_set_focus_on_click(b, false);
        g_object_bind_property(buffer(editor), "has-selection", selected, "sensitive", G_BINDING_SYNC_CREATE);
        auto* cancel =
            add(bar, button(nullptr, "window-close-symbolic", "关闭", [this] { close(); }, "file-close"));
        gtk_accessible_update_property(GTK_ACCESSIBLE(cancel), GTK_ACCESSIBLE_PROPERTY_LABEL, "关闭终端文字",
                                       -1);
        gtk_widget_set_size_request(cancel, 44, 44);
        auto* area = add(panel, style(scroll(editor, 0, 0), "screen-text"));
        gtk_widget_set_vexpand(area, true);

        g_signal_connect_object(
            buffer(editor), "notify::cursor-position",
            G_CALLBACK(+[](GtkTextBuffer*, GParamSpec*, Widget label) { set(label, hint); }), status,
            G_CONNECT_DEFAULT);
        // Switching windows preserves the logical GTK focus. Moving between
        // controls inside the editor must also leave the selection intact.
        g_signal_connect(window, "notify::focus-widget",
                         G_CALLBACK(+[](GtkWindow* w, GParamSpec*, gpointer data) {
                             auto& self = *static_cast<ScreenEditor*>(data);
                             auto* focus = gtk_window_get_focus(w);
                             if (self.open() && (!focus || !gtk_widget_is_ancestor(focus, self.panel)))
                                 self.dismiss();
                         }),
                         this);
        g_signal_connect(window, "notify::is-active",
                         G_CALLBACK(+[](GtkWindow* w, GParamSpec*, gpointer data) {
                             auto& self = *static_cast<ScreenEditor*>(data);
                             if (!gtk_window_is_active(w) && self.open())
                                 self.close();
                         }),
                         this);
        return layer;
    }

    bool open() const { return panel && gtk_widget_get_visible(panel); }

    void copy(TerminalView& page) {
        if (page.copy_selection())
            return;
        auto text = page.screen_text();
        // VTE pads unused screen rows with newlines, even at an empty prompt.
        while (text.ends_with('\n'))
            text.pop_back();
        gtk_text_buffer_set_text(buffer(editor), text.c_str(), -1);
        select_text(editor, 0, 0);
        set(status, hint);
        gtk_widget_set_visible(panel, true);
        gtk_widget_grab_focus(editor);
    }

    bool key(guint key, GdkModifierType mods) {
        if (key == GDK_KEY_Escape)
            close();
        else if (gdk_keyval_to_lower(key) == GDK_KEY_c &&
                 (mods & gtk_accelerator_get_default_mod_mask()) == (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
            copy_text(true);
        else
            return false;
        return true;
    }
};
} // namespace vtepilot::ui
