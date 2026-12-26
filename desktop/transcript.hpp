#pragma once
#include "touch_selection.hpp"

namespace vtepilot::ui {
// One scroll owner for the whole conversation. GTK handles kinetic scrolling,
// including drags that start on a selectable label.
class Transcript {
    Widget latest, copy;
    GtkAdjustment* position;
    TouchSelection touch;
    guint idle = 0;
    bool following = true, mouse_down = false;

    double bottom() const {
        return gtk_adjustment_get_upper(position) - gtk_adjustment_get_page_size(position);
    }

    bool pressed() const { return mouse_down || touch.holding(); }

    bool at_bottom() const { return bottom() - gtk_adjustment_get_value(position) < 0.5; }

    void follow() {
        if (!following || idle || at_bottom())
            return;
        // The adjustment changes during allocation. A press, a new selection or
        // even a small upward scroll can supersede this request before idle.
        idle = g_idle_add(
            +[](gpointer data) -> gboolean {
                auto& self = *static_cast<Transcript*>(data);
                self.idle = 0;
                if (self.following && !self.pressed() && !self.touch.selection())
                    gtk_adjustment_set_value(self.position, self.bottom());
                return G_SOURCE_REMOVE;
            },
            this);
    }

public:
    Widget build(Widget window, Widget content, Widget tabs) {
        auto* overlay = gtk_overlay_new();
        auto* chat = scroll(centered(content), 75, 0);
        gtk_overlay_set_child(GTK_OVERLAY(overlay), chat);
        auto* scroller = GTK_SCROLLED_WINDOW(chat);
        auto* viewport = gtk_scrolled_window_get_child(scroller);
        // Focusing a tall paragraph by pointer must not scroll to its first line.
        g_object_bind_property(window, "focus-visible", viewport, "scroll-to-focus", G_BINDING_SYNC_CREATE);
        touch.attach(content);
        auto* pointer = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(pointer, GTK_PHASE_CAPTURE);
        g_signal_connect(
            pointer, "event",
            G_CALLBACK(+[](GtkEventControllerLegacy*, GdkEvent* e, gpointer data) -> gboolean {
                auto& self = *static_cast<Transcript*>(data);
                auto type = gdk_event_get_event_type(e);
                if ((type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE) &&
                    gdk_button_event_get_button(e) == GDK_BUTTON_PRIMARY)
                    self.mouse_down = type == GDK_BUTTON_PRESS;
                if (type == GDK_GRAB_BROKEN ||
                    (type == GDK_MOTION_NOTIFY && !(gdk_event_get_modifier_state(e) & GDK_BUTTON1_MASK)))
                    self.mouse_down = false;
                return GDK_EVENT_PROPAGATE;
            }),
            this);
        gtk_widget_add_controller(chat, pointer);

        copy = add(tabs, button(
                             "复制选中", "edit-copy-symbolic", "复制选中的文字",
                             [this] {
                                 if (auto* w = touch.selection())
                                     g_signal_emit_by_name(w, "copy-clipboard");
                             },
                             "tab"));
        gtk_widget_set_focus_on_click(copy, false);
        gtk_widget_set_visible(copy, false);
        latest = button(nullptr, "go-bottom-symbolic", "回到最新消息", [this] { to_bottom(); }, "chip");
        gtk_widget_set_focus_on_click(latest, false);
        gtk_widget_set_halign(latest, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(latest, GTK_ALIGN_END);
        gtk_widget_set_margin_bottom(latest, 10);
        gtk_widget_set_visible(latest, false);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), latest);

        position = gtk_scrolled_window_get_vadjustment(scroller);
        g_signal_connect(position, "changed", G_CALLBACK(+[](GtkAdjustment*, gpointer data) {
                             static_cast<Transcript*>(data)->follow();
                         }),
                         this);
        g_signal_connect(position, "value-changed", G_CALLBACK(+[](GtkAdjustment*, gpointer data) {
                             auto& self = *static_cast<Transcript*>(data);
                             self.following = self.at_bottom();
                         }),
                         this);
        return overlay;
    }

    // Avoid changing the drag anchor mid-gesture. A selection in an earlier
    // message or a drag on the scrollbar can leave the preview running.
    bool selecting(Widget preview) const {
        auto* w = touch.focused();
        return pressed() && w && gtk_widget_is_ancestor(w, preview);
    }

    void update() {
        const bool selected = touch.selection() != nullptr;
        gtk_widget_set_visible(copy, selected);
        if (selected)
            following = false;
        else if (at_bottom())
            following = true;
        if (!pressed())
            follow();
        gtk_widget_set_visible(latest, !following && !at_bottom());
    }

    void to_bottom() {
        if (auto* w = touch.selection())
            select_text(w, 0, 0);
        following = true;
        follow();
    }

    void disconnect() {
        g_signal_handlers_disconnect_by_data(position, this);
        if (idle)
            g_source_remove(idle);
    }
};
} // namespace vtepilot::ui
