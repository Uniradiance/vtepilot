#pragma once
#include "widgets.hpp"
#include <vte/vte.h>

namespace vtepilot::ui {
inline string terminal_range(VteTerminal* term, long row, long col, long end_row, long end_col) {
#if VTE_CHECK_VERSION(0, 72, 0)
    g_autofree char* text =
        vte_terminal_get_text_range_format(term, VTE_FORMAT_TEXT, row, col, end_row, end_col, nullptr);
#else
    g_autofree char* text =
        vte_terminal_get_text_range(term, row, col, end_row, end_col, nullptr, nullptr, nullptr);
#endif
    return text ? text : "";
}

inline string terminal_screen(VteTerminal* term) {
#if VTE_CHECK_VERSION(0, 76, 0)
    g_autofree char* text = vte_terminal_get_text_format(term, VTE_FORMAT_TEXT);
#else
    g_autofree char* text = vte_terminal_get_text(term, nullptr, nullptr, nullptr);
#endif
    return text ? text : "";
}

// VTE exposes its mouse selection for reading, but has no setter for an
// arbitrary range. Paint the touch range over the grid and let VTE extract
// the text, including combining marks and soft-wrapped lines.
class TerminalSelection {
    struct Cell {
        long row, col;
        auto operator<=>(const Cell&) const = default;
    };

    VteTerminal* term;
    GtkAdjustment* scroll;
    Widget highlight;
    long columns = 0, base = 0;
    std::optional<Cell> anchor;
    Cell first{}, end{};
    string selected;

    long top() const { return std::lround(gtk_adjustment_get_value(scroll)); }

    long height() const { return vte_terminal_get_char_height(term); }

    long bottom() const {
        return std::min(top() + gtk_widget_get_height(GTK_WIDGET(term)),
                        std::lround(gtk_adjustment_get_upper(scroll)));
    }

    // After clearing or trimming history, GTK's adjustment can start at
    // zero while VTE still numbers rows absolutely. The cursor is somewhere
    // in the last page. Usually it is on the last row, giving a single match.
    long history_base() const {
        long cursor;
        vte_terminal_get_cursor_position(term, nullptr, &cursor);
        const long total = std::lround(gtk_adjustment_get_upper(scroll)) / height();
        const long low = std::max(0L, cursor + 1 - total);
        const long high = cursor + vte_terminal_get_row_count(term) - total;
        if (low == high)
            return low;
        if (anchor && low <= base && base <= high)
            return base;
        const long start = top() / height(), stop = (bottom() + height() - 1) / height();
        const auto screen = terminal_screen(term);
        for (long offset = low; offset <= high; ++offset)
            if (terminal_range(term, offset + start, 0, offset + stop, 0) == screen)
                return offset;
        return -1;
    }

    Cell cell(graphene_point_t point) const {
        const long y = std::clamp(top() + long(point.y), top(), bottom() - 1);
        return {base + y / height(),
                std::clamp(long(point.x) / vte_terminal_get_char_width(term), 0L, columns - 1)};
    }

    bool wide(long row, long col) const { return width(terminal_range(term, row, col, row, col + 1)) == 2; }

    string read() const { return terminal_range(term, first.row, first.col, end.row, end.col); }

    void refresh() {
        if (!anchor)
            return;
        if (columns != vte_terminal_get_column_count(term) || read() != selected)
            return clear();
        // Once scrollback is full, the scrollbar can stay still while the
        // absolute row at its top advances with each new line.
        const auto offset = history_base();
        if (offset < 0 || offset > first.row)
            return clear();
        if (offset != base) {
            base = offset;
            gtk_widget_queue_draw(highlight);
        }
    }

    void draw(cairo_t* cr) const {
        graphene_point_t zero{}, origin;
        if (selected.empty() || !gtk_widget_compute_point(GTK_WIDGET(term), highlight, &zero, &origin))
            return;
        cairo_translate(cr, origin.x, origin.y);
        const long w = vte_terminal_get_char_width(term), h = height();
        cairo_rectangle(cr, 0, 0, columns * w, bottom() - top());
        cairo_clip(cr);
        for (long row = first.row; row <= end.row; ++row) {
            const long left = row == first.row ? first.col : 0;
            const long right = row == end.row ? end.col : columns;
            cairo_rectangle(cr, left * w, (row - base) * h - top(), (right - left) * w, h);
        }
        cairo_set_source_rgba(cr, 0.24, 0.46, 1.0, 0.30);
        cairo_fill(cr);
    }

public:
    Widget attach(Widget terminal, Widget scroller) {
        term = VTE_TERMINAL(terminal);
        scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(terminal));
        auto* layer = gtk_overlay_new();
        gtk_overlay_set_child(GTK_OVERLAY(layer), scroller);
        highlight = gtk_drawing_area_new();
        gtk_widget_set_can_target(highlight, false);
        gtk_widget_set_visible(highlight, false);
        gtk_overlay_add_overlay(GTK_OVERLAY(layer), highlight);
        gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(highlight),
            [](GtkDrawingArea*, cairo_t* cr, int, int, gpointer data) {
                static_cast<TerminalSelection*>(data)->draw(cr);
            },
            this, nullptr);
        g_signal_connect_object(scroll, "value-changed", G_CALLBACK(gtk_widget_queue_draw), highlight,
                                G_CONNECT_SWAPPED);
        g_signal_connect(term, "contents-changed", G_CALLBACK(+[](VteTerminal*, gpointer data) {
                             static_cast<TerminalSelection*>(data)->refresh();
                         }),
                         this);
        g_signal_connect(term, "selection-changed", G_CALLBACK(+[](VteTerminal* t, gpointer data) {
                             if (vte_terminal_get_has_selection(t))
                                 static_cast<TerminalSelection*>(data)->clear();
                         }),
                         this);
        return layer;
    }

    void disconnect() {
        g_signal_handlers_disconnect_by_data(term, this);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(highlight), nullptr, nullptr, nullptr);
    }

    void clear() {
        anchor.reset();
        selected.clear();
        gtk_widget_set_visible(highlight, false);
    }

    void begin(graphene_point_t point) {
        clear();
        gtk_widget_grab_focus(GTK_WIDGET(term));
        vte_terminal_unselect_all(term);
        columns = vte_terminal_get_column_count(term);
        if (columns > 0 && bottom() > top() && (base = history_base()) >= 0)
            anchor = cell(point);
    }

    void extend(graphene_point_t point) {
        if (!anchor || bottom() <= top())
            return;
        const auto cursor = cell(point);
        first = std::min(*anchor, cursor);
        end = std::max(*anchor, cursor);
        // Both ends include the touched cell, even on either half of a wide glyph.
        if (first.col && wide(first.row, first.col - 1))
            --first.col;
        end.col += wide(end.row, end.col) ? 2 : 1;
        selected = read();
        gtk_widget_set_visible(highlight, !selected.empty());
        gtk_widget_queue_draw(highlight);
    }

    bool active() const { return !selected.empty() || vte_terminal_get_has_selection(term); }

    string text() const {
        if (!selected.empty())
            return selected;
        g_autofree char* text = vte_terminal_get_text_selected(term, VTE_FORMAT_TEXT);
        return text ? text : "";
    }
};
} // namespace vtepilot::ui
