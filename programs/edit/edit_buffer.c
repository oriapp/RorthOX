#include "edit_buffer.h"
#include "../../include/rorthox/status.h"

// The start of the line <point> is on
static int edit_line_start(const struct edit_buffer *buffer, int point)
{
    while (point > 0 && buffer->text[point - 1] != '\n')
    {
        point--;
    }
    return point;
}

// The end of the line <point> is on: its '\n' or the end of the text
static int edit_line_end(const struct edit_buffer *buffer, int point)
{
    while (point < buffer->length && buffer->text[point] != '\n')
    {
        point++;
    }
    return point;
}

// Removes the byte at <at>
static void edit_remove(struct edit_buffer *buffer, int at)
{
    for (int i = at; i < buffer->length - 1; i++)
    {
        buffer->text[i] = buffer->text[i + 1];
    }
    buffer->length--;
    buffer->modified = true;
}

void edit_buffer_init(struct edit_buffer *buffer)
{
    buffer->length = 0;
    buffer->point = 0;
    buffer->goal = -1;
    buffer->top = 0;
    buffer->left = 0;
    buffer->modified = false;
}

int edit_buffer_load(struct edit_buffer *buffer, const char *data, int size)
{
    int kept = 0;
    for (int i = 0; i < size; i++)
    {
        kept += data[i] != '\r';
    }
    if (kept > EDIT_BUFFER_SIZE - buffer->length)
    {
        return -EFBIG;
    }
    for (int i = 0; i < size; i++)
    {
        if (data[i] != '\r')
        {
            buffer->text[buffer->length++] = data[i];
        }
    }
    return 0;
}

int edit_buffer_save(const struct edit_buffer *buffer, int offset, char *out, int size)
{
    int total = buffer->length;
    if (total > 0 && buffer->text[total - 1] != '\n')
    {
        total++;
    }
    int count = 0;
    while (offset >= 0 && count < size && offset + count < total)
    {
        int at = offset + count;
        out[count++] = at < buffer->length ? buffer->text[at] : '\n';
    }
    return count;
}

int edit_buffer_insert(struct edit_buffer *buffer, const char *bytes, int size)
{
    if (size <= 0)
    {
        return 0;
    }
    buffer->goal = -1;
    if (size > EDIT_BUFFER_SIZE - buffer->length)
    {
        return -EFBIG;
    }
    for (int i = buffer->length - 1; i >= buffer->point; i--)
    {
        buffer->text[i + size] = buffer->text[i];
    }
    for (int i = 0; i < size; i++)
    {
        buffer->text[buffer->point + i] = bytes[i];
    }
    buffer->length += size;
    buffer->point += size;
    buffer->modified = true;
    return 0;
}

void edit_buffer_backspace(struct edit_buffer *buffer)
{
    buffer->goal = -1;
    if (buffer->point == 0)
    {
        return;
    }
    buffer->point--;
    edit_remove(buffer, buffer->point);
}

void edit_buffer_delete(struct edit_buffer *buffer)
{
    buffer->goal = -1;
    if (buffer->point == buffer->length)
    {
        return;
    }
    edit_remove(buffer, buffer->point);
}

// Moves the cursor <lines> lines up (negative) or down, as far as there are lines, to the goal column.
static void edit_move_lines(struct edit_buffer *buffer, int lines)
{
    int start = edit_line_start(buffer, buffer->point);
    if (buffer->goal < 0)
    {
        buffer->goal = buffer->point - start;
    }
    for (; lines < 0 && start > 0; lines++)
    {
        start = edit_line_start(buffer, start - 1);
    }
    for (; lines > 0; lines--)
    {
        int end = edit_line_end(buffer, start);
        if (end == buffer->length)
        {
            break;
        }
        start = end + 1;
    }
    int length = edit_line_end(buffer, start) - start;
    buffer->point = start + (buffer->goal < length ? buffer->goal : length);
}

void edit_buffer_move(struct edit_buffer *buffer, enum edit_move move, int rows)
{
    switch (move)
    {
    case EDIT_MOVE_UP:
        edit_move_lines(buffer, -1);
        return;
    case EDIT_MOVE_DOWN:
        edit_move_lines(buffer, 1);
        return;
    case EDIT_MOVE_PAGE_UP:
        edit_move_lines(buffer, -rows);
        return;
    case EDIT_MOVE_PAGE_DOWN:
        edit_move_lines(buffer, rows);
        return;
    case EDIT_MOVE_LEFT:
        if (buffer->point > 0)
        {
            buffer->point--;
        }
        break;
    case EDIT_MOVE_RIGHT:
        if (buffer->point < buffer->length)
        {
            buffer->point++;
        }
        break;
    case EDIT_MOVE_HOME:
        buffer->point = edit_line_start(buffer, buffer->point);
        break;
    case EDIT_MOVE_END:
        buffer->point = edit_line_end(buffer, buffer->point);
        break;
    }
    buffer->goal = -1;
}

void edit_buffer_position(const struct edit_buffer *buffer, int *line, int *column)
{
    int lines = 0;
    for (int i = 0; i < buffer->point; i++)
    {
        lines += buffer->text[i] == '\n';
    }
    *line = lines;
    *column = buffer->point - edit_line_start(buffer, buffer->point);
}

void edit_buffer_scroll(struct edit_buffer *buffer, int rows, int columns)
{
    int line, column;
    edit_buffer_position(buffer, &line, &column);
    if (line < buffer->top)
    {
        buffer->top = line;
    }
    else if (rows > 0 && line >= buffer->top + rows)
    {
        buffer->top = line - rows + 1;
    }
    if (column < buffer->left)
    {
        buffer->left = column;
    }
    else if (columns > 0 && column >= buffer->left + columns)
    {
        buffer->left = column - columns + 1;
    }
}

void edit_buffer_render(const struct edit_buffer *buffer, char *cells, int rows, int columns)
{
    // The start of the top line, or -1 when the text has fewer lines
    int start = 0;
    for (int line = 0; line < buffer->top && start >= 0; line++)
    {
        int end = edit_line_end(buffer, start);
        start = end < buffer->length ? end + 1 : -1;
    }
    for (int row = 0; row < rows; row++)
    {
        int end = start >= 0 ? edit_line_end(buffer, start) : -1;
        for (int column = 0; column < columns; column++)
        {
            int at = start + buffer->left + column;
            char c = ' ';
            if (start >= 0 && at < end)
            {
                c = buffer->text[at];
                if (c < ' ' || c > '~')
                {
                    c = '?';
                }
            }
            cells[row * columns + column] = c;
        }
        if (start >= 0)
        {
            start = end < buffer->length ? end + 1 : -1;
        }
    }
}
