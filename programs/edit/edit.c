#include "rorthox.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "tap.h"
#include "memory.h"
#include "edit_buffer.h"
#include "edit_view.h"

// The text rows and the status row under them
#define EDIT_ROWS (RORTHOX_CONSOLE_ROWS - 1)
#define EDIT_COLUMNS RORTHOX_CONSOLE_COLUMNS
// The cells a redraw writes: every cell but the bottom right one, which would scroll the page
#define EDIT_PAGE_CELLS (RORTHOX_CONSOLE_ROWS * RORTHOX_CONSOLE_COLUMNS - 1)
// The status row's cells: the last row without its last cell
#define EDIT_STATUS_CELLS (EDIT_PAGE_CELLS - EDIT_ROWS * EDIT_COLUMNS)
// A read or write moves at most this much (syscalls 14, 15)
#define EDIT_CHUNK_SIZE 4096

// Keys the editor takes besides text and the KEY_* codes
#define EDIT_KEY_BACKSPACE 0x08
#define EDIT_KEY_TAB 0x09
#define EDIT_KEY_ENTER 13
#define EDIT_KEY_CTRL_Q 17
#define EDIT_KEY_CTRL_S 19

static struct edit_buffer buffer;
static char chunk[EDIT_CHUNK_SIZE];
static char page[EDIT_PAGE_CELLS + 1];
// The cells on the screen: a redraw prints only the rows of page that differ from them
static char shown[EDIT_PAGE_CELLS];
// The file's path as given, and the note shown on the status row until the next key
static const char *path;
static char note[48];
// The screen cursor, as a cell number: only the editor writes to the page while it runs
static int screen_cell;

// Copies <text> to note, cut to fit.
static void edit_note(const char *text)
{
    strncpy(note, text, sizeof(note));
}

// Notes <text> and the error <res>.
static void edit_note_error(const char *text, int res)
{
    edit_note(text);
    int length = strlen(note);
    const char *number = itoa(res);
    for (int i = 0; number[i] && length < (int)sizeof(note) - 1; i++)
    {
        note[length++] = number[i];
    }
    note[length] = 0;
}

// Appends <text> to the status row at *at, as much as fits its <size> cells. A byte outside ' '..'~' (the path
// can hold any) shows as '?', like in the text, so it can't move the screen cursor.
static void edit_status_add(char *row, int *at, int size, const char *text)
{
    for (int i = 0; text[i] && *at < size; i++)
    {
        char c = text[i];
        row[(*at)++] = c >= ' ' && c <= '~' ? c : '?';
    }
}

// The status row: the path, line:column (from 1), "modified" when the text isn't saved, the note.
static void edit_status(char *row, int size)
{
    int line, column;
    edit_buffer_position(&buffer, &line, &column);
    int at = 0;
    edit_status_add(row, &at, size, path);
    edit_status_add(row, &at, size, "  ");
    edit_status_add(row, &at, size, itoa(line + 1));
    edit_status_add(row, &at, size, ":");
    edit_status_add(row, &at, size, itoa(column + 1));
    if (buffer.modified)
    {
        edit_status_add(row, &at, size, "  modified");
    }
    if (note[0])
    {
        edit_status_add(row, &at, size, "  ");
        edit_status_add(row, &at, size, note);
    }
    while (at < size)
    {
        row[at++] = ' ';
    }
}

// Draws the rows of the page that changed since the last draw and puts the screen cursor on the text cursor.
static void edit_draw(void)
{
    edit_buffer_scroll(&buffer, EDIT_ROWS, EDIT_COLUMNS);
    edit_buffer_render(&buffer, page, EDIT_ROWS, EDIT_COLUMNS);
    edit_status(page + EDIT_ROWS * EDIT_COLUMNS, EDIT_STATUS_CELLS);
    unsigned char changed[RORTHOX_CONSOLE_ROWS];
    edit_view_changed_rows(shown, page, RORTHOX_CONSOLE_ROWS, EDIT_COLUMNS, EDIT_STATUS_CELLS, changed);
    for (int row = 0; row < RORTHOX_CONSOLE_ROWS; row++)
    {
        if (!changed[row])
        {
            continue;
        }
        int start = row * EDIT_COLUMNS;
        int end = row == EDIT_ROWS ? EDIT_PAGE_CELLS : start + EDIT_COLUMNS;
        rorthox_terminal_move_cursor(start - screen_cell);
        char kept = page[end];
        page[end] = 0;
        print(page + start);
        page[end] = kept;
        memcpy(shown + start, page + start, end - start);
        // Writing the last cell of a row moves the cursor to the next row; the status row stops one short
        screen_cell = end;
    }
    int line, column;
    edit_buffer_position(&buffer, &line, &column);
    int cell = (line - buffer.top) * EDIT_COLUMNS + column - buffer.left;
    rorthox_terminal_move_cursor(cell - screen_cell);
    screen_cell = cell;
}

// Reads the file into the buffer. A missing file is a new, empty one. Returns 0 or the error.
static int edit_load(void)
{
    int fd = rorthox_open_long(path, RORTHOX_FILE_READ);
    if (fd == -ENOENT)
    {
        edit_note("new file");
        return 0;
    }
    if (fd < 0)
    {
        return fd;
    }
    int res;
    while ((res = rorthox_read(fd, chunk, sizeof(chunk))) > 0)
    {
        res = edit_buffer_load(&buffer, chunk, res);
        if (res < 0)
        {
            break;
        }
    }
    int closed = rorthox_close(fd);
    return res < 0 ? res : closed;
}

// Writes the buffer to the file (truncating it). Returns 0 or the error of the call that failed.
static int edit_write(int fd)
{
    int offset = 0;
    int count;
    while ((count = edit_buffer_save(&buffer, offset, chunk, sizeof(chunk))) > 0)
    {
        for (int done = 0; done < count;)
        {
            int res = rorthox_write(fd, chunk + done, count - done);
            if (res < 0)
            {
                return res;
            }
            if (res == 0)
            {
                return -EIO;
            }
            done += res;
        }
        offset += count;
    }
    return 0;
}

// Ctrl+S: saves the buffer and notes how that went.
static void edit_save(void)
{
    int fd = rorthox_open_long(path, RORTHOX_FILE_WRITE);
    if (fd < 0)
    {
        edit_note_error("not saved: error ", fd);
        return;
    }
    int res = edit_write(fd);
    int closed = rorthox_close(fd);
    if (res == 0)
    {
        res = closed;
    }
    if (res < 0)
    {
        edit_note_error("save failed: error ", res);
        return;
    }
    buffer.modified = false;
    edit_note("saved");
}

// Puts <text> in at the cursor, or notes that the buffer is full.
static void edit_insert(const char *text, int size)
{
    if (edit_buffer_insert(&buffer, text, size) < 0)
    {
        edit_note("full: the text has its 32 KiB");
    }
}

// Handles one key other than Ctrl+Q.
static void edit_key(int key)
{
    switch (key)
    {
    case EDIT_KEY_CTRL_S:
        edit_save();
        return;
    case EDIT_KEY_ENTER:
        edit_insert("\n", 1);
        return;
    case EDIT_KEY_TAB:
        edit_insert("    ", EDIT_TAB_SPACES);
        return;
    case EDIT_KEY_BACKSPACE:
        edit_buffer_backspace(&buffer);
        return;
    case RORTHOX_KEY_DELETE:
        edit_buffer_delete(&buffer);
        return;
    case RORTHOX_KEY_LEFT:
        edit_buffer_move(&buffer, EDIT_MOVE_LEFT, EDIT_ROWS);
        return;
    case RORTHOX_KEY_RIGHT:
        edit_buffer_move(&buffer, EDIT_MOVE_RIGHT, EDIT_ROWS);
        return;
    case RORTHOX_KEY_UP:
        edit_buffer_move(&buffer, EDIT_MOVE_UP, EDIT_ROWS);
        return;
    case RORTHOX_KEY_DOWN:
        edit_buffer_move(&buffer, EDIT_MOVE_DOWN, EDIT_ROWS);
        return;
    case RORTHOX_KEY_HOME:
        edit_buffer_move(&buffer, EDIT_MOVE_HOME, EDIT_ROWS);
        return;
    case RORTHOX_KEY_END:
        edit_buffer_move(&buffer, EDIT_MOVE_END, EDIT_ROWS);
        return;
    case RORTHOX_KEY_PAGE_UP:
        edit_buffer_move(&buffer, EDIT_MOVE_PAGE_UP, EDIT_ROWS);
        return;
    case RORTHOX_KEY_PAGE_DOWN:
        edit_buffer_move(&buffer, EDIT_MOVE_PAGE_DOWN, EDIT_ROWS);
        return;
    default:
        break;
    }
    // Other control codes and special keys are no text
    if (key >= ' ' && key <= '~')
    {
        char c = (char)key;
        edit_insert(&c, 1);
    }
}

// edit file: edits the file full screen; Ctrl+S saves, Ctrl+Q quits (twice when the text isn't saved).
// Returns 0, or the error when the file can't be read.
int main(int argc, char **argv)
{
    if (argc != 2)
    {
        print("usage: edit file\n");
        return -EINVARG;
    }
    path = argv[1];
    edit_buffer_init(&buffer);
    int res = edit_load();
    if (res < 0)
    {
        printf("edit: %s: error %i\n", path, res);
        return res;
    }

    rorthox_clear_screen();
    // The cleared page is blank: the first draw prints only the rows that hold something
    memset(shown, ' ', sizeof(shown));
    screen_cell = 0;
    bool quitting = false;
    while (true)
    {
        edit_draw();
        tap_ready("edit");
        int key = rorthox_getkeyblock();
        note[0] = 0;
        if (key == EDIT_KEY_CTRL_Q)
        {
            if (!buffer.modified || quitting)
            {
                break;
            }
            quitting = true;
            edit_note("not saved: Ctrl+Q again quits");
            continue;
        }
        quitting = false;
        edit_key(key);
    }
    rorthox_clear_screen();
    return 0;
}
