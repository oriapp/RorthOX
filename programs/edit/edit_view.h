#ifndef EDIT_VIEW_H
#define EDIT_VIEW_H

// What the editor (programs/edit/edit.c) must redraw. Uses no library code and no syscalls, so a host
// check can compile it as it is.

// Compares the page on the screen (shown) with the next one (next), row by row. A page is rows - 1 rows
// of columns cells and a last row of last_row_cells cells (the status row, which leaves out the bottom
// right cell). Sets changed[row] to 1 for a row with any cell that differs, else 0, and returns how
// many rows differ.
int edit_view_changed_rows(const char *shown, const char *next, int rows, int columns, int last_row_cells,
                           unsigned char *changed);

#endif
