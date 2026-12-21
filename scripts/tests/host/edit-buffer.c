/*
 * Host check for scripts/tests/edit-buffer.sh: the real programs/edit/edit_buffer.c (the text of the
 * `edit` program and everything the keys do to it), built on its own with the host C compiler.
 *
 * The reference is a model written here that keeps the text as an array of lines and the cursor
 * as (line, column), the way the rules in programs/edit/edit_buffer.h read; it shares no code
 * with the buffer, which keeps one flat array and a byte offset.
 *
 * Parts:
 *   edges      insert, split, join and delete at the start and end of a line and of the text; the
 *              cursor keys at the text's edges and the goal column of Up and Down
 *   limit      the 32 KiB limit: a load or an insert that just fits, one byte more refused with
 *              nothing changed, CR bytes not counted, Tab refused whole
 *   crlf       CR bytes dropped on load (CRLF, lone CRs, a CRLF split between two loads)
 *   roundtrip  random files (all kinds of bytes) loaded in random pieces and saved in random pieces:
 *              the bytes the model's rule gives, and loading what was saved saves the same again
 *   model      random keys on random texts against the model: the saved text, the cursor, the
 *              modified flag
 *   view       random keys with a small view: the cursor stays in it, the view moves as little
 *              as it must, and the cells shown are the model's
 *   rows       edit_view.c: the rows a redraw prints after a key, on a small page with a status row
 *              (line:column) one cell short: none, the status row, a line and the status row, all
 *
 * Prints "  <part>: <n> checks, <failed> failed" per part.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edit_buffer.h"
#include "edit_view.h"
#include "../../include/rorthox/status.h"

static int checks, failed, total_failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok && ++failed <= 20)
    {
        printf("  FAIL %s\n", what);
    }
}

static void part_end(const char *part)
{
    printf("  %s: %d checks, %d failed\n", part, checks, failed);
    total_failed += failed;
    checks = failed = 0;
}

static unsigned int seed = 12345;

static unsigned int next_random(void)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7fff;
}

static struct edit_buffer buffer;
// The saved file, read through edit_buffer_save in one piece
static char saved[EDIT_BUFFER_SIZE + 2];

static int save_all(const struct edit_buffer *b)
{
    return edit_buffer_save(b, 0, saved, sizeof(saved));
}

// The buffer saves exactly <text>.
static int saves(const char *text)
{
    int n = save_all(&buffer);
    return n == (int)strlen(text) && memcmp(saved, text, n) == 0;
}

static int at(int line, int column)
{
    int l, c;
    edit_buffer_position(&buffer, &l, &c);
    return l == line && c == column;
}

static void fresh(const char *text)
{
    edit_buffer_init(&buffer);
    edit_buffer_load(&buffer, text, strlen(text));
}

static void key(enum edit_move move)
{
    edit_buffer_move(&buffer, move, 24);
}

static void part_edges(void)
{
    fresh("");
    edit_buffer_backspace(&buffer);
    edit_buffer_delete(&buffer);
    key(EDIT_MOVE_LEFT);
    key(EDIT_MOVE_UP);
    expect(saves("") && at(0, 0) && !buffer.modified, "empty text: backspace, delete, left, up change nothing");
    edit_buffer_insert(&buffer, "ab", 2);
    expect(saves("ab\n") && at(0, 2) && buffer.modified, "insert into an empty text, final newline added");

    fresh("ab");
    expect(!buffer.modified && at(0, 0), "a load is not a change and leaves the cursor at the start");
    edit_buffer_insert(&buffer, "\n", 1);
    expect(saves("\nab\n") && at(1, 0), "Enter at the start of a line");
    key(EDIT_MOVE_END);
    edit_buffer_insert(&buffer, "\n", 1);
    expect(saves("\nab\n") && at(2, 0), "Enter at the end of the last line gives an empty last line, no extra newline");
    edit_buffer_insert(&buffer, "c", 1);
    expect(saves("\nab\nc\n") && at(2, 1), "typing on the new last line");

    fresh("ab\ncd");
    key(EDIT_MOVE_DOWN);
    expect(at(1, 0), "Down to the start of the next line");
    edit_buffer_backspace(&buffer);
    expect(saves("abcd\n") && at(0, 2), "Backspace at the start of a line joins it to the line above");
    edit_buffer_backspace(&buffer);
    expect(saves("acd\n") && at(0, 1), "Backspace inside a line");

    fresh("ab\ncd\n");
    key(EDIT_MOVE_END);
    edit_buffer_delete(&buffer);
    expect(saves("abcd\n") && at(0, 2), "Delete at the end of a line joins the next one");
    key(EDIT_MOVE_DOWN);
    key(EDIT_MOVE_END);
    expect(at(1, 0), "Down to the empty last line after the final newline");
    edit_buffer_delete(&buffer);
    expect(saves("abcd\n") && at(1, 0), "Delete at the end of the text does nothing");
    edit_buffer_backspace(&buffer);
    expect(saves("abcd\n") && at(0, 4), "Backspace on the empty last line removes the final newline only");
    key(EDIT_MOVE_HOME);
    edit_buffer_backspace(&buffer);
    expect(saves("abcd\n") && at(0, 0), "Backspace at the start of the text does nothing");
    edit_buffer_delete(&buffer);
    expect(saves("bcd\n") && at(0, 0), "Delete at the start of the text");

    fresh("ab\ncd");
    key(EDIT_MOVE_DOWN);
    key(EDIT_MOVE_LEFT);
    expect(at(0, 2), "Left at the start of a line goes to the end of the line above");
    key(EDIT_MOVE_RIGHT);
    expect(at(1, 0), "Right at the end of a line goes to the start of the next");
    key(EDIT_MOVE_END);
    key(EDIT_MOVE_RIGHT);
    key(EDIT_MOVE_DOWN);
    expect(at(1, 2), "Right and Down at the end of the text stay");
    key(EDIT_MOVE_UP);
    key(EDIT_MOVE_UP);
    expect(at(0, 2), "Up on the first line stays");

    fresh("abcdef\nx\nabcdef\n");
    for (int i = 0; i < 5; i++)
    {
        key(EDIT_MOVE_RIGHT);
    }
    key(EDIT_MOVE_DOWN);
    expect(at(1, 1), "Down to a shorter line goes to its end");
    key(EDIT_MOVE_DOWN);
    expect(at(2, 5), "the next Down comes back to the goal column");
    key(EDIT_MOVE_UP);
    key(EDIT_MOVE_HOME);
    key(EDIT_MOVE_DOWN);
    expect(at(2, 0), "Home forgets the goal column");
    edit_buffer_move(&buffer, EDIT_MOVE_PAGE_UP, 24);
    expect(at(0, 0), "PageUp stops at the first line");
    key(EDIT_MOVE_END);
    edit_buffer_move(&buffer, EDIT_MOVE_PAGE_DOWN, 2);
    expect(at(2, 6), "PageDown goes <rows> lines");
    edit_buffer_move(&buffer, EDIT_MOVE_PAGE_DOWN, 2);
    expect(at(3, 0), "PageDown stops at the last line");

    fresh("ab");
    key(EDIT_MOVE_RIGHT);
    edit_buffer_insert(&buffer, "    ", EDIT_TAB_SPACES);
    expect(saves("a    b\n") && at(0, 5), "Tab puts in four spaces");
    part_end("edges");
}

static void part_limit(void)
{
    static char big[EDIT_BUFFER_SIZE + 200];
    memset(big, 'a', sizeof(big));

    edit_buffer_init(&buffer);
    expect(edit_buffer_load(&buffer, big, EDIT_BUFFER_SIZE + 1) == -EFBIG && buffer.length == 0,
           "a load of 32 KiB + 1 is refused and appends nothing");
    expect(edit_buffer_load(&buffer, big, EDIT_BUFFER_SIZE) == 0 && buffer.length == EDIT_BUFFER_SIZE,
           "a load of exactly 32 KiB fits");
    expect(edit_buffer_load(&buffer, big, 1) == -EFBIG && buffer.length == EDIT_BUFFER_SIZE,
           "one byte more is refused");
    expect(edit_buffer_load(&buffer, "\r\r", 2) == 0 && buffer.length == EDIT_BUFFER_SIZE,
           "CR bytes on a full buffer cost nothing");
    expect(save_all(&buffer) == EDIT_BUFFER_SIZE + 1 && saved[EDIT_BUFFER_SIZE] == '\n',
           "a full buffer saves 32 KiB and the final newline");

    expect(edit_buffer_insert(&buffer, "b", 1) == -EFBIG && !buffer.modified && buffer.length == EDIT_BUFFER_SIZE &&
               buffer.point == 0,
           "an insert into a full buffer is refused, nothing changes");
    expect(edit_buffer_insert(&buffer, "\n", 1) == -EFBIG, "Enter into a full buffer is refused");
    key(EDIT_MOVE_END);
    edit_buffer_backspace(&buffer);
    expect(edit_buffer_insert(&buffer, "b", 1) == 0 && buffer.length == EDIT_BUFFER_SIZE && buffer.text[EDIT_BUFFER_SIZE - 1] == 'b',
           "after a Backspace the last byte fits again");
    for (int i = 0; i < 3; i++)
    {
        edit_buffer_backspace(&buffer);
    }
    expect(edit_buffer_insert(&buffer, "    ", EDIT_TAB_SPACES) == -EFBIG && buffer.length == EDIT_BUFFER_SIZE - 3,
           "Tab with room for 3 spaces is refused whole");
    edit_buffer_backspace(&buffer);
    expect(edit_buffer_insert(&buffer, "    ", EDIT_TAB_SPACES) == 0 && buffer.length == EDIT_BUFFER_SIZE,
           "Tab with room for 4 spaces fits");

    for (int i = 0; i < 100; i++)
    {
        big[i * 7] = '\r';
    }
    edit_buffer_init(&buffer);
    expect(edit_buffer_load(&buffer, big, EDIT_BUFFER_SIZE + 100) == 0 && buffer.length == EDIT_BUFFER_SIZE,
           "a file of 32 KiB + 100 CR bytes fits");
    edit_buffer_init(&buffer);
    expect(edit_buffer_load(&buffer, big, EDIT_BUFFER_SIZE + 101) == -EFBIG && buffer.length == 0,
           "one byte more than that is refused");
    part_end("limit");
}

static void part_crlf(void)
{
    fresh("a\r\nb\r\n");
    expect(saves("a\nb\n"), "CRLF lines");
    fresh("\r");
    expect(saves(""), "a file of one CR is empty");
    fresh("a\rb\r");
    expect(saves("ab\n"), "lone CRs go too");
    fresh("\r\n\r\n");
    expect(saves("\n\n"), "empty CRLF lines");
    edit_buffer_init(&buffer);
    edit_buffer_load(&buffer, "one\r", 4);
    edit_buffer_load(&buffer, "\ntwo", 4);
    expect(saves("one\ntwo\n") && at(0, 0), "a CRLF split between two loads");
    key(EDIT_MOVE_DOWN);
    expect(at(1, 0), "the CR is no column");
    part_end("crlf");
}

static char random_byte(void)
{
    static const char kinds[] = "\n\r\t\0\xff ~aZ";
    unsigned int r = next_random() % 16;
    return r < sizeof(kinds) - 1 ? kinds[r] : (char)(' ' + next_random() % 95);
}

static void part_roundtrip(void)
{
    static char file[EDIT_BUFFER_SIZE + 64], want[EDIT_BUFFER_SIZE + 64], got[EDIT_BUFFER_SIZE + 64];
    static struct edit_buffer again;
    for (int run = 0; run < 2000; run++)
    {
        int size = run % 100 == 0 ? EDIT_BUFFER_SIZE - 50 + (int)(next_random() % 40) : (int)(next_random() % 600);
        int crs = 0;
        for (int i = 0; i < size; i++)
        {
            file[i] = random_byte();
            crs += file[i] == '\r';
        }
        if (run % 3 == 0 && size > 0)
        {
            file[size - 1] = '\n';
        }
        // The rule: CR bytes dropped, a newline after a last line that isn't empty
        int wanted = 0;
        for (int i = 0; i < size; i++)
        {
            if (file[i] != '\r')
            {
                want[wanted++] = file[i];
            }
        }
        if (wanted > 0 && want[wanted - 1] != '\n')
        {
            want[wanted++] = '\n';
        }

        edit_buffer_init(&buffer);
        int res = 0;
        for (int done = 0; done < size && res == 0;)
        {
            int piece = 1 + (int)(next_random() % 700);
            piece = piece < size - done ? piece : size - done;
            res = edit_buffer_load(&buffer, file + done, piece);
            done += piece;
        }
        expect(res == 0, "a random file under 32 KiB loads");
        int count = 0, n;
        // Pieces of 1-900 bytes until a save gives 0 (bounded: a save that never ends fails)
        for (int tries = 0; tries <= EDIT_BUFFER_SIZE + 1; tries++)
        {
            int piece = 1 + (int)(next_random() % 900);
            n = edit_buffer_save(&buffer, count, got + count, piece);
            expect(n >= 0 && n <= piece && count + n <= wanted, "a save piece is at most the size asked for and the file");
            if (n <= 0 || count + n > wanted)
            {
                break;
            }
            count += n;
        }
        expect(count == wanted && memcmp(got, want, wanted) == 0, "saved bytes are the file's, CRs gone, final newline");
        expect(edit_buffer_save(&buffer, count, got, 10) == 0 && edit_buffer_save(&buffer, count + 5, got, 10) == 0 &&
                   edit_buffer_save(&buffer, 0, got, 0) == 0,
               "a save from the end or past it, or of 0 bytes, gives 0");

        edit_buffer_init(&again);
        expect(edit_buffer_load(&again, got, count) == 0 && edit_buffer_save(&again, 0, file, sizeof(file)) == count &&
                   memcmp(file, got, count) == 0,
               "loading what was saved saves the same bytes");
    }
    part_end("roundtrip");
}

// The model: lines (each its own allocation) and a cursor as (line, column)
struct model
{
    char *lines[EDIT_BUFFER_SIZE + 1];
    int lengths[EDIT_BUFFER_SIZE + 1];
    int count;
    int line, column, goal;
    int top, left;
    int modified;
};

static struct model model;

// Room for <length> bytes in line <line>.
static void model_room(int line, int length)
{
    model.lines[line] = realloc(model.lines[line], length + 1);
    if (!model.lines[line])
    {
        printf("  out of memory\n");
        exit(1);
    }
}

static int model_size(void)
{
    int size = model.count - 1;
    for (int i = 0; i < model.count; i++)
    {
        size += model.lengths[i];
    }
    return size;
}

static void model_set(const char *text, int size)
{
    for (int i = 0; i < model.count; i++)
    {
        free(model.lines[i]);
    }
    memset(&model, 0, sizeof(model));
    model.goal = -1;
    model.count = 1;
    model_room(0, 0);
    for (int i = 0; i < size; i++)
    {
        if (text[i] == '\n')
        {
            model_room(model.count++, 0);
        }
        else
        {
            int line = model.count - 1;
            model_room(line, model.lengths[line] + 1);
            model.lines[line][model.lengths[line]++] = text[i];
        }
    }
}

// The file the model saves as: the lines joined with '\n', a '\n' after a last line that isn't empty.
static int model_save(char *out)
{
    int n = 0;
    for (int i = 0; i < model.count; i++)
    {
        memcpy(out + n, model.lines[i], model.lengths[i]);
        n += model.lengths[i];
        if (i < model.count - 1 || model.lengths[i] > 0)
        {
            out[n++] = '\n';
        }
    }
    return n;
}

static void model_join(int line)
{
    model_room(line, model.lengths[line] + model.lengths[line + 1]);
    memcpy(model.lines[line] + model.lengths[line], model.lines[line + 1], model.lengths[line + 1]);
    model.lengths[line] += model.lengths[line + 1];
    free(model.lines[line + 1]);
    memmove(&model.lines[line + 1], &model.lines[line + 2], (model.count - line - 2) * sizeof(model.lines[0]));
    memmove(&model.lengths[line + 1], &model.lengths[line + 2], (model.count - line - 2) * sizeof(model.lengths[0]));
    model.count--;
    model.modified = 1;
}

static void model_type(char c)
{
    if (model_size() + 1 > EDIT_BUFFER_SIZE)
    {
        return;
    }
    char *text;
    if (c == '\n')
    {
        memmove(&model.lines[model.line + 2], &model.lines[model.line + 1], (model.count - model.line - 1) * sizeof(model.lines[0]));
        memmove(&model.lengths[model.line + 2], &model.lengths[model.line + 1], (model.count - model.line - 1) * sizeof(model.lengths[0]));
        model.count++;
        model.lines[model.line + 1] = NULL;
        model.lengths[model.line + 1] = model.lengths[model.line] - model.column;
        model_room(model.line + 1, model.lengths[model.line + 1]);
        memcpy(model.lines[model.line + 1], model.lines[model.line] + model.column, model.lengths[model.line + 1]);
        model.lengths[model.line] = model.column;
        model.line++;
        model.column = 0;
    }
    else
    {
        model_room(model.line, model.lengths[model.line] + 1);
        text = model.lines[model.line];
        memmove(text + model.column + 1, text + model.column, model.lengths[model.line] - model.column);
        text[model.column++] = c;
        model.lengths[model.line]++;
    }
    model.modified = 1;
}

static void model_vertical(int lines)
{
    if (model.goal < 0)
    {
        model.goal = model.column;
    }
    model.line += lines;
    if (model.line < 0)
    {
        model.line = 0;
    }
    if (model.line >= model.count)
    {
        model.line = model.count - 1;
    }
    model.column = model.goal < model.lengths[model.line] ? model.goal : model.lengths[model.line];
}

// One random key on both the buffer and the model.
static void random_key(int rows)
{
    unsigned int r = next_random() % 20;
    char c = (char)(' ' + next_random() % 95);
    int vertical = 0;
    if (r < 6)
    {
        edit_buffer_insert(&buffer, &c, 1);
        model_type(c);
    }
    else if (r == 6)
    {
        edit_buffer_insert(&buffer, "\n", 1);
        model_type('\n');
    }
    else if (r == 7)
    {
        if (edit_buffer_insert(&buffer, "    ", EDIT_TAB_SPACES) == 0)
        {
            for (int i = 0; i < EDIT_TAB_SPACES; i++)
            {
                model_type(' ');
            }
        }
    }
    else if (r == 8)
    {
        edit_buffer_backspace(&buffer);
        if (model.column > 0)
        {
            memmove(model.lines[model.line] + model.column - 1, model.lines[model.line] + model.column,
                    model.lengths[model.line] - model.column);
            model.lengths[model.line]--;
            model.column--;
            model.modified = 1;
        }
        else if (model.line > 0)
        {
            model.column = model.lengths[model.line - 1];
            model.line--;
            model_join(model.line);
        }
    }
    else if (r == 9)
    {
        edit_buffer_delete(&buffer);
        if (model.column < model.lengths[model.line])
        {
            memmove(model.lines[model.line] + model.column, model.lines[model.line] + model.column + 1,
                    model.lengths[model.line] - model.column - 1);
            model.lengths[model.line]--;
            model.modified = 1;
        }
        else if (model.line < model.count - 1)
        {
            model_join(model.line);
        }
    }
    else
    {
        enum edit_move move = (enum edit_move)(r - 10) % 8;
        edit_buffer_move(&buffer, move, rows);
        switch (move)
        {
        case EDIT_MOVE_LEFT:
            if (model.column > 0)
            {
                model.column--;
            }
            else if (model.line > 0)
            {
                model.line--;
                model.column = model.lengths[model.line];
            }
            break;
        case EDIT_MOVE_RIGHT:
            if (model.column < model.lengths[model.line])
            {
                model.column++;
            }
            else if (model.line < model.count - 1)
            {
                model.line++;
                model.column = 0;
            }
            break;
        case EDIT_MOVE_UP:
            model_vertical(-1);
            vertical = 1;
            break;
        case EDIT_MOVE_DOWN:
            model_vertical(1);
            vertical = 1;
            break;
        case EDIT_MOVE_PAGE_UP:
            model_vertical(-rows);
            vertical = 1;
            break;
        case EDIT_MOVE_PAGE_DOWN:
            model_vertical(rows);
            vertical = 1;
            break;
        case EDIT_MOVE_HOME:
            model.column = 0;
            break;
        case EDIT_MOVE_END:
            model.column = model.lengths[model.line];
            break;
        }
    }
    if (!vertical)
    {
        model.goal = -1;
    }
}

// Starts both on the same random text of about <size> bytes.
static void random_start(int size)
{
    static char text[EDIT_BUFFER_SIZE];
    for (int i = 0; i < size; i++)
    {
        unsigned int r = next_random() % 12;
        text[i] = r == 0 ? '\n' : (char)('a' + r);
    }
    edit_buffer_init(&buffer);
    edit_buffer_load(&buffer, text, size);
    model_set(text, size);
}

static void part_model(void)
{
    static char want[EDIT_BUFFER_SIZE + 2];
    for (int run = 0; run < 60; run++)
    {
        // Every tenth run starts a few bytes under the limit
        random_start(run % 10 == 9 ? EDIT_BUFFER_SIZE - 3 : (int)(next_random() % 300));
        int rows = 1 + (int)(next_random() % 30);
        for (int step = 0; step < 1500; step++)
        {
            random_key(rows);
            int line, column;
            edit_buffer_position(&buffer, &line, &column);
            int n = save_all(&buffer);
            int m = model_save(want);
            expect(n == m && memcmp(saved, want, n) == 0, "the saved text is the model's");
            expect(line == model.line && column == model.column, "the cursor is the model's");
            expect(buffer.modified == model.modified, "the modified flag is the model's");
            if (failed)
            {
                printf("  (run %d step %d: buffer %d:%d, model %d:%d)\n", run, step, line, column, model.line, model.column);
                part_end("model");
                return;
            }
        }
    }
    part_end("model");
}

static void part_view(void)
{
    static char cells[16 * 16], want[16 * 16];
    for (int run = 0; run < 200; run++)
    {
        random_start((int)(next_random() % 200));
        int rows = 1 + (int)(next_random() % 6), columns = 1 + (int)(next_random() % 9);
        for (int step = 0; step < 300; step++)
        {
            random_key(rows);
            edit_buffer_scroll(&buffer, rows, columns);
            if (model.line < model.top)
            {
                model.top = model.line;
            }
            if (model.line >= model.top + rows)
            {
                model.top = model.line - rows + 1;
            }
            if (model.column < model.left)
            {
                model.left = model.column;
            }
            if (model.column >= model.left + columns)
            {
                model.left = model.column - columns + 1;
            }
            expect(buffer.top == model.top && buffer.left == model.left, "the view moves as little as it must");
            expect(buffer.top <= model.line && model.line < buffer.top + rows && buffer.left <= model.column &&
                       model.column < buffer.left + columns,
                   "the cursor is in the view");
            edit_buffer_render(&buffer, cells, rows, columns);
            for (int row = 0; row < rows; row++)
            {
                for (int column = 0; column < columns; column++)
                {
                    int line = model.top + row, at = model.left + column;
                    char c = line < model.count && at < model.lengths[line] ? model.lines[line][at] : ' ';
                    want[row * columns + column] = (c >= ' ' && c <= '~') ? c : '?';
                }
            }
            expect(memcmp(cells, want, rows * columns) == 0, "the cells are the model's lines in the view");
            if (failed)
            {
                printf("  (run %d step %d)\n", run, step);
                part_end("view");
                return;
            }
        }
    }
    // Bytes outside ' '..'~' show as '?'
    fresh("a\tb\x01\xff~");
    edit_buffer_scroll(&buffer, 1, 8);
    edit_buffer_render(&buffer, cells, 1, 8);
    expect(memcmp(cells, "a?b??~  ", 8) == 0, "control bytes and bytes above '~' show as '?'");
    part_end("view");
}

// A page like edit.c draws, small: 3 text rows of 6 cells and a status row of 5 with line:column
#define VIEW_ROWS 4
#define VIEW_COLUMNS 6

static void view_page(char *page)
{
    edit_buffer_scroll(&buffer, VIEW_ROWS - 1, VIEW_COLUMNS);
    edit_buffer_render(&buffer, page, VIEW_ROWS - 1, VIEW_COLUMNS);
    int line, column;
    edit_buffer_position(&buffer, &line, &column);
    char *status = page + (VIEW_ROWS - 1) * VIEW_COLUMNS;
    memset(status, ' ', VIEW_COLUMNS - 1);
    status[0] = '0' + line % 10;
    status[1] = ':';
    status[2] = '0' + column % 10;
}

static void part_rows(void)
{
    static const struct
    {
        const char *name, *text;
        int downs; // Down presses before the first page
        int move;  // then this key (-1: none), or typing <type>
        char type;
        const char *want;
    } cases[] = {
        {"no key: no row", "ab\ncd", 0, -1, 0, "0000"},
        {"Right inside the page: the status row", "ab\ncd", 0, EDIT_MOVE_RIGHT, 0, "0001"},
        {"Down inside the page: the status row", "ab\ncd", 0, EDIT_MOVE_DOWN, 0, "0001"},
        {"typing: its line and the status row", "ab\ncd", 1, -1, 'x', "0101"},
        {"Down past the last row scrolls: every row", "1\n2\n3\n4\n5", 2, EDIT_MOVE_DOWN, 0, "1111"},
    };
    char before[VIEW_ROWS * VIEW_COLUMNS], after[VIEW_ROWS * VIEW_COLUMNS];
    unsigned char changed[VIEW_ROWS];
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        fresh(cases[i].text);
        for (int d = 0; d < cases[i].downs; d++)
        {
            key(EDIT_MOVE_DOWN);
        }
        view_page(before);
        if (cases[i].move >= 0)
        {
            key(cases[i].move);
        }
        if (cases[i].type)
        {
            edit_buffer_insert(&buffer, &cases[i].type, 1);
        }
        view_page(after);
        int count = edit_view_changed_rows(before, after, VIEW_ROWS, VIEW_COLUMNS, VIEW_COLUMNS - 1, changed);
        int want_count = 0, same = 1;
        for (int row = 0; row < VIEW_ROWS; row++)
        {
            want_count += cases[i].want[row] == '1';
            same &= changed[row] == (cases[i].want[row] == '1');
        }
        expect(same && count == want_count, cases[i].name);
    }
    // The cell after the last row's cells (the bottom right one) is never compared
    memset(before, ' ', sizeof(before));
    memset(after, ' ', sizeof(after));
    after[VIEW_ROWS * VIEW_COLUMNS - 1] = 'x';
    expect(edit_view_changed_rows(before, after, VIEW_ROWS, VIEW_COLUMNS, VIEW_COLUMNS - 1, changed) == 0,
           "the bottom right cell is not part of the page");
    part_end("rows");
}

int main(void)
{
    part_edges();
    part_limit();
    part_crlf();
    part_roundtrip();
    part_model();
    part_view();
    part_rows();
    return total_failed ? 1 : 0;
}
