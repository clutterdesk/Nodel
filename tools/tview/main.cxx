/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
/// Stand-alone curses viewer for a nodel LIST of LISTs.
///
/// Usage: nodel_tview [--csv|--json] <file | ->
///   - The format is taken from the file extension (.csv, otherwise JSON),
///     or forced with --csv / --json.
///   - Use '-' to read from stdin; keyboard input always comes from /dev/tty.
#include <nodel/tview/TableViewer.hxx>

#include <nodel/parser/csv.hxx>
#include <nodel/parser/json.hxx>

#include <cstdio>
#include <iostream>
#include <iterator>
#include <string>

using namespace nodel;

namespace {

int usage(const char* prog) {
    std::cerr << "Usage: " << prog << " [--csv|--json] <file | ->\n"
              << "  View a nodel list of lists (JSON array of arrays, or CSV) in the terminal.\n";
    return 2;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

int main(int argc, char** argv) {
    enum { AUTO, CSV, JSON } format = AUTO;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--csv") format = CSV;
        else if (arg == "--json") format = JSON;
        else if (arg == "-h" || arg == "--help") return usage(argv[0]);
        else if (path.empty()) path = arg;
        else return usage(argv[0]);
    }
    if (path.empty()) return usage(argv[0]);

    bool is_csv = format == CSV || (format == AUTO && ends_with(path, ".csv"));
    bool from_stdin = path == "-";

    Object table;
    if (from_stdin) {
        std::string input{std::istreambuf_iterator<char>{std::cin}, std::istreambuf_iterator<char>{}};
        table = is_csv? csv::parse(std::move(input)): json::parse(input);
    } else {
        table = is_csv? csv::parse_file(path): json::parse_file(path);
    }

    if (table.type() == Object::ERROR) {
        std::cerr << table.to_str() << '\n';
        return 1;
    }
    try {
        tview::view(table);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
