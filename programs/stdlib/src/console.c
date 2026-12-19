#include "rorthox.h"

int rorthox_clear_screen(void)
{
    // From row r, 2 * ROWS - 1 newlines reach the last row and then scroll every row off the page, whatever
    // r is, and leave the cursor at the start of the last row. Output another task prints before the cursor
    // move below can land the cursor elsewhere: the caller owns the console.
    char newlines[2 * RORTHOX_CONSOLE_ROWS];
    for (int i = 0; i < 2 * RORTHOX_CONSOLE_ROWS - 1; i++)
    {
        newlines[i] = '\n';
    }
    newlines[2 * RORTHOX_CONSOLE_ROWS - 1] = 0;
    print(newlines);
    return rorthox_terminal_move_cursor(-(RORTHOX_CONSOLE_ROWS - 1) * RORTHOX_CONSOLE_COLUMNS);
}
