/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
/** @file
 * Curses-based viewer for a nodel LIST of LISTs.
 *
 * Screen layout (top to bottom):
 *   - column index header
 *   - table body (row index gutter on the left)
 *   - separator
 *   - detail area showing the full content of the cell under the cursor
 *   - status line
 *
 * Visible rows and columns are found by hit-testing the current layout
 * against the terminal size, rather than by assuming fixed column widths.
 */
#pragma once

#ifndef _XOPEN_SOURCE_EXTENDED
#define _XOPEN_SOURCE_EXTENDED 1
#endif
// keep curses from defining function-like macros such as clear() and refresh(),
// which collide with nodel::Object methods
#ifndef NCURSES_NOMACROS
#define NCURSES_NOMACROS 1
#endif

#include <nodel/core/Object.hxx>

#include <curses.h>

#include <algorithm>
#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace nodel::tview {

/////////////////////////////////////////////////////////////////////////////
/// Text helpers (UTF-8 -> wide characters, display width, truncation)
/////////////////////////////////////////////////////////////////////////////
namespace text {

/// Decode UTF-8 using the current locale; invalid bytes become '?'.
/// If @p single_line is true, control characters (including newlines) become spaces.
inline std::wstring widen(const std::string& s, bool single_line) {
    std::wstring out;
    out.reserve(s.size());
    std::mbstate_t state{};
    const char* p = s.data();
    size_t left = s.size();
    while (left > 0) {
        wchar_t wc;
        size_t n = std::mbrtowc(&wc, p, left, &state);
        if (n == (size_t)-1 || n == (size_t)-2) {
            wc = L'?';
            n = 1;
            state = std::mbstate_t{};
        } else if (n == 0) {
            wc = L' ';
            n = 1;
        }
        if (wc == L'\n' && !single_line) {
            out.push_back(wc);
        } else if (wc == L'\t') {
            out.append(single_line? 1: 4, L' ');
        } else if (wc < 0x20 || wc == 0x7f) {
            out.push_back(single_line? L' ': L'?');
        } else {
            out.push_back(wc);
        }
        p += n;
        left -= n;
    }
    return out;
}

inline int char_width(wchar_t wc) {
    int w = ::wcwidth(wc);
    return w < 0? 1: w;
}

inline int width(const std::wstring& s) {
    int w = 0;
    for (auto wc : s) w += char_width(wc);
    return w;
}

/// Fit @p s into exactly @p cols display columns, padding with spaces, and
/// marking truncation with an ellipsis. Text is right-aligned if requested.
inline std::wstring fit(const std::wstring& s, int cols, bool right_align=false) {
    if (cols <= 0) return {};
    int w = width(s);
    if (w <= cols) {
        std::wstring pad(cols - w, L' ');
        return right_align? pad + s: s + pad;
    }
    std::wstring out;
    int used = 0;
    for (auto wc : s) {
        int cw = char_width(wc);
        if (used + cw > cols - 1) break;
        out.push_back(wc);
        used += cw;
    }
    out.push_back(L'…');  // ellipsis
    used += 1;
    if (used < cols) out.append(cols - used, L' ');
    return out;
}

/// Hard-wrap @p s (which may contain newlines) into lines of at most @p cols columns.
inline std::vector<std::wstring> wrap(const std::wstring& s, int cols) {
    std::vector<std::wstring> lines(1);
    int used = 0;
    for (auto wc : s) {
        if (wc == L'\n') {
            lines.emplace_back();
            used = 0;
            continue;
        }
        int cw = char_width(wc);
        if (used + cw > cols) {
            lines.emplace_back();
            used = 0;
        }
        lines.back().push_back(wc);
        used += cw;
    }
    return lines;
}

} // namespace text

/////////////////////////////////////////////////////////////////////////////
/// Guess whether the first row of a list of lists is a header row.
/// - The first row must be a LIST of strings (not all empty, no duplicates),
///   followed by at least one more row.
/// - Each column then votes, as in Python's csv.Sniffer.has_header, using up
///   to @p sample data rows:
///   - if the data cells are all numeric (numbers, or strings that parse as
///     numbers), a non-numeric first-row cell votes for a header, and a
///     numeric one votes against;
///   - otherwise, if the data cells all have the same length, a first-row
///     cell of a different length votes for a header, and one of the same
///     length votes against.
/// - The first row is a header if the votes for outnumber the votes against.
/////////////////////////////////////////////////////////////////////////////
inline bool detect_header(const Object& table, size_t sample=100) {
    if (table.type() != Object::LIST || table.size() < 2) return false;
    auto header = table.get(0);
    if (header.type() != Object::LIST || header.size() == 0) return false;

    std::vector<std::string> labels;
    bool any_label = false;
    for (size_t c = 0; c < header.size(); ++c) {
        auto cell = header.get((Int)c);
        if (cell.type() != Object::STR) return false;
        auto label = cell.to_str();
        if (!label.empty()) {
            if (std::find(labels.begin(), labels.end(), label) != labels.end()) return false;
            any_label = true;
        }
        labels.push_back(std::move(label));
    }
    if (!any_label) return false;

    auto is_number = [] (const std::string& s) {
        auto b = s.find_first_not_of(" \t");
        if (b == std::string::npos) return false;
        auto e = s.find_last_not_of(" \t") + 1;
        std::string t = s.substr(b, e - b);
        char* end = nullptr;
        errno = 0;
        std::strtod(t.c_str(), &end);
        return end == t.c_str() + t.size() && errno == 0;
    };

    size_t n_rows = std::min(table.size(), sample + 1);
    int votes = 0;
    for (size_t c = 0; c < labels.size(); ++c) {
        bool all_numeric = true;
        bool same_length = true;
        size_t length = 0;
        size_t n_cells = 0;
        for (size_t r = 1; r < n_rows; ++r) {
            auto row = table.get((Int)r);
            if (row.type() != Object::LIST || c >= row.size()) continue;
            auto cell = row.get((Int)c);
            if (cell.is_nil()) continue;
            auto t = cell.type();
            bool numeric = t == Object::INT || t == Object::UINT || t == Object::FLOAT ||
                           (t == Object::STR && is_number(cell.to_str()));
            all_numeric = all_numeric && numeric;
            size_t len = text::widen(cell.to_str(), true).size();
            if (n_cells == 0) length = len;
            else if (len != length) same_length = false;
            ++n_cells;
        }
        if (n_cells == 0 || labels[c].empty()) continue;
        if (all_numeric) {
            votes += is_number(labels[c])? -1: 1;
        } else if (same_length) {
            votes += text::widen(labels[c], true).size() == length? -1: 1;
        }
    }
    return votes > 0;
}

/////////////////////////////////////////////////////////////////////////////
/// Interactive viewer for a nodel LIST whose elements are LISTs (rows).
/// - Rows may have different lengths; missing cells are shown blank.
/// - A row that is not a LIST is shown as a single cell in column 0.
/// - If the first row looks like a header (see detect_header), its cells label
///   the columns instead of column numbers. The 'h' key toggles this.
/// - Row numbers are indices into the table, so with a header the first data
///   row is row 1.
/////////////////////////////////////////////////////////////////////////////
class TableViewer
{
  public:
    explicit TableViewer(const Object& table) : m_table{table} {
        m_n_rows = m_table.size();
        for (size_t r = 0; r < m_n_rows; ++r) {
            auto row = m_table.get((Int)r);
            m_n_cols = std::max(m_n_cols, row.type() == Object::LIST? row.size(): (size_t)1);
        }
        set_header(detect_header(m_table));
    }

    /// Run the viewer on the terminal that curses has already been initialized on.
    /// Returns when the user presses 'q', or when input is interrupted by a signal
    /// (such as SIGINT in a host that handles it, like the Python interpreter).
    void run() {
        init_screen();
        for (;;) {
            draw();
            int ch = getch();
            if (ch == 'q' || ch == 'Q' || ch == ERR) break;
            handle_key(ch);
        }
    }

  private:
    struct ColSpan {
        size_t col;   // column index
        int    x;     // screen x of the first character
        int    w;     // drawn width (may be less than the natural width if clipped)
        bool   full;  // true if the whole column fits on screen
    };

    static constexpr int col_gap = 2;

    // key codes for Ctrl+Home/End, which curses has no constants for (see init_screen)
    static constexpr int key_ctrl_home = KEY_MAX + 1;
    static constexpr int key_ctrl_end  = KEY_MAX + 2;

    // --- data access ---------------------------------------------------

    Object cell(size_t r, size_t c) const {
        auto row = m_table.get((Int)r);
        if (row.type() != Object::LIST) return c == 0? row: Object{nil};
        if (c >= row.size()) return Object{};  // empty reference: missing cell
        return row.get((Int)c);
    }

    static std::string cell_str(const Object& obj) {
        if (obj.is_empty() || obj.is_nil()) return {};
        return obj.to_str();
    }

    static bool is_numeric(const Object& obj) {
        auto t = obj.type();
        return t == Object::INT || t == Object::UINT || t == Object::FLOAT;
    }

    /// First row index of the data (1 when the first row is a header).
    size_t first_row() const { return m_has_header? 1: 0; }

    void set_header(bool has_header) {
        bool was_header = m_has_header;
        m_has_header = has_header && m_n_rows > 0;
        m_width_cache.clear();  // column labels changed
        if (m_cur_row < first_row()) m_cur_row = first_row();
        if (m_top_row < first_row()) m_top_row = first_row();
        // when the header row becomes data, show it if the view was at the top
        if (was_header && !m_has_header && m_top_row == 1) m_top_row = 0;
    }

    /// Label for column @p c: the header cell, or the column number.
    std::string col_label(size_t c) const {
        if (m_has_header) {
            auto header = m_table.get(0);
            if (c < header.size()) return cell_str(header.get((Int)c));
        }
        return std::to_string(c);
    }

    // --- geometry ------------------------------------------------------

    /// Maximum width of a column view: a third of the terminal width, minus the column gap.
    int max_col_width() const { return std::max(1, COLS / 3 - col_gap); }

    /// Natural (uncapped) display width of column @p c over all rows; cached.
    int natural_width(size_t c) {
        auto it = m_width_cache.find(c);
        if (it != m_width_cache.end()) return it->second;
        int w = text::width(text::widen(col_label(c), true));
        for (size_t r = first_row(); r < m_n_rows; ++r) {
            w = std::max(w, text::width(text::widen(cell_str(cell(r, c)), true)));
        }
        m_width_cache[c] = w;
        return w;
    }

    int col_width(size_t c) { return std::clamp(natural_width(c), 1, max_col_width()); }

    int gutter_width() const {
        return (int)std::to_string(m_n_rows == 0? 0: m_n_rows - 1).size() + 1;
    }

    int header_y() const { return 0; }
    int body_y() const { return 1; }
    int detail_height() const { return LINES >= 16? 3: 1; }
    int status_y() const { return LINES - 1; }
    int detail_y() const { return status_y() - detail_height(); }
    int separator_y() const { return detail_y() - 1; }
    int body_height() const { return std::max(1, separator_y() - body_y()); }

    /// Hit-test the columns starting at m_left_col against the terminal width.
    std::vector<ColSpan> visible_columns() {
        std::vector<ColSpan> spans;
        int x = gutter_width() + 1;
        for (size_t c = m_left_col; c < m_n_cols && x < COLS; ++c) {
            int w = col_width(c);
            int avail = COLS - x;
            spans.push_back({c, x, std::min(w, avail), w <= avail});
            x += w + col_gap;
        }
        return spans;
    }

    /// Hit-test: number of rows from m_top_row that fit in the body.
    size_t visible_row_count() const {
        if (m_n_rows <= m_top_row) return 0;
        return std::min((size_t)body_height(), m_n_rows - m_top_row);
    }

    bool col_fully_visible(size_t c) {
        for (auto& span : visible_columns())
            if (span.col == c) return span.full;
        return false;
    }

    /// Adjust m_top_row and m_left_col so the cursor cell is on screen.
    void scroll_to_cursor() {
        auto h = (size_t)body_height();
        if (m_top_row < first_row()) m_top_row = first_row();
        if (m_cur_row < m_top_row) m_top_row = m_cur_row;
        else if (m_cur_row >= m_top_row + h) m_top_row = m_cur_row - h + 1;

        if (m_cur_col < m_left_col) m_left_col = m_cur_col;
        while (m_left_col < m_cur_col && !col_fully_visible(m_cur_col)) ++m_left_col;
    }

    // --- input ---------------------------------------------------------

    void handle_key(int ch) {
        size_t page = std::max(1, body_height() - 1);
        size_t first = first_row();
        size_t last_row = m_n_rows > first? m_n_rows - 1: first;
        size_t last_col = m_n_cols > 0? m_n_cols - 1: 0;

        m_unknown_key.clear();
        switch (ch) {
            case KEY_UP:    if (m_cur_row > first) --m_cur_row; break;
            case KEY_DOWN:  if (m_cur_row < last_row) ++m_cur_row; break;
            case KEY_LEFT:  if (m_cur_col > 0) --m_cur_col; break;
            case KEY_RIGHT: if (m_cur_col < last_col) ++m_cur_col; break;
            case KEY_SR:    [[fallthrough]];  // Shift+Up
            case KEY_PPAGE: m_cur_row = m_cur_row > first + page? m_cur_row - page: first; break;
            case KEY_SF:    [[fallthrough]];  // Shift+Down
            case KEY_NPAGE: m_cur_row = std::min(last_row, m_cur_row + page); break;
            case KEY_SLEFT: [[fallthrough]];  // Shift+Left
            case '^':       m_cur_col = 0; break;
            case KEY_SRIGHT: [[fallthrough]];  // Shift+Right
            case '$':       m_cur_col = last_col; break;
            case KEY_HOME:  [[fallthrough]];
            case KEY_BEG:   [[fallthrough]];
            case key_ctrl_home: [[fallthrough]];
            case 0x01:      [[fallthrough]];  // Ctrl-A
            case 'g':       m_cur_row = first; break;
            case KEY_END:   [[fallthrough]];
            case key_ctrl_end: [[fallthrough]];
            case 0x05:      [[fallthrough]];  // Ctrl-E
            case 'G':       m_cur_row = last_row; break;
            case 'h':       set_header(!m_has_header); break;
            case KEY_RESIZE: break;  // geometry is recomputed on every draw
            default: m_unknown_key = describe_key(ch); return;
        }
        scroll_to_cursor();
    }

    /// Printable description of an unrecognized key, shown in the status line so
    /// that key bindings can be diagnosed. For ESC, the rest of the escape
    /// sequence is read and shown too, e.g. "^[[1;2H".
    static std::string describe_key(int ch) {
        if (ch != 27) {
            auto name = keyname(ch);
            return name? name: std::to_string(ch);
        }
        std::string seq = "^[";
        nodelay(stdscr, TRUE);
        for (int next; (next = getch()) != ERR; ) {
            if (next == 27) seq += "^[";
            else if (next >= 0x20 && next < 0x7f) seq += (char)next;
            else { auto name = keyname(next); seq += name? name: "?"; }
        }
        nodelay(stdscr, FALSE);
        return seq;
    }

    // --- drawing -------------------------------------------------------

    void init_screen() {
        cbreak();
        noecho();
        keypad(stdscr, TRUE);
        // Terminals disagree on Home/End, and curses only knows the sequence in the
        // terminfo entry, so register the common variants as well.
        for (auto seq : {"\033[H", "\033OH", "\033[1~", "\033[7~"}) define_key(seq, KEY_HOME);
        for (auto seq : {"\033[F", "\033OF", "\033[4~", "\033[8~"}) define_key(seq, KEY_END);
        for (auto seq : {"\033[1;5H", "\033[7^"}) define_key(seq, key_ctrl_home);
        for (auto seq : {"\033[1;5F", "\033[8^"}) define_key(seq, key_ctrl_end);
        // Shift+arrows: xterm-style and rxvt-style
        for (auto seq : {"\033[1;2A", "\033[a"}) define_key(seq, KEY_SR);
        for (auto seq : {"\033[1;2B", "\033[b"}) define_key(seq, KEY_SF);
        for (auto seq : {"\033[1;2C", "\033[c"}) define_key(seq, KEY_SRIGHT);
        for (auto seq : {"\033[1;2D", "\033[d"}) define_key(seq, KEY_SLEFT);
        curs_set(0);
        if (has_colors()) {
            start_color();
            use_default_colors();
            init_pair(1, COLOR_CYAN, -1);    // separator
            init_pair(2, COLOR_YELLOW, -1);  // cursor row/col labels (shown reversed)
        }
    }

    void put(int y, int x, const std::wstring& s) { mvaddwstr(y, x, s.c_str()); }

    void draw() {
        erase();
        scroll_to_cursor();  // keeps the cursor visible after a resize

        auto spans = visible_columns();
        size_t n_rows = visible_row_count();
        int gutter = gutter_width();
        // row numbers, column numbers and status are shown in reverse video
        auto meta_attr = A_REVERSE;
        auto label_attr = A_REVERSE | A_BOLD | (has_colors()? COLOR_PAIR(2): A_NORMAL);
        auto separator_attr = has_colors()? COLOR_PAIR(1): A_DIM;

        // column numbers: a full-width bar
        attrset(meta_attr);
        put(header_y(), 0, std::wstring(COLS, L' '));
        for (auto& span : spans) {
            attrset(span.col == m_cur_col? label_attr: meta_attr);
            put(header_y(), span.x, text::fit(text::widen(col_label(span.col), true), span.w));
        }

        // body
        for (size_t i = 0; i < n_rows; ++i) {
            size_t r = m_top_row + i;
            int y = body_y() + (int)i;
            attrset(r == m_cur_row? label_attr: meta_attr);
            put(y, 0, text::fit(text::widen(std::to_string(r), true), gutter - 1, true) + L" ");
            for (auto& span : spans) {
                auto obj = cell(r, span.col);
                auto s = text::fit(text::widen(cell_str(obj), true), span.w, is_numeric(obj));
                attrset(r == m_cur_row && span.col == m_cur_col? A_REVERSE: A_NORMAL);
                put(y, span.x, s);
            }
        }
        attrset(A_NORMAL);

        bool no_data = m_n_rows <= first_row() || m_n_cols == 0;
        if (no_data) {
            put(body_y(), gutter + 1, L"(empty table)");
        }

        // separator
        attrset(separator_attr);
        put(separator_y(), 0, std::wstring(COLS, L'\u2500'));

        // detail: full content of the cursor cell, wrapped
        attrset(A_NORMAL);
        if (!no_data) {
            auto obj = cell(m_cur_row, m_cur_col);
            auto lines = text::wrap(text::widen(cell_str(obj), false), COLS);
            int h = detail_height();
            for (int i = 0; i < h && i < (int)lines.size(); ++i) {
                bool more = i == h - 1 && (int)lines.size() > h;
                put(detail_y() + i, 0, more? text::fit(lines[i] + L"……", COLS): lines[i]);
            }
        }

        // status
        attrset(A_REVERSE);
        std::string type;
        if (!no_data) {
            auto obj = cell(m_cur_row, m_cur_col);
            type = obj.is_empty()? "missing": std::string{obj.type_name()};
        }
        std::string status = " Row " + std::to_string(m_cur_row) + " of " + std::to_string(m_n_rows)
                           + "  Col " + std::to_string(m_cur_col) + " of " + std::to_string(m_n_cols)
                           + (type.empty()? "": "  [" + type + "]");
        std::string keys = m_unknown_key.empty()
            ? "Home/End rows  Shift+arrows page/cols  h header  q quit "
            : "unknown key: " + m_unknown_key + " ";
        int pad = COLS - (int)status.size() - (int)keys.size();
        std::string line = pad > 0? status + std::string(pad, ' ') + keys: status;
        put(status_y(), 0, text::fit(text::widen(line, true), COLS));
        attrset(A_NORMAL);

        refresh();
    }

    Object m_table;
    size_t m_n_rows = 0;
    size_t m_n_cols = 0;
    size_t m_top_row = 0;
    size_t m_left_col = 0;
    size_t m_cur_row = 0;
    size_t m_cur_col = 0;
    bool m_has_header = false;
    std::string m_unknown_key;  // last unrecognized key, shown in the status line
    std::unordered_map<size_t, int> m_width_cache;
};

/////////////////////////////////////////////////////////////////////////////
/// Open the viewer on the controlling terminal (/dev/tty) and block until
/// the user quits. Standard input and output may be redirected.
/// @param table A LIST whose elements are rows (normally LISTs).
/// @throws std::invalid_argument if @p table is not a LIST.
/// @throws std::runtime_error if the terminal cannot be initialized.
/////////////////////////////////////////////////////////////////////////////
inline void view(const Object& table) {
    if (table.type() != Object::LIST) {
        throw std::invalid_argument(std::string{"Expected a list of lists, but found: "} +
                                    std::string{table.type_name()});
    }

    std::setlocale(LC_CTYPE, "");

    FILE* tty = std::fopen("/dev/tty", "r+");
    if (tty == nullptr) throw std::runtime_error("Unable to open /dev/tty");

    SCREEN* screen = newterm(nullptr, tty, tty);
    if (screen == nullptr) {
        std::fclose(tty);
        throw std::runtime_error("Unable to initialize the terminal (check $TERM)");
    }
    auto prev = set_term(screen);

    auto cleanup = [&] {
        endwin();
        set_term(prev);
        delscreen(screen);
        std::fclose(tty);
    };

    try {
        TableViewer{table}.run();
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
}

} // namespace nodel::tview
