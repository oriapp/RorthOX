#include "rorthox.h"
#include "stdio.h"
#include "stdlib.h"
#include "tap.h"
#include "worm_game.h"

// The page: the field in a border (rows 0 to WORM_HEIGHT + 1), then the status row
#define WORM_STATUS_ROW (WORM_HEIGHT + 2)
// The cells a full draw writes: every cell but the bottom right one, which would scroll the page
#define WORM_PAGE_CELLS (RORTHOX_CONSOLE_ROWS * RORTHOX_CONSOLE_COLUMNS - 1)
// Print copies at most this many bytes before the NUL (syscall 1)
#define WORM_PRINT_MAX 1023
// One step every this many milliseconds, and how long the end of a game stays on the screen
#define WORM_STEP_MS 100
#define WORM_OVER_MS 1500

_Static_assert(WORM_WIDTH + 2 == RORTHOX_CONSOLE_COLUMNS, "the field and its border fill a row");
_Static_assert(WORM_STATUS_ROW < RORTHOX_CONSOLE_ROWS, "the status row is on the page");

static struct worm_game game;
static char page[WORM_PAGE_CELLS + 1];
// The screen cursor, as a cell number: only the game writes to the page while it runs
static int screen_cell;

// The screen cell of the field's cell <point>
static int worm_screen_cell(struct worm_point point)
{
    return (point.y + 1) * RORTHOX_CONSOLE_COLUMNS + point.x + 1;
}

// Writes <c> to the screen cell <cell>.
static void worm_put(int cell, char c)
{
    rorthox_terminal_move_cursor(cell - screen_cell);
    rorthox_putchar(c);
    screen_cell = cell + 1;
}

// Writes the status row: the score and the keys, or <end> once the game is over.
static void worm_status(const char *end)
{
    char row[RORTHOX_CONSOLE_COLUMNS];
    int at = 0;
    const char *parts[] = {"score ", itoa(game.score), "  ", end ? end : "arrows or WASD steer, q quits"};
    for (int i = 0; i < 4; i++)
    {
        for (const char *p = parts[i]; *p && at < RORTHOX_CONSOLE_COLUMNS - 1; p++)
        {
            row[at++] = *p;
        }
    }
    while (at < RORTHOX_CONSOLE_COLUMNS - 1)
    {
        row[at++] = ' ';
    }
    row[at] = 0;
    rorthox_terminal_move_cursor(WORM_STATUS_ROW * RORTHOX_CONSOLE_COLUMNS - screen_cell);
    print(row);
    screen_cell = WORM_STATUS_ROW * RORTHOX_CONSOLE_COLUMNS + at;
}

// Draws the whole page from the top left: the border, the worm, the food and the status row.
static void worm_draw(void)
{
    for (int cell = 0; cell < WORM_PAGE_CELLS; cell++)
    {
        int row = cell / RORTHOX_CONSOLE_COLUMNS, column = cell % RORTHOX_CONSOLE_COLUMNS;
        bool edge_row = row == 0 || row == WORM_HEIGHT + 1, edge_column = column == 0 || column == WORM_WIDTH + 1;
        if (row > WORM_HEIGHT + 1)
        {
            page[cell] = ' ';
        }
        else if (edge_row)
        {
            page[cell] = edge_column ? '+' : '-';
        }
        else
        {
            page[cell] = edge_column ? '|' : ' ';
        }
    }
    for (int i = 0; i < game.length; i++)
    {
        page[worm_screen_cell(worm_game_cell(&game, i))] = i == 0 ? '@' : 'o';
    }
    if (game.has_food)
    {
        page[worm_screen_cell(game.food)] = '*';
    }
    rorthox_terminal_move_cursor(-screen_cell);
    for (int at = 0; at < WORM_PAGE_CELLS; at += WORM_PRINT_MAX)
    {
        int end = at + WORM_PRINT_MAX < WORM_PAGE_CELLS ? at + WORM_PRINT_MAX : WORM_PAGE_CELLS;
        char kept = page[end];
        page[end] = 0;
        print(page + at);
        page[end] = kept;
    }
    screen_cell = WORM_PAGE_CELLS;
    worm_status(NULL);
}

// Draws what a step that moved the worm changed: the cell it left, the old and the new head, new food.
static void worm_draw_step(enum worm_event event)
{
    if (game.has_freed)
    {
        worm_put(worm_screen_cell(game.freed), ' ');
    }
    worm_put(worm_screen_cell(worm_game_cell(&game, 1)), 'o');
    worm_put(worm_screen_cell(worm_game_cell(&game, 0)), '@');
    if (event == WORM_ATE)
    {
        worm_put(worm_screen_cell(game.food), '*');
        worm_status(NULL);
    }
}

// Reads the keys typed since the last step: turns, or true for q.
static bool worm_keys(void)
{
    int key;
    while ((key = rorthox_getkey()) != 0)
    {
        switch (key)
        {
        case 'q':
        case 'Q':
            return true;
        case RORTHOX_KEY_UP:
        case 'w':
        case 'W':
            worm_game_turn(&game, WORM_UP);
            break;
        case RORTHOX_KEY_DOWN:
        case 's':
        case 'S':
            worm_game_turn(&game, WORM_DOWN);
            break;
        case RORTHOX_KEY_LEFT:
        case 'a':
        case 'A':
            worm_game_turn(&game, WORM_LEFT);
            break;
        case RORTHOX_KEY_RIGHT:
        case 'd':
        case 'D':
            worm_game_turn(&game, WORM_RIGHT);
            break;
        default:
            break;
        }
    }
    return false;
}

// worm: steer the worm to the food; the walls and its own body end the game, q quits. With no keys the
// worm goes straight into the right wall, so a game always ends. Returns 0.
int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1)
    {
        print("usage: worm\n");
        return -EINVARG;
    }
    worm_game_init(&game, rorthox_get_ticks());
    rorthox_clear_screen();
    screen_cell = 0;
    worm_draw();
    tap_ready("worm");

    int steps = 0;
    const char *end = "quit";
    while (true)
    {
        sleep(WORM_STEP_MS);
        if (worm_keys())
        {
            break;
        }
        enum worm_event event = worm_game_step(&game);
        if (game.over && event != WORM_FILLED)
        {
            end = event == WORM_HIT_WALL ? "wall" : "self";
            break;
        }
        steps++;
        worm_draw_step(event);
        if (game.over)
        {
            end = "filled";
            break;
        }
    }
    if (game.over)
    {
        worm_status("game over");
        sleep(WORM_OVER_MS);
    }
    tap_note_string("worm", steps, end);
    rorthox_clear_screen();
    printf("worm: score %i\n", game.score);
    return 0;
}
