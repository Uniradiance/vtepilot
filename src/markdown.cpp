#include "markdown.hpp"
#include <md4c.h>
#include <numeric>

namespace vtepilot {
Line& Line::add(string_view s, const Face& f) {
    if (s.empty())
        return *this;
    if (!spans.empty() && spans.back().face == f)
        spans.back().text += s;
    else
        spans.push_back({string(s), f});
    return *this;
}

Line& Line::append(const Line& line) {
    for (const auto& s : line.spans)
        add(s.text, s.face);
    return *this;
}

string Line::plain() const {
    string s;
    for (const auto& x : spans)
        s += x.text;
    return s;
}

int Line::columns() const {
    int n = 0;
    for (const auto& x : spans)
        n += width(x.text);
    return n;
}

vector<Line> wrap(const Line& line, int cols) {
    cols = std::max(2, cols);
    vector<Line> result(1);
    int used = 0;
    for (const auto& part : line.spans) {
        string_view s = part.text;
        for (size_t pos = 0; pos < s.size();) {
            auto ch = rune(s, pos);
            if (ch.value == '\n') {
                result.emplace_back();
                used = 0;
                pos++;
                continue;
            }
            size_t end = pos + ch.len;
            int count = ch.columns;
            // Keep short Latin words intact, but wrap long tokens and CJK by cell.
            if (ch.value > 32 && ch.value < 127) {
                while (end < s.size() && s[end] > 32 && s[end] < 127 && count < cols) {
                    ++end;
                    ++count;
                }
            }
            if (used && used + count > cols) {
                result.emplace_back();
                used = 0;
            }
            result.back().add(s.substr(pos, end - pos), part.face);
            pos = end;
            used += count;
        }
    }
    return result;
}

Line highlight(string_view text) {
    Line line;
    bool command = true;
    for (size_t i = 0; i < text.size();) {
        char c = text[i];
        size_t end = i + 1;
        Tone tone = Normal;
        if (c == '#' && (i == 0 || text[i - 1] == ' ')) {
            tone = Muted;
            end = text.size();
        } else if (c == '\'' || c == '"') {
            tone = Green;
            while (end < text.size()) {
                char k = text[end++];
                if (k == c)
                    break;
                if (c == '"' && k == '\\' && end < text.size())
                    end++;
            }
            command = false;
        } else if (string_view("|&;<>()").find(c) != string_view::npos) {
            tone = Pink;
            command = true;
        } else if (c != ' ') {
            while (end < text.size() && string_view(" |&;<>()'\"").find(text[end]) == string_view::npos)
                ++end;
            tone = command ? Cyan : c == '-' ? Amber : c == '$' ? Lavender : Bright;
            command = false;
        }
        line.add(text.substr(i, end - i), tone, tone == Cyan ? Bold : 0);
        i = end;
    }
    return line;
}

namespace {
string attr(const MD_ATTRIBUTE& a) {
    return a.text ? string(a.text, a.size) : "";
}

struct Reader {
    string_view input, shell;
    CommandPolicy policy;
    vector<Block> blocks;
    Block block;
    vector<Face> faces{Face{}};
    vector<int> lists;
    int quotes = 0;
    char fence = 0;
    size_t first_code = string::npos;
    bool header = false, cell = false, is_code = false;
    string bullet;

    void finish_text() {
        if (block.text.spans.empty())
            return;
        if (quotes)
            block.kind = Block::quote;
        else if (!bullet.empty()) {
            block.kind = Block::list;
            Line body;
            body.add(bullet, Cyan, Bold).append(block.text);
            block.text = std::move(body);
            bullet.clear();
        }
        blocks.push_back(std::move(block));
        block = Block{};
    }

    void add(string_view s) {
        auto f = faces.back();
        if (header) {
            f.tone = Bright;
            f.flags |= Bold;
        }
        if (block.kind == Block::heading) {
            f.tone = Bright;
            f.flags |= Bold;
        }
        if (cell)
            block.cells.back().back().add(s, f);
        else
            block.text.add(s, f);
    }

    // md4c deliberately treats EOF as closing a fence. A terminal action
    // additionally requires the exact source lines and an explicit closer.
    bool complete() const {
        if (quotes || !fence || first_code == string::npos || !safe_offer(block.source, policy))
            return false;
        if (block.language != "sh" && block.language != shell)
            return false;
        auto before = input.substr(0, first_code);
        // md4c removes list indentation from code. Only accept the same spaces
        // on the opening fence, each source line and the closing fence.
        string_view indent;
        if (!lists.empty()) {
            if (policy != CommandPolicy::desktop)
                return false;
            indent = before.substr(before.rfind('\n') + 1);
            if (indent.empty() || indent.find_first_not_of(' ') != indent.npos)
                return false;
            before.remove_suffix(indent.size());
        }
        if (!before.ends_with("\n"))
            return false;
        before.remove_suffix(1);
        auto open = before.substr(before.rfind('\n') + 1);
        if (!open.starts_with(indent))
            return false;
        open.remove_prefix(indent.size());
        size_t n = open.find_first_not_of(fence);
        if (n == open.npos || n < 3 || trim(open.substr(n)) != block.language)
            return false;
        auto after = input.substr(first_code);
        for (const auto& line : split(block.source, '\n')) {
            auto end = after.find('\n');
            if (end == after.npos || after.substr(0, end) != line)
                return false;
            after.remove_prefix(end + 1);
            if (!after.starts_with(indent))
                return false;
            after.remove_prefix(indent.size());
        }
        if (!indent.empty() && !after.starts_with(fence))
            return false;
        string close = trim(after.substr(0, after.find('\n')));
        return close.size() >= n && close.find_first_not_of(fence) == close.npos;
    }

    int enter(MD_BLOCKTYPE type, void* detail) {
        if (blocks.size() > 8192 || lists.size() > 64 || quotes > 64)
            return 1;
        switch (type) {
        case MD_BLOCK_UL:
            finish_text();
            lists.push_back(-1);
            break;
        case MD_BLOCK_OL:
            finish_text();
            lists.push_back(int(static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start));
            break;
        case MD_BLOCK_LI:
            finish_text();
            if (!lists.empty()) {
                auto* d = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
                bullet = string(2 * std::min<size_t>(lists.size() - 1, 5), ' ');
                if (d->is_task)
                    bullet += d->task_mark == ' ' ? "□ " : "✓ ";
                else
                    bullet += lists.back() < 0 ? "• " : std::to_string(lists.back()++) + ". ";
            }
            break;
        case MD_BLOCK_H:
            finish_text();
            block.kind = Block::heading;
            break;
        case MD_BLOCK_QUOTE:
            finish_text();
            ++quotes;
            break;
        case MD_BLOCK_HR:
            finish_text();
            block.kind = Block::divider;
            blocks.push_back(block);
            block = Block{};
            break;
        case MD_BLOCK_CODE: {
            finish_text();
            auto* d = static_cast<MD_BLOCK_CODE_DETAIL*>(detail);
            fence = d->fence_char;
            first_code = string::npos;
            is_code = true;
            block.kind = Block::code;
            block.language = visible(attr(d->lang), false);
            break;
        }
        case MD_BLOCK_TABLE:
            finish_text();
            block.kind = Block::table;
            break;
        case MD_BLOCK_TR:
            block.cells.emplace_back();
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            if (block.cells.empty() || block.cells.back().size() > 128)
                return 1;
            cell = true;
            header = type == MD_BLOCK_TH;
            block.cells.back().emplace_back();
            break;
        default:
            break;
        }
        return 0;
    }

    int leave(MD_BLOCKTYPE type) {
        switch (type) {
        case MD_BLOCK_P:
        case MD_BLOCK_H:
        case MD_BLOCK_DOC:
            finish_text();
            break;
        case MD_BLOCK_LI:
            finish_text();
            bullet.clear();
            break;
        case MD_BLOCK_OL:
        case MD_BLOCK_UL:
            finish_text();
            if (!lists.empty())
                lists.pop_back();
            break;
        case MD_BLOCK_QUOTE:
            finish_text();
            --quotes;
            break;
        case MD_BLOCK_CODE:
            if (block.source.ends_with('\n'))
                block.source.pop_back();
            block.allowed = complete();
            block.source = visible(block.source);
            blocks.push_back(std::move(block));
            block = Block{};
            is_code = false;
            break;
        case MD_BLOCK_TD:
        case MD_BLOCK_TH:
            cell = header = false;
            break;
        case MD_BLOCK_TABLE:
            blocks.push_back(std::move(block));
            block = Block{};
            break;
        default:
            break;
        }
        return 0;
    }

    int span(MD_SPANTYPE type, void* detail) {
        if (faces.size() > 192)
            return 1;
        auto f = faces.back();
        switch (type) {
        case MD_SPAN_STRONG:
            f.tone = Bright;
            f.flags |= Bold;
            break;
        case MD_SPAN_EM:
            f.flags |= Italic;
            break;
        case MD_SPAN_CODE:
            f.tone = Amber;
            f.flags |= Code;
            break;
        case MD_SPAN_A: {
            f.tone = Blue;
            f.flags |= Underline;
            auto href = visible(attr(static_cast<MD_SPAN_A_DETAIL*>(detail)->href), false);
            const auto prefix = lower(string_view(href).substr(0, 8));
            if (prefix.starts_with("http://") || prefix.starts_with("https://"))
                f.href = std::make_shared<const string>(std::move(href));
            break;
        }
        case MD_SPAN_DEL:
            f.flags |= Strike;
            break;
        case MD_SPAN_IMG:
            f.tone = Muted;
            break;
        default:
            break;
        }
        faces.push_back(f);
        return 0;
    }

    int unspan(MD_SPANTYPE type) {
        if (faces.size() < 2)
            return 1;
        auto href = faces.back().href;
        faces.pop_back();
        if (type == MD_SPAN_A && href) {
            faces.push_back({Muted, 0, href});
            add(" (" + *href + ")");
            faces.pop_back();
        }
        return 0;
    }

    int text(MD_TEXTTYPE type, const char* data, size_t size) {
        string_view s(data, size);
        if (is_code) {
            if (block.source.empty()) {
                auto pos = reinterpret_cast<uintptr_t>(data) - reinterpret_cast<uintptr_t>(input.data());
                if (pos < input.size())
                    first_code = pos;
            }
            block.source += s;
        } else if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR)
            add("\n");
        else if (type == MD_TEXT_ENTITY) {
            if (s == "&amp;")
                add("&");
            else if (s == "&lt;")
                add("<");
            else if (s == "&gt;")
                add(">");
            else if (s == "&quot;")
                add("\"");
            else if (s == "&apos;")
                add("'");
            else
                add(visible(s));
        } else
            add(visible(s));
        return 0;
    }
};
} // namespace

vector<Block> markdown(string_view input, string_view shell, CommandPolicy policy) {
    Reader r;
    r.input = input;
    r.shell = shell;
    r.policy = policy;
    MD_PARSER parser{};
    parser.flags = MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_NOHTML | MD_FLAG_TASKLISTS;
    parser.enter_block = [](MD_BLOCKTYPE t, void* d, void* ctx) {
        return static_cast<Reader*>(ctx)->enter(t, d);
    };
    parser.leave_block = [](MD_BLOCKTYPE t, void*, void* ctx) { return static_cast<Reader*>(ctx)->leave(t); };
    parser.enter_span = [](MD_SPANTYPE t, void* d, void* ctx) {
        return static_cast<Reader*>(ctx)->span(t, d);
    };
    parser.leave_span = [](MD_SPANTYPE t, void*, void* ctx) { return static_cast<Reader*>(ctx)->unspan(t); };
    parser.text = [](MD_TEXTTYPE t, const char* p, MD_SIZE n, void* ctx) {
        return static_cast<Reader*>(ctx)->text(t, p, n);
    };
    if (md_parse(input.data(), input.size(), &parser, &r) != 0) {
        Block fallback;
        fallback.text.add(visible(input));
        return {fallback};
    }
    return r.blocks;
}

vector<Line> table_lines(const vector<vector<Line>>& rows, int cols) {
    vector<Line> lines;
    if (rows.empty() || rows[0].empty())
        return lines;
    const int count = int(rows[0].size());
    if (cols < count * 6) {
        for (const auto& row : rows) {
            Line line;
            for (size_t i = 0; i < row.size(); ++i) {
                if (i)
                    line.add(" · ", Muted);
                line.append(row[i]);
            }
            for (auto& item : wrap(line, cols))
                lines.push_back(std::move(item));
        }
        return lines;
    }
    vector<int> sizes(count, 3);
    for (const auto& row : rows)
        for (int i = 0; i < count && i < int(row.size()); i++)
            sizes[i] = std::max(sizes[i], row[i].columns());
    int room = cols - (count - 1) * 3;
    int max_each = room / count;
    int spare = 0, large = 0;
    for (int n : sizes)
        if (n < max_each)
            spare += max_each - n;
        else
            ++large;
    for (auto& n : sizes)
        n = std::min(n, max_each + spare / std::max(1, large));
    for (size_t index = 0; index < rows.size(); index++) {
        const auto& row = rows[index];
        vector<vector<Line>> cells;
        size_t height = 1;
        for (int i = 0; i < count; ++i) {
            cells.push_back(wrap(i < int(row.size()) ? row[i] : Line{}, sizes[i]));
            height = std::max(height, cells.back().size());
        }
        for (size_t y = 0; y < height; y++) {
            Line line;
            for (int i = 0; i < count; ++i) {
                if (i)
                    line.add(" │ ", Rule);
                int pad = sizes[i];
                if (y < cells[i].size()) {
                    line.append(cells[i][y]);
                    pad -= cells[i][y].columns();
                }
                if (pad > 0)
                    line.add(string(pad, ' '));
            }
            lines.push_back(std::move(line));
        }
        if (index == 0) {
            Line line;
            for (int i = 0; i < count; ++i) {
                if (i)
                    line.add("─┼─", Rule);
                for (int j = 0; j < sizes[i]; j++)
                    line.add("─", Rule);
            }
            lines.push_back(std::move(line));
        }
    }
    return lines;
}
} // namespace vtepilot
