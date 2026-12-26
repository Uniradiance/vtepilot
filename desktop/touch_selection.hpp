#pragma once
#include "widgets.hpp"

namespace vtepilot::ui {
// Long press selects a word. Dragging farther extends it in either direction.
// Until the long press succeeds, leave ordinary taps and swipes to GTK.
class TouchSelection {
    Widget sheet;
    GtkGesture* hold;
    int anchor = 0, word_end = 0;

    int label_offset(GtkLabel* l, double x, double y, bool begin) {
        auto* layout = gtk_label_get_layout(l);
        int left, top, index, trailing;
        gtk_label_get_layout_offsets(l, &left, &top);
        pango_layout_xy_to_index(layout, (x - left) * PANGO_SCALE, (y - top) * PANGO_SCALE, &index,
                                 &trailing);
        const char* text = gtk_label_get_text(l);
        const int pos = g_utf8_pointer_to_offset(text, text + index);
        if (!begin)
            return pos + trailing;
        int n;
        const auto* attrs = pango_layout_get_log_attrs_readonly(layout, &n);
        anchor = std::clamp(pos, 0, std::max(0, n - 2));
        word_end = std::min(anchor + 1, n - 1);
        while (anchor > 0 && !attrs[anchor].is_word_boundary)
            --anchor;
        while (word_end < n - 1 && !attrs[word_end].is_word_boundary)
            ++word_end;
        return anchor;
    }

    int view_offset(GtkTextView* view, double x, double y, bool begin) {
        int bx, by, trailing;
        GtkTextIter hit;
        gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, x, y, &bx, &by);
        gtk_text_view_get_iter_at_position(view, &hit, &trailing, bx, by);
        if (!begin)
            return gtk_text_iter_get_offset(&hit) + trailing;
        if (gtk_text_iter_is_end(&hit))
            gtk_text_iter_backward_cursor_position(&hit);
        auto end = hit;
        if (gtk_text_iter_inside_word(&hit)) {
            if (!gtk_text_iter_starts_word(&hit))
                gtk_text_iter_backward_word_start(&hit);
            gtk_text_iter_forward_word_end(&end);
        } else
            gtk_text_iter_forward_cursor_position(&end);
        anchor = gtk_text_iter_get_offset(&hit);
        word_end = gtk_text_iter_get_offset(&end);
        return anchor;
    }

    void select(double x, double y, bool begin) {
        auto* w = begin ? gtk_widget_pick(sheet, x, y, GTK_PICK_DEFAULT) : focused();
        if (!(GTK_IS_LABEL(w) && gtk_label_get_selectable(GTK_LABEL(w))) &&
            !(GTK_IS_TEXT_VIEW(w) && (w == sheet || !gtk_text_view_get_editable(GTK_TEXT_VIEW(w)))))
            return;
        graphene_point_t point{float(x), float(y)}, local;
        if (!gtk_widget_compute_point(sheet, w, &point, &local))
            return;
        if (begin) {
            if (!gtk_gesture_set_state(hold, GTK_EVENT_SEQUENCE_CLAIMED))
                return;
            gtk_widget_grab_focus(w);
        }
        const int pos = GTK_IS_LABEL(w) ? label_offset(GTK_LABEL(w), local.x, local.y, begin)
                                        : view_offset(GTK_TEXT_VIEW(w), local.x, local.y, begin);
        select_text(w, std::min(anchor, pos), std::max(word_end, pos));
    }

public:
    bool holding() const { return gtk_gesture_is_recognized(hold); }

    Widget focused() const {
        auto* root = gtk_widget_get_root(sheet);
        auto* w = root ? gtk_root_get_focus(root) : nullptr;
        return w && (w == sheet || gtk_widget_is_ancestor(w, sheet)) ? w : nullptr;
    }

    Widget selection() const {
        auto* w = focused();
        if (GTK_IS_LABEL(w) && gtk_label_get_selection_bounds(GTK_LABEL(w), nullptr, nullptr))
            return w;
        if (GTK_IS_TEXT_VIEW(w) && gtk_text_buffer_get_has_selection(buffer(w)))
            return w;
        return nullptr;
    }

    void attach(Widget content) {
        sheet = content;
        hold = gtk_gesture_long_press_new();
        gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(hold), true);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(hold), GTK_PHASE_CAPTURE);
        g_signal_connect(hold, "pressed", G_CALLBACK(+[](GtkGesture*, double x, double y, gpointer data) {
                             static_cast<TouchSelection*>(data)->select(x, y, true);
                         }),
                         this);
        g_signal_connect(hold, "update", G_CALLBACK(+[](GtkGesture* g, GdkEventSequence* seq, gpointer data) {
                             double x;
                             double y;
                             if (gtk_gesture_get_sequence_state(g, seq) == GTK_EVENT_SEQUENCE_CLAIMED &&
                                 gtk_gesture_get_point(g, seq, &x, &y))
                                 static_cast<TouchSelection*>(data)->select(x, y, false);
                         }),
                         this);
        gtk_widget_add_controller(sheet, GTK_EVENT_CONTROLLER(hold));
        // An editable view handles taps itself to position the caret.
        if (GTK_IS_TEXT_VIEW(sheet))
            return;
        g_signal_connect(hold, "end", G_CALLBACK(+[](GtkGesture* g, GdkEventSequence* seq, gpointer data) {
                             auto* event = gtk_gesture_get_last_event(g, seq);
                             if (event && gdk_event_get_event_type(event) == GDK_TOUCH_END &&
                                 gtk_gesture_get_sequence_state(g, seq) == GTK_EVENT_SEQUENCE_NONE) {
                                 if (auto* w = static_cast<TouchSelection*>(data)->selection())
                                     select_text(w, 0, 0);
                             }
                         }),
                         this);
    }
};
} // namespace vtepilot::ui
