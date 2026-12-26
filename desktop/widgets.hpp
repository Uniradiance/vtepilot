#pragma once
#include "links.hpp"
#include "markdown.hpp"
#include <gtk/gtk.h>
#include <cmath>

namespace vtepilot::ui {
using Widget = GtkWidget*;
using Action = std::function<void()>;

inline Widget style(Widget w, const char* name) {
    if (name)
        gtk_widget_add_css_class(w, name);
    return w;
}

inline Widget grow(Widget w) {
    gtk_widget_set_hexpand(w, true);
    return w;
}

inline Widget add(Widget box, Widget child) {
    gtk_box_append(GTK_BOX(box), child);
    return child;
}

inline Widget row(int gap = 8, const char* css = nullptr) {
    return style(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, gap), css);
}

inline Widget column(int gap = 8, const char* css = nullptr) {
    return style(gtk_box_new(GTK_ORIENTATION_VERTICAL, gap), css);
}

// Only request space for the main pane and the compact titlebar button.
// The sidebar takes a column when there is room, otherwise it covers the left
// edge of the pane. The titlebar swaps its brand for the button when cramped.
struct SidebarRow {
    Widget content, panel;
    Widget toggle = nullptr, shade = nullptr;

    static int minimum(Widget w) {
        int value = 0;
        if (w)
            gtk_widget_measure(w, GTK_ORIENTATION_HORIZONTAL, -1, &value, nullptr, nullptr, nullptr);
        return value;
    }

    bool fits(int width) const {
        return gtk_widget_get_visible(panel) && width >= minimum(panel) + minimum(content);
    }

    void measure(GtkOrientation axis, int size, int* min, int* natural, int* mb, int* nb) const {
        if (axis == GTK_ORIENTATION_HORIZONTAL) {
            gtk_widget_measure(content, axis, -1, min, natural, mb, nb);
            const int extra = minimum(toggle);
            *min += extra;
            *natural += extra;
            return;
        }
        if (size >= 0)
            size -= minimum(fits(size) ? panel : toggle);
        gtk_widget_measure(content, axis, size, min, natural, mb, nb);
        for (auto* w : {panel, toggle}) {
            if (!w)
                continue;
            int child_min, child_nat;
            gtk_widget_measure(w, axis, -1, &child_min, &child_nat, nullptr, nullptr);
            *min = std::max(*min, child_min);
            *natural = std::max(*natural, child_nat);
        }
    }

    void allocate(int width, int height, int baseline) const {
        const bool inline_panel = fits(width);
        const int left = minimum(inline_panel ? panel : toggle);
        GtkAllocation area{left, 0, width - left, height};
        gtk_widget_size_allocate(content, &area, baseline);
        if (toggle) {
            gtk_widget_set_child_visible(toggle, !inline_panel);
            gtk_widget_set_child_visible(panel, inline_panel);
            if (!inline_panel)
                gtk_widget_allocate(toggle, left, height, baseline, nullptr);
        }
        if (shade) {
            const bool overlay = gtk_widget_get_visible(panel) && !inline_panel;
            gtk_widget_set_child_visible(shade, overlay);
            if (overlay)
                gtk_widget_allocate(shade, width, height, baseline, nullptr);
        }
        if (gtk_widget_should_layout(panel))
            gtk_widget_allocate(panel, minimum(panel), height, baseline, nullptr);
    }

    static SidebarRow& from(Widget box) {
        return *static_cast<SidebarRow*>(g_object_get_data(G_OBJECT(box), "sidebar-row"));
    }

    Widget build() const {
        auto* box = row(0);
        for (auto* child : {toggle, content, shade, panel})
            if (child)
                add(box, child);
        g_object_set_data_full(G_OBJECT(box), "sidebar-row", new SidebarRow(*this),
                               [](gpointer data) { delete static_cast<SidebarRow*>(data); });
        auto* layout = gtk_custom_layout_new(
            [](Widget) { return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH; },
            [](Widget w, GtkOrientation axis, int size, int* min, int* natural, int* mb, int* nb) {
                from(w).measure(axis, size, min, natural, mb, nb);
            },
            [](Widget w, int width, int height, int baseline) { from(w).allocate(width, height, baseline); });
        gtk_widget_set_layout_manager(box, layout);
        return box;
    }
};

// Keep the transcript and input on the same readable measure without making
// wide-window margins part of the next minimum window size.
inline Widget centered(Widget child) {
    auto* box = column(0);
    add(box, child);
    auto* layout = gtk_custom_layout_new(
        [](Widget) { return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH; },
        [](Widget w, GtkOrientation axis, int size, int* min, int* natural, int* mb, int* nb) {
            if (axis == GTK_ORIENTATION_VERTICAL && size >= 0)
                size = std::min(size, 776);
            gtk_widget_measure(gtk_widget_get_first_child(w), axis, size, min, natural, mb, nb);
            if (axis == GTK_ORIENTATION_HORIZONTAL)
                *natural = std::max(*min, std::min(*natural, 776));
        },
        [](Widget w, int width, int height, int baseline) {
            int size = std::min(width, 776);
            GtkAllocation bounds{(width - size) / 2, 0, size, height};
            gtk_widget_size_allocate(gtk_widget_get_first_child(w), &bounds, baseline);
        });
    gtk_widget_set_layout_manager(box, layout);
    return box;
}

inline void clear(Widget box) {
    while (auto* w = gtk_widget_get_first_child(box))
        gtk_box_remove(GTK_BOX(box), w);
}

inline Widget label(const string& text, const char* css = nullptr) {
    auto* w = style(gtk_label_new(text.c_str()), css);
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    return w;
}

inline Widget limit(Widget w) {
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(w), 45);
    return w;
}

// Let the surrounding scroller and long press handle touch first. The
// built-in selection gestures otherwise start a mouse drag on selected text.
inline void touch_scroll(Widget w) {
    auto* touch = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(touch, GTK_PHASE_CAPTURE);
    g_signal_connect(touch, "event",
                     G_CALLBACK(+[](GtkEventControllerLegacy*, GdkEvent* e, gpointer) -> gboolean {
                         return gdk_event_get_event_type(e) == GDK_TOUCH_BEGIN;
                     }),
                     nullptr);
    gtk_widget_add_controller(w, touch);
}

inline Widget prose(const string& text, const char* css = nullptr) {
    auto* w = label(text, css);
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(w), true);
    gtk_label_set_natural_wrap_mode(GTK_LABEL(w), GTK_NATURAL_WRAP_WORD);
    touch_scroll(w);
    return w;
}

inline Widget markup_prose(const string& markup, const char* css) {
    auto* w = prose("", css);
    gtk_label_set_markup(GTK_LABEL(w), markup.c_str());
    return w;
}

inline void set(Widget w, const string& text) {
    if (text != gtk_label_get_text(GTK_LABEL(w)))
        gtk_label_set_text(GTK_LABEL(w), text.c_str());
}

inline Widget icon(const char* name) {
    return gtk_image_new_from_icon_name(name);
}

inline void on_action(Widget w, const char* signal, Action fn) {
    g_signal_connect_data(w, signal, G_CALLBACK(+[](GtkWidget*, gpointer data) {
        // Actions can remove their own widget.
        auto call = *static_cast<Action*>(data);
        call();
    }), new Action(std::move(fn)), [](gpointer data, GClosure*) {
        delete static_cast<Action*>(data);
    }, G_CONNECT_DEFAULT);
}

inline Widget button(const char* title, const char* symbol, const char* tip, Action fn,
                     const char* css = "flat") {
    auto* w = style(gtk_button_new(), css);
    if (symbol && title) {
        auto* content = row(6);
        add(content, icon(symbol));
        add(content, label(title));
        gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
        gtk_button_set_child(GTK_BUTTON(w), content);
    } else if (symbol)
        gtk_button_set_icon_name(GTK_BUTTON(w), symbol);
    else if (title)
        gtk_button_set_label(GTK_BUTTON(w), title);
    if (tip)
        gtk_widget_set_tooltip_text(w, tip);
    gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
    if (fn)
        on_action(w, "clicked", std::move(fn));
    return w;
}

inline Widget dismiss_shade(const char* title, Action close) {
    auto* shade = button(nullptr, nullptr, nullptr, std::move(close), "shade");
    gtk_widget_set_valign(shade, GTK_ALIGN_FILL);
    gtk_widget_set_focusable(shade, false);
    gtk_accessible_update_property(GTK_ACCESSIBLE(shade), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    return shade;
}

inline Widget scroll(Widget contents, int min_height, int max_height) {
    auto* w = gtk_scrolled_window_new();
    auto* scroller = GTK_SCROLLED_WINDOW(w);
    gtk_scrolled_window_set_policy(scroller, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    if (min_height > 0)
        gtk_scrolled_window_set_min_content_height(scroller, min_height);
    if (max_height > 0) {
        gtk_scrolled_window_set_max_content_height(scroller, max_height);
        gtk_scrolled_window_set_propagate_natural_height(scroller, true);
    }
    gtk_scrolled_window_set_child(scroller, contents);
    return w;
}

inline GtkTextBuffer* buffer(Widget view) {
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
}

inline string contents(Widget view) {
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer(view), &a, &b);
    char* s = gtk_text_buffer_get_text(buffer(view), &a, &b, false);
    string result(s);
    g_free(s);
    return result;
}

inline Widget text_view(const string& text, bool edit = false) {
    auto* w = gtk_text_view_new();
    auto* view = GTK_TEXT_VIEW(w);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_editable(view, edit);
    gtk_text_view_set_cursor_visible(view, edit);
    gtk_text_view_set_monospace(view, !edit);
    gtk_text_view_set_accepts_tab(view, false);
    if (!edit)
        touch_scroll(w);
    gtk_text_buffer_set_text(buffer(w), text.c_str(), -1);
    return w;
}

inline string markup_for(const Line& line, bool links) {
    string markup;
    const string* href = nullptr;
    bool anchor = false;
    for (const auto& span : line.spans) {
        // Keep one anchor around a formatted label and its visible destination.
        if (links && href != span.face.href.get()) {
            if (anchor)
                markup += "</a>";
            href = span.face.href.get();
            anchor = href && valid_web_url(*href);
            if (anchor)
                markup += "<a href=\"" + escaped_markup(*href) + "\">";
        }
        auto t = links && !href ? web_markup(span.text) : escaped_markup(span.text);
        const int f = span.face.flags;
        // Inherit the label's current foreground, including when the theme changes.
        if (f & Code)
            t = "<span font_family='monospace' background='#7894cb' background_alpha='15%'>" + t + "</span>";
        if (f & Bold)
            t = "<b>" + t + "</b>";
        if (f & Italic)
            t = "<i>" + t + "</i>";
        if (f & Strike)
            t = "<s>" + t + "</s>";
        if (f & Underline)
            t = "<u>" + t + "</u>";
        markup += t;
    }
    if (anchor)
        markup += "</a>";
    return markup;
}

inline void select_text(Widget w, int first, int last) {
    if (GTK_IS_LABEL(w))
        gtk_label_select_region(GTK_LABEL(w), first, last);
    else {
        GtkTextIter a, b;
        gtk_text_buffer_get_iter_at_offset(buffer(w), &a, first);
        gtk_text_buffer_get_iter_at_offset(buffer(w), &b, last);
        gtk_text_buffer_select_range(buffer(w), &a, &b);
    }
}

// GTK uses character offsets. A closing Markdown delimiter can move the
// selected text within its block.
struct TextSelection {
    int first = 0, last = 0;
    string text;

    explicit TextSelection(Widget w) {
        if (GTK_IS_LABEL(w) && gtk_label_get_selection_bounds(GTK_LABEL(w), &first, &last)) {
            const auto* value = gtk_label_get_text(GTK_LABEL(w));
            text.assign(g_utf8_offset_to_pointer(value, first), g_utf8_offset_to_pointer(value, last));
        } else if (GTK_IS_TEXT_VIEW(w)) {
            GtkTextIter a, b;
            if (gtk_text_buffer_get_selection_bounds(buffer(w), &a, &b)) {
                first = gtk_text_iter_get_offset(&a);
                last = gtk_text_iter_get_offset(&b);
                g_autofree char* value = gtk_text_buffer_get_text(buffer(w), &a, &b, false);
                text = value;
            }
        }
    }

    void restore(Widget w, const char* value) const {
        if (text.empty())
            return;
        int start = first;
        if (g_utf8_strlen(value, -1) < last ||
            !string_view(g_utf8_offset_to_pointer(value, first)).starts_with(text)) {
            string_view plain(value);
            auto at = plain.find(text);
            if (at == string_view::npos || at != plain.rfind(text))
                return;
            start = g_utf8_pointer_to_offset(value, value + at);
        }
        select_text(w, start, start + last - first);
    }
};

inline void update_prose(Widget w, const string& value, bool markup = false) {
    auto* l = GTK_LABEL(w);
    if (value == gtk_label_get_label(l) && markup == bool(gtk_label_get_use_markup(l)))
        return;
    TextSelection range(w);
    if (markup)
        gtk_label_set_markup(l, value.c_str());
    else
        gtk_label_set_text(l, value.c_str());
    range.restore(w, gtk_label_get_text(l));
}

inline Widget snippet_text(Widget pane) {
    auto* w = gtk_widget_get_last_child(pane);
    return GTK_IS_SCROLLED_WINDOW(w) ? gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(w)) : w;
}

inline void snippet(Widget pane, const Block& b) {
    auto* bar = gtk_widget_get_first_child(pane);
    const auto& code = b.source;
    if (!bar) {
        bar = add(pane, row(4));
        add(bar, grow(limit(label("", "lang"))));
        add(bar, button(nullptr, "edit-copy-symbolic", "复制代码", [pane] {
                auto* text = snippet_text(pane);
                gdk_clipboard_set_text(gtk_widget_get_clipboard(pane),
                                       GTK_IS_LABEL(text) ? gtk_label_get_text(GTK_LABEL(text))
                                                          : contents(text).c_str());
            }));
    }
    set(gtk_widget_get_first_child(bar), b.language.empty() ? "代码" : b.language);
    const bool large = !b.action && (code.size() > 2048 || std::count(code.begin(), code.end(), '\n') > 8);
    auto* view = snippet_text(pane);
    if (view == bar || large != bool(GTK_IS_TEXT_VIEW(view))) {
        // A growing fence can cross the threshold for an inner scroller.
        TextSelection range(view);
        const bool focused = gtk_widget_has_focus(view);
        if (view != bar)
            gtk_box_remove(GTK_BOX(pane), gtk_widget_get_last_child(pane));
        view = large ? text_view(code) : prose(code, "code");
        add(pane, large ? scroll(view, 190, 210) : view);
        if (focused)
            gtk_widget_grab_focus(view);
        range.restore(view, code.c_str());
    } else if (!large)
        update_prose(view, code);
    else {
        const auto old = contents(view);
        if (code == old)
            return;
        auto* buf = buffer(view);
        TextSelection range(view);
        if (code.starts_with(old)) {
            GtkTextIter tail;
            gtk_text_buffer_get_end_iter(buf, &tail);
            gtk_text_buffer_insert(buf, &tail, code.c_str() + old.size(), -1);
        } else
            gtk_text_buffer_set_text(buf, code.c_str(), -1);
        range.restore(view, code.c_str());
    }
}

// Reconcile a preview in place, including the last, still growing block.
// A retry or a Markdown reinterpretation can also shorten or replace the tail.
inline void document(Widget body, const vector<Block>& blocks,
                     std::function<void(Widget, int, const string&)> actions) {
    auto* next = gtk_widget_get_first_child(body);
    auto trim_tail = [&] {
        while (next) {
            auto* w = next;
            next = gtk_widget_get_next_sibling(w);
            gtk_box_remove(GTK_BOX(body), w);
        }
    };
    auto take = [&](const char* css, auto create) {
        if (next && gtk_widget_has_css_class(next, css)) {
            auto* w = next;
            next = gtk_widget_get_next_sibling(w);
            return w;
        }
        trim_tail();
        return add(body, style(create(), css));
    };
    int widgets = 0;
    for (const auto& b : blocks) {
        if (++widgets > 420) {
            set(take("muted", [] { return label(""); }), "内容过长，剩余部分可在导出的笔记中查看。");
            break;
        }
        if (b.kind == Block::code) {
            auto* pane = take("snippet", [] { return column(4); });
            snippet(pane, b);
            // Only History can supply actions, once, for a successful final reply.
            if (actions && b.action) {
                auto* bar = gtk_widget_get_first_child(pane);
                if (needs_review(b.source))
                    add(bar, label("请检查风险", "warning"));
                actions(bar, b.action, b.source);
            }
        } else if (b.kind == Block::divider) {
            take("divider", [] { return gtk_separator_new(GTK_ORIENTATION_HORIZONTAL); });
        } else if (b.kind == Block::table) {
            auto* grid = GTK_GRID(take("table", gtk_grid_new));
            int y = 0;
            for (const auto& cells : b.cells) {
                int x = 0;
                for (const auto& line : cells) {
                    if (++widgets > 420 || x >= 8)
                        break;
                    auto* cell = gtk_grid_get_child_at(grid, x, y);
                    if (!cell) {
                        cell = prose("", y == 0 ? "th" : "td");
                        gtk_grid_attach(grid, cell, x, y, 1, 1);
                    }
                    update_prose(cell, markup_for(line, bool(actions)), true);
                    ++x;
                    gtk_widget_set_hexpand(cell, x == int(cells.size()));
                }
                while (auto* extra = gtk_grid_get_child_at(grid, x++, y))
                    gtk_grid_remove(grid, extra);
                ++y;
                if (widgets > 420 || cells.size() > 8) {
                    set(take("muted", [] { return label(""); }), "表格较大，完整内容见导出的笔记。");
                    break;
                }
            }
            while (gtk_grid_get_child_at(grid, 0, y))
                gtk_grid_remove_row(grid, y);
        } else {
            const char* css = b.kind == Block::heading ? "heading"
                              : b.kind == Block::quote ? "quote"
                                                       : "paragraph";
            auto* w = take(css, [] { return prose(""); });
            update_prose(w, markup_for(b.text, bool(actions)), true);
        }
    }
    trim_tail();
}
} // namespace vtepilot::ui
