#pragma once
#include "markdown.hpp"
#include <termios.h>

namespace vtepilot {
enum Surface { Base, Top, Tile, Selected, Question, Compose, Warning };

enum class RowTool { none, message, fill, review };

struct Row {
    Line line;
    Surface bg = Base;
    int action = 0;
    RowTool tool = RowTool::none;
    int message = -1;
};

struct Key {
    string name, text, raw;
    bool pasted = false;
    int x = -1, y = -1;

    explicit Key(string n, string t = {}, int col = -1, int row = -1)
        : name(std::move(n)), text(std::move(t)), x(col), y(row) {}
};

class Decoder {
    string input, paste;
    bool pasting = false;
    Millis esc = 0;

public:
    vector<Key> feed(string_view bytes);

    bool pending_escape() const { return esc != 0; }
};

class Editor {
public:
    string value;
    size_t cursor = 0;

    void clear() {
        value.clear();
        cursor = 0;
    }

    void set(string s) {
        value = std::move(s);
        cursor = value.size();
    }

    bool edit(const Key& k);
    vector<Line> lines(int cols, int limit, int& x, int& y) const;
};

class Screen {
    termios saved{};
    vector<string> last;
    std::pair<int, int> cursor{-2, -2};
    bool extended, colors, rgb;
    string paint(const Row&, int width) const;

public:
    int cols = 80, rows = 24;
    Screen();

    const termios* initial() const { return &saved; }

    Screen(const Screen&) = delete;
    ~Screen();
    void resize();
    string copy_text(string_view value) const;
    void draw(const vector<Row>& frame, int cursor_x, int cursor_y, int split = 0,
              const vector<Row>& right = {});
};

string repeat(string_view s, int n);
Line aligned(const Line& left, const Line& right, int room);
} // namespace vtepilot
