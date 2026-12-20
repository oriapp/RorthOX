#ifndef EDIT_BUFFER_H
#define EDIT_BUFFER_H

#include <stdbool.h>

// The text of the editor (programs/edit/edit.c) and what it does to it. Uses no library code and no
// syscalls, so a host check can compile it as it is.

// The most text the editor holds: the lines and the '\n' between them (32 KiB)
#define EDIT_BUFFER_SIZE (32 * 1024)
// Tab puts in this many spaces
#define EDIT_TAB_SPACES 4

// The text being edited: lines joined with '\n' in text[0..length), so it always has at least one
// (possibly empty) line. The cursor is a byte offset; top and left are the first line and column
// on the screen.
struct edit_buffer
{
    char text[EDIT_BUFFER_SIZE];
    int length;
    int point;
    // The column Up, Down and the page keys aim for, or -1 for the cursor's own
    int goal;
    int top;
    int left;
    bool modified;
};

// The cursor keys edit_buffer_move takes
enum edit_move
{
    EDIT_MOVE_LEFT,
    EDIT_MOVE_RIGHT,
    EDIT_MOVE_UP,
    EDIT_MOVE_DOWN,
    EDIT_MOVE_HOME,
    EDIT_MOVE_END,
    EDIT_MOVE_PAGE_UP,
    EDIT_MOVE_PAGE_DOWN,
};

// One empty line, cursor at its start, not modified.
void edit_buffer_init(struct edit_buffer *buffer);
// Appends <size> bytes of a file being loaded, dropping every CR byte. Returns 0, or -EFBIG
// when the text would get longer than EDIT_BUFFER_SIZE, and then nothing is appended. Leaves
// the cursor and the modified flag alone.
int edit_buffer_load(struct edit_buffer *buffer, const char *data, int size);
// The file the buffer saves as: the lines joined with '\n', and a '\n' after the last line unless
// it is empty. Copies at most <size> bytes of it from byte <offset> to <out> and returns how
// many (0 at the end).
int edit_buffer_save(const struct edit_buffer *buffer, int offset, char *out, int size);
// Puts <size> bytes in at the cursor and moves the cursor past them ('\n' splits the line).
// Returns 0, or -EFBIG when they don't all fit, and then the text and the cursor stay.
// Every change and every move but Up, Down and the page keys forgets the goal column.
int edit_buffer_insert(struct edit_buffer *buffer, const char *bytes, int size);
// Backspace: removes the byte before the cursor (at the start of a line, joins it to the line
// above). Delete: removes the byte at the cursor (at the end of a line, joins the next one).
// Both do nothing at the start or end of the text.
void edit_buffer_backspace(struct edit_buffer *buffer);
void edit_buffer_delete(struct edit_buffer *buffer);
// Moves the cursor. Left and Right cross line ends; Up and Down go one line, PageUp and PageDown
// <rows> lines (stopping at the first and last line), to the goal column or the line's end if it
// is shorter; Home and End go to the start and end of the line.
void edit_buffer_move(struct edit_buffer *buffer, enum edit_move move, int rows);
// The cursor's line and column, from 0.
void edit_buffer_position(const struct edit_buffer *buffer, int *line, int *column);
// Moves top and left as little as needed for the cursor to be inside a view of <rows> x <columns>.
void edit_buffer_scroll(struct edit_buffer *buffer, int rows, int columns);
// Fills <rows> * <columns> cells with what that view shows from top and left: one line per row,
// blanks after a line's end and after the last line, '?' for bytes outside ' '..'~'.
void edit_buffer_render(const struct edit_buffer *buffer, char *cells, int rows, int columns);

#endif
