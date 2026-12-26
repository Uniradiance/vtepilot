#pragma once
#include "base.hpp"
#include <memory>

namespace vtepilot {
enum Tone { Normal, Muted, Cyan, Lavender, Green, Amber, Red, Blue, Bright, Rule, Dim, Pink };

enum Emphasis { Bold = 1, Italic = 2, Underline = 4, Strike = 8, Code = 16, Reverse = 32 };

struct Face {
    Tone tone = Normal;
    int flags = 0;
    // A Markdown link may contain several differently styled spans.
    std::shared_ptr<const string> href = {};
    bool operator==(const Face&) const = default;
};

struct Span {
    string text;
    Face face;
};

struct Line {
    vector<Span> spans;
    Line& add(string_view text, const Face& face);

    Line& add(string_view text, Tone tone = Normal, int flags = 0) { return add(text, Face{tone, flags}); }

    Line& append(const Line& other);
    string plain() const;
    int columns() const;
};

vector<Line> wrap(const Line&, int width);
Line highlight(string_view code);

struct Block {
    enum Kind { paragraph, heading, code, quote, divider, table, list } kind = paragraph;

    Line text;
    string language, source;
    vector<vector<Line>> cells;
    bool allowed = false;
    int action = 0;
};

vector<Block> markdown(string_view input, string_view shell, CommandPolicy policy = CommandPolicy::sidebar);
vector<Line> table_lines(const vector<vector<Line>>& rows, int width);
} // namespace vtepilot
