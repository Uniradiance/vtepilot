#include "terminal.hpp"
#include "terminal_modes.hpp"
#include <array>
#include <cstdio>
#include <map>
#include <sys/ioctl.h>

namespace vtepilot {
static Key escape_key(string_view seq) {
    static const std::map<string_view, string> names{{"[A", "up"},
                                                     {"[B", "down"},
                                                     {"[C", "right"},
                                                     {"[D", "left"},
                                                     {"OA", "up"},
                                                     {"OB", "down"},
                                                     {"OC", "right"},
                                                     {"OD", "left"},
                                                     {"[H", "home"},
                                                     {"[F", "end"},
                                                     {"OH", "home"},
                                                     {"OF", "end"},
                                                     {"[1~", "home"},
                                                     {"[4~", "end"},
                                                     {"[7~", "home"},
                                                     {"[8~", "end"},
                                                     {"[5~", "pgup"},
                                                     {"[6~", "pgdown"},
                                                     {"[3~", "delete"},
                                                     {"[Z", "backtab"},
                                                     {"[1;2A", "pgup"},
                                                     {"[1;2B", "pgdown"},
                                                     {"OP", "f1"},
                                                     {"OQ", "f2"},
                                                     {"OR", "f3"},
                                                     {"OS", "f4"},
                                                     {"[[A", "f1"},
                                                     {"[[B", "f2"},
                                                     {"[[C", "f3"},
                                                     {"[[D", "f4"},
                                                     {"[[E", "f5"},
                                                     {"[11~", "f1"},
                                                     {"[12~", "f2"},
                                                     {"[13~", "f3"},
                                                     {"[14~", "f4"},
                                                     {"[15~", "f5"},
                                                     {"[17~", "f6"},
                                                     {"[18~", "f7"},
                                                     {"[19~", "dock"},
                                                     {"[20~", "models"},
                                                     {"[44;5u", "f7"},
                                                     {"[109;5u", "f7"},
                                                     {"[96;5u", "toggle"},
                                                     {"[13;5u", "enter"},
                                                     {"[13;2u", "newline"},
                                                     {"[27;5;13~", "enter"},
                                                     {"[27;2;13~", "newline"},
                                                     {"\r", "newline"},
                                                     {"[200~", "paste"}};
    if (auto it = names.find(seq); it != names.end())
        return Key(it->second);
    if (seq.starts_with("[<") && seq.ends_with('M') && seq.size() < 30) {
        int b = 0, x = 0, y = 0;
        if (sscanf(string(seq).c_str(), "[<%3d;%6d;%6dM", &b, &x, &y) == 3) {
            if (b == 0)
                return Key("click", {}, x - 1, y - 1);
            if (b == 64 || b == 65)
                return Key(b == 64 ? "wheelup" : "wheeldown", {}, x - 1, y - 1);
        }
    }
    return Key(seq.starts_with("[<") ? "ignore" : "raw");
}

vector<Key> Decoder::feed(string_view bytes) {
    vector<Key> keys;
    input += bytes;
    size_t i = 0;
    while (i < input.size()) {
        if (pasting) {
            auto stop = input.find("\x1b[201~", i);
            size_t end =
                stop == string::npos ? std::max(i, input.size() - std::min<size_t>(5, input.size())) : stop;
            if (paste.size() < max_prompt)
                paste.append(input, i, std::min(end - i, max_prompt - paste.size()));
            i = end;
            if (stop == string::npos)
                break;
            pasting = false;
            i += 6;
            string decoded;
            for (size_t j = 0; j < paste.size(); j++) {
                if (paste[j] == '\r') {
                    if (j + 1 < paste.size() && paste[j + 1] == '\n')
                        continue;
                    decoded += '\n';
                } else
                    decoded += paste[j];
            }
            keys.emplace_back("text", visible(decoded));
            keys.back().pasted = true;
            paste.clear();
            continue;
        }
        unsigned char c = input[i];
        if (c == 27) {
            if (i + 1 < input.size() && input[i + 1] == 27) {
                keys.emplace_back("esc");
                keys.back().raw = "\x1b";
                i++;
                esc = 0;
                continue;
            }
            if (!esc)
                esc = now();
            size_t end = i + 1;
            if (end < input.size()) {
                bool multi = input[end] == '[' || input[end] == 'O';
                end++;
                if (multi) {
                    // Linux virtual consoles send ESC [ [ A through ESC [ [ E for F1-F5.
                    if (end < input.size() && input[end - 1] == '[' && input[end] == '[')
                        ++end;
                    while (end < input.size() && (input[end] < '@' || input[end] > '~') && end - i < 80)
                        ++end;
                    if (end == input.size() && end - i < 80)
                        end = i + 1;
                    else if (end < input.size())
                        ++end;
                }
            }
            if (end == i + 1) {
                if (now() - esc < 65)
                    break;
                keys.emplace_back("esc");
                keys.back().raw = "\x1b";
            } else {
                auto k = escape_key(string_view(input).substr(i + 1, end - i - 1));
                if (k.name == "paste")
                    pasting = true;
                else if (k.name != "ignore") {
                    k.raw = input.substr(i, end - i);
                    keys.push_back(std::move(k));
                }
            }
            i = end;
            esc = 0;
        } else if (c == 127 || c < 32) {
            static const std::map<int, string> ctrls{
                {0, "toggle"},    {1, "home"},    {2, "sessions"},  {3, "cancel"},     {11, "search-chats"},
                {14, "new-chat"}, {15, "attach"}, {16, "actions"},  {25, "messages"},  {4, "delete"},
                {5, "end"},       {6, "find"},    {8, "backspace"}, {9, "tab"},        {10, "newline"},
                {12, "bottom"},   {13, "enter"},  {17, "quit"},     {18, "review"},    {19, "save"},
                {20, "terminal"}, {21, "clear"},  {23, "word"},     {127, "backspace"}};
            const auto it = ctrls.find(c);
            keys.emplace_back(it == ctrls.end() ? "raw" : it->second);
            keys.back().raw = char(c);
            ++i;
        } else {
            size_t n = c < 0xc0 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            if (i + n > input.size())
                break;
            auto r = rune(input, i);
            if (!hidden(r.value)) {
                if (!keys.empty() && keys.back().name == "text" && !keys.back().pasted)
                    keys.back().text.append(input, i, r.len);
                else
                    keys.emplace_back("text", input.substr(i, r.len));
            }
            i += r.len;
        }
    }
    input.erase(0, i);
    return keys;
}

bool Editor::edit(const Key& k) {
    const string& a = k.name;
    if (a == "text" || a == "newline") {
        auto s =
            prefix_bytes(a == "newline" ? "\n" : k.text, max_prompt - std::min(max_prompt, value.size()));
        value.insert(cursor, s);
        cursor += s.size();
    } else if (a == "left")
        cursor = prev_byte(value, cursor);
    else if (a == "right")
        cursor += rune(value, cursor).len;
    else if (a == "home")
        cursor = 0;
    else if (a == "end")
        cursor = value.size();
    else if (a == "backspace" || a == "word") {
        size_t p = prev_byte(value, cursor);
        if (a == "word") {
            while (p && value[p] == ' ')
                p = prev_byte(value, p);
            while (p && value[p - 1] != ' ' && value[p - 1] != '\n')
                p = prev_byte(value, p);
        }
        value.erase(p, cursor - p);
        cursor = p;
    } else if (a == "delete")
        value.erase(cursor, rune(value, cursor).len);
    else if (a == "clear" || a == "cancel")
        clear();
    else
        return false;
    return true;
}

vector<Line> Editor::lines(int cols, int limit, int& x, int& y) const {
    cols = std::max(2, cols);
    vector<Line> all(1);
    int col = 0;
    for (size_t i = 0; i <= value.size();) {
        auto r = rune(value, i);
        if ((col >= cols || col + r.columns > cols) && r.value != '\n') {
            all.emplace_back();
            col = 0;
        }
        if (i == cursor) {
            x = col;
            y = int(all.size()) - 1;
        }
        if (!r.len)
            break;
        if (r.value == '\n') {
            all.emplace_back();
            col = 0;
        } else {
            all.back().add(string_view(value).substr(i, r.len), Bright);
            col += r.columns;
        }
        i += r.len;
    }
    int start = std::max(0, y - limit + 1);
    y -= start;
    return {all.begin() + start, all.begin() + std::min(int(all.size()), start + limit)};
}

string repeat(string_view s, int n) {
    string result;
    for (int i = 0; i < n; ++i)
        result += s;
    return result;
}

Line aligned(const Line& left, const Line& right, int room) {
    Line out = left;
    int pad = room - left.columns() - right.columns();
    if (pad >= 1)
        out.add(string(pad, ' ')).append(right);
    return out;
}

static string color(int rgb, bool bg) {
    return string(bg ? "48" : "38") + ";2;" + std::to_string((rgb >> 16) & 255) + ";" +
           std::to_string((rgb >> 8) & 255) + ";" + std::to_string(rgb & 255);
}

string Screen::paint(const Row& row, int room) const {
    static const int ink[] = {0xd7e1eb, 0x9bafc1, 0x60dfcf, 0xbdb2ff, 0x8cdda8, 0xf3c87b,
                              0xff918b, 0x8bc1ff, 0xf3f6ff, 0x35475a, 0x71889e, 0xf49ac0};
    static const int surfaces[] = {0x111924, 0x182332, 0x192637, 0x193a40, 0x222c45, 0x1a293a, 0x392d28};
    const int base = surfaces[row.bg];
    static const int ansi[] = {39, 39, 36, 35, 32, 33, 31, 34, 39, 39, 39, 35};
    string out = rgb ? "\x1b[0;" + color(base, true) + "m" : "\x1b[0m";
    out += "\x1b[K";
    for (const auto& [text, face] : row.line.spans) {
        if (room <= 0)
            break;
        auto s = crop(visible(text, false), room);
        room -= width(s);
        out += "\x1b[0";
        if (rgb)
            out +=
                ";" + color(ink[face.tone], false) + ";" + color(face.flags & Code ? 0x293343 : base, true);
        else if (colors)
            out += ";" + std::to_string(ansi[face.tone]);
        if ((!rgb && row.bg == Selected) || (face.flags & Reverse))
            out += ";7";
        if (face.flags & Bold)
            out += ";1";
        if (extended && (face.flags & Italic))
            out += ";3";
        if (face.flags & Underline)
            out += ";4";
        if (extended && (face.flags & Strike))
            out += ";9";
        out += "m" + s;
    }
    return out;
}

Screen::Screen() {
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &saved) < 0)
        throw std::runtime_error("需要交互式 TTY。单次提问请用 --ask '问题'，检查后端请用 --check");
    const auto term = env("TERM");
    if (term == "dumb")
        throw std::runtime_error("当前终端不支持光标定位，请用 --ask '问题' 或 --check");
    extended = !term.empty() && !term.starts_with("linux") && !term.starts_with("vt") && term != "ansi";
    colors = env("NO_COLOR").empty();
    const auto mode = env("COLORTERM");
    rgb = colors && extended && (mode == "truecolor" || mode == "24bit" || term.ends_with("-direct"));
    auto raw = saved;
    cfmakeraw(&raw);
    if (tcsetattr(0, TCSANOW, &raw) < 0)
        sys_error("tcsetattr");
    if (extended)
        write_all(1, "\x1b[?1049h\x1b[?1000h\x1b[?1006h\x1b[?2004h");
    write_all(1, "\x1b[?7l\x1b[H\x1b[2J");
    resize();
}

Screen::~Screen() {
    write_all(1, "\x1b[0m\x1b[?25h\x1b[?7h");
    if (extended)
        write_all(1, "\x1b[?1000l\x1b[?1006l\x1b[?2004l\x1b[?1049l");
    else
        write_all(1, "\x1b[H\x1b[2J");
    tcsetattr(0, TCSANOW, &saved);
}

// OSC 52 writes only, on an explicit action on one stored chat message.
string Screen::copy_text(string_view value) const {
    if (!extended)
        return "基础终端不支持剪贴板请求，可用 Ctrl+Y 引用";
    if (value.empty() || value.size() > max_clipboard_bytes)
        return "内容为空或过长，请用 Ctrl+S 导出会话";
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    string out = "\x1b]52;c;";
    for (size_t i = 0; i < value.size(); i += 3) {
        unsigned bits = static_cast<unsigned char>(value[i]) << 16;
        if (i + 1 < value.size())
            bits |= static_cast<unsigned char>(value[i + 1]) << 8;
        if (i + 2 < value.size())
            bits |= static_cast<unsigned char>(value[i + 2]);
        out += alphabet[bits >> 18];
        out += alphabet[(bits >> 12) & 63];
        out += i + 1 < value.size() ? alphabet[(bits >> 6) & 63] : '=';
        out += i + 2 < value.size() ? alphabet[bits & 63] : '=';
    }
    out += '\a';
    return write_all(1, out) ? "已请求终端复制 · 需允许 OSC 52" : "发送复制请求失败";
}

void Screen::resize() {
    resized = 0;
    winsize w{};
    if (ioctl(0, TIOCGWINSZ, &w) == 0 && w.ws_col && w.ws_row) {
        cols = std::min<int>(w.ws_col, 800);
        rows = std::min<int>(w.ws_row, 350);
    }
    last.clear();
}

void Screen::draw(const vector<Row>& frame, int x, int y, int split, const vector<Row>& right) {
    last.resize(rows);
    string delta;
    for (int r = 0; r < rows; ++r) {
        const Row empty;
        string line = paint(r < int(frame.size()) ? frame[r] : empty, split ? split : cols);
        if (split && r < int(right.size()))
            line += "\x1b[" + std::to_string(r + 1) + ";" + std::to_string(split + 1) + "H" +
                    paint(right[r], cols - split);
        if (last[r] == line)
            continue;
        last[r] = line;
        delta += "\x1b[" + std::to_string(r + 1) + ";1H" + line;
    }
    if (delta.empty() && cursor == std::pair{x, y})
        return;
    cursor = {x, y};
    string out = "\x1b[?25l" + delta + "\x1b[0m";
    if (x >= 0 && x < cols && y >= 0 && y < rows)
        out += "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H\x1b[?25h";
    if (!write_all(1, out))
        stopping = 1;
}
} // namespace vtepilot
