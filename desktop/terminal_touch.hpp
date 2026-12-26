#pragma once
#include "touch_mode.hpp"
#include "widgets.hpp"
#include <utility>

namespace vtepilot::ui {
// Measure motion from the initial contact. Keep a swipe in the pane where
// it started even when the finger crosses a tmux divider or a TUI toolbar.
class TerminalTouch {
public:
    struct Grid {
        int width, height, columns, rows;
    };

private:
    struct Cell {
        int col, row;
        bool operator==(const Cell&) const = default;
    };

    enum class State { ignored, pressed, scrolling, selecting, dragging };
    State state = State::ignored;
    TouchMode mode;
    Grid grid{};
    Cell origin{}, cursor{};
    guint32 pressed_at = 0;
    double x = 0, y = 0, last = 0, remainder = 0;
    bool local = false;

    Cell cell(double dx, double dy) const {
        return {std::clamp(int((x + dx) / grid.width) + 1, 1, grid.columns),
                std::clamp(int((y + dy) / grid.height) + 1, 1, grid.rows)};
    }

    string mouse(Cell at, int button, bool release = false) const {
        if (mode.target == TouchTarget::sgr_mouse)
            return "\x1b[<" + std::to_string(button) + ";" + std::to_string(at.col) + ";" +
                   std::to_string(at.row) + (release ? "m" : "M");
        if (at.col > 223 || at.row > 223)
            return {};
        return string("\x1b[M") + char(32 + (release ? 3 : button)) + char(32 + at.col) + char(32 + at.row);
    }

    string scroll(Widget view, double dy) {
        const double delta = dy - last;
        last = dy;
        if (local) {
            // Reverse immediately at either boundary, even during streaming.
            auto* pos = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
            gtk_adjustment_set_value(pos, gtk_adjustment_get_value(pos) - delta);
            return {};
        }
        if (delta * remainder < 0)
            remainder = 0;
        remainder += delta;
        const int steps = int(remainder / grid.height);
        remainder -= steps * grid.height;
        if (!steps)
            return {};
        string event;
        if (mode.mouse())
            event = mouse(origin, steps > 0 ? 64 : 65);
        else if (mode.target == TouchTarget::arrows || mode.target == TouchTarget::app_arrows) {
            event = mode.target == TouchTarget::app_arrows ? "\x1bO" : "\x1b[";
            event += steps > 0 ? 'A' : 'B';
        }
        string bytes;
        for (int i = 0; i < std::min(std::abs(steps), grid.rows); ++i)
            bytes += event;
        return bytes;
    }

public:
    void begin(Widget view, TouchMode current, Grid dimensions, double at_x, double at_y, guint32 time) {
        mode = current;
        grid = dimensions;
        state = State::pressed;
        pressed_at = time;
        x = at_x;
        y = at_y;
        last = remainder = 0;
        origin = cursor = cell(0, 0);
        auto* pos = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
        local =
            mode.target == TouchTarget::history ||
            gtk_adjustment_get_value(pos) < gtk_adjustment_get_upper(pos) - gtk_adjustment_get_page_size(pos);
    }

    string move(Widget view, TouchMode current, double dx, double dy, guint32 time) {
        if (current != mode)
            state = State::ignored;
        string bytes;
        if (state == State::pressed) {
            if (!gtk_drag_check_threshold(view, 0, 0, dx, dy))
                return {};
            // Decide once, when motion first exceeds the jitter threshold.
            // A slow swipe must never turn into a selection halfway through.
            const bool held = time - pressed_at >= 400;
            if (held && local)
                state = State::selecting;
            else if (held && mode.drag) {
                bytes = mouse(origin, 0);
                state = bytes.empty() ? State::ignored : State::dragging;
            } else
                state = std::abs(dy) >= std::abs(dx) ? State::scrolling : State::ignored;
        }
        if (state == State::scrolling)
            return scroll(view, dy);
        if (state == State::dragging) {
            auto next = cell(dx, dy);
            if (next != cursor) {
                auto motion = mouse(next, 32);
                if (!motion.empty()) {
                    cursor = next;
                    bytes += motion;
                }
            }
        }
        return bytes;
    }

    bool tap() const { return state == State::pressed; }

    bool selecting() const { return state == State::selecting; }

    graphene_point_t point(double dx = 0, double dy = 0) const { return {float(x + dx), float(y + dy)}; }

    bool dragging() const { return state == State::dragging; }

    string finish(TouchMode current, bool cancelled = false) {
        auto prior = std::exchange(state, State::ignored);
        if (current != mode || local || !mode.mouse())
            return {};
        if (prior == State::dragging)
            return mouse(cursor, 0, true);
        if (!cancelled && prior == State::pressed)
            return mouse(origin, 0) + (mode.release ? mouse(origin, 0, true) : "");
        return {};
    }
};
} // namespace vtepilot::ui
