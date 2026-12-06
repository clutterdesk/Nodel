/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
/// Curses table viewer, kept in its own translation unit so that curses
/// declarations (ERR, OK, COLS, ...) stay out of module.cxx.
#include <nodel/tview/TableViewer.hxx>

namespace nodel::python {

void view_table(const Object& table) {
    tview::view(table);
}

} // namespace nodel::python
