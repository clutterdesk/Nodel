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
#include <clocale>
#include <cstdio>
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
/// Interactive viewer for a nodel LIST whose elements are LISTs (rows).
/// - Rows may have different lengths; missing cells are shown blank.
/// - A row that is not a LIST is shown as a single cell in column 0.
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

    // --- geometry ------------------------------------------------------

    /// Maximum width of a column view: half the terminal width, minus 4.
    int max_col_width() const { return std::max(1, COLS / 2 - 4); }

    /// Natural (uncapped) display width of column @p c over all rows; cached.
    int natural_width(size_t c) {
        auto it = m_width_cache.find(c);
        if (it != m_width_cache.end()) return it->second;
        int w = (int)std::to_string(c).size();  // header label
        for (size_t r = 0; r < m_n_rows; ++r) {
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
        if (m_cur_row < m_top_row) m_top_row = m_cur_row;
        else if (m_cur_row >= m_top_row + h) m_top_row = m_cur_row - h + 1;

        if (m_cur_col < m_left_col) m_left_col = m_cur_col;
        while (m_left_col < m_cur_col && !col_fully_visible(m_cur_col)) ++m_left_col;
    }

    // --- input ---------------------------------------------------------

    void handle_key(int ch) {
        size_t page = std::max(1, body_height() - 1);
        size_t last_row = m_n_rows > 0? m_n_rows - 1: 0;
        size_t last_col = m_n_cols > 0? m_n_cols - 1: 0;

        switch (ch) {
            case KEY_UP:    if (m_cur_row > 0) --m_cur_row; break;
            case KEY_DOWN:  if (m_cur_row < last_row) ++m_cur_row; break;
            case KEY_LEFT:  if (m_cur_col > 0) --m_cur_col; break;
            case KEY_RIGHT: if (m_cur_col < last_col) ++m_cur_col; break;
            case KEY_PPAGE: m_cur_row = m_cur_row > page? m_cur_row - page: 0; break;
            case KEY_NPAGE: m_cur_row = std::min(last_row, m_cur_row + page); break;
            case KEY_HOME:  m_cur_col = 0; break;
            case KEY_END:   m_cur_col = last_col; break;
            case 'g':       m_cur_row = 0; break;
            case 'G':       m_cur_row = last_row; break;
            case KEY_RESIZE: break;  // geometry is recomputed on every draw
            default: return;
        }
        scroll_to_cursor();
    }

    // --- drawing -------------------------------------------------------

    void init_screen() {
        cbreak();
        noecho();
        keypad(stdscr, TRUE);
        curs_set(0);
        if (has_colors()) {
            start_color();
            use_default_colors();
            init_pair(1, COLOR_CYAN, -1);    // header / gutter
            init_pair(2, COLOR_YELLOW, -1);  // cursor row/col labels
        }
    }

    void put(int y, int x, const std::wstring& s) { mvaddwstr(y, x, s.c_str()); }

    void draw() {
        erase();
        scroll_to_cursor();  // keeps the cursor visible after a resize

        auto spans = visible_columns();
        size_t n_rows = visible_row_count();
        int gutter = gutter_width();
        auto header_attr = has_colors()? COLOR_PAIR(1): A_DIM;
        auto label_attr = (has_colors()? COLOR_PAIR(2): A_NORMAL) | A_BOLD;

        // column header
        for (auto& span : spans) {
            attrset(span.col == m_cur_col? label_attr: header_attr);
            put(header_y(), span.x, text::fit(text::widen(std::to_string(span.col), true), span.w));
        }

        // body
        for (size_t i = 0; i < n_rows; ++i) {
            size_t r = m_top_row + i;
            int y = body_y() + (int)i;
            attrset(r == m_cur_row? label_attr: header_attr);
            put(y, 0, text::fit(text::widen(std::to_string(r), true), gutter - 1, true));
            for (auto& span : spans) {
                auto obj = cell(r, span.col);
                auto s = text::fit(text::widen(cell_str(obj), true), span.w, is_numeric(obj));
                attrset(r == m_cur_row && span.col == m_cur_col? A_REVERSE: A_NORMAL);
                put(y, span.x, s);
            }
        }
        attrset(A_NORMAL);

        if (m_n_rows == 0 || m_n_cols == 0) {
            put(body_y(), gutter + 1, L"(empty table)");
        }

        // separator
        attrset(header_attr);
        put(separator_y(), 0, std::wstring(COLS, L'\u2500'));

        // detail: full content of the cursor cell, wrapped
        attrset(A_NORMAL);
        if (m_n_rows > 0 && m_n_cols > 0) {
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
        if (m_n_rows > 0 && m_n_cols > 0) {
            auto obj = cell(m_cur_row, m_cur_col);
            type = obj.is_empty()? "missing": std::string{obj.type_name()};
        }
        std::string status = " Row " + std::to_string(m_cur_row) + " of " + std::to_string(m_n_rows)
                           + "  Col " + std::to_string(m_cur_col) + " of " + std::to_string(m_n_cols)
                           + (type.empty()? "": "  [" + type + "]");
        std::string keys = "arrows/PgUp/PgDn/Home/End/g/G move  q quit ";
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
