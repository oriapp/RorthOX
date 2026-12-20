#ifndef WORM_GAME_H
#define WORM_GAME_H

#include <stdbool.h>
#include <stdint.h>

// The rules of the worm game (programs/worm/worm.c). Uses no library code and no syscalls, so a host
// check can compile it as it is.

// The field inside the border, in cells
#define WORM_WIDTH 78
#define WORM_HEIGHT 22
#define WORM_CELLS (WORM_WIDTH * WORM_HEIGHT)
// The worm at the start: this long, its head at (WORM_START_X, WORM_HEIGHT / 2), going right
#define WORM_START_LENGTH 4
#define WORM_START_X 5

enum worm_direction
{
    WORM_UP,
    WORM_DOWN,
    WORM_LEFT,
    WORM_RIGHT,
};

// What a step did. The last three end the game.
enum worm_event
{
    WORM_MOVED,
    WORM_ATE,
    WORM_HIT_WALL,
    WORM_HIT_SELF,
    WORM_FILLED,
};

struct worm_point
{
    int x;
    int y;
};

// One game. The body is a ring of cells: body[head] is the head, the length cells before it (wrapping)
// are the rest, the tail last. occupied marks the body's cells on the field.
struct worm_game
{
    struct worm_point body[WORM_CELLS];
    int head;
    int length;
    bool occupied[WORM_HEIGHT][WORM_WIDTH];
    // The direction of the last step, and the one the next step takes
    enum worm_direction moved;
    enum worm_direction next;
    // Where the food is; none once the worm fills the field
    struct worm_point food;
    bool has_food;
    // The cell the last step left (the old tail), if it left one
    struct worm_point freed;
    bool has_freed;
    // Food eaten so far
    int score;
    // The game is over after the event of its last step
    bool over;
    enum worm_event event;
    uint32_t random;
};

// Starts a game; <seed> picks where the food goes (any value, 0 too).
void worm_game_init(struct worm_game *game, uint32_t seed);
// The next step goes in <direction>, unless that is straight back the way the last step went (ignored).
// The last call before a step wins.
void worm_game_turn(struct worm_game *game, enum worm_direction direction);
// Moves the head one cell. Into the wall or the body (except the tail cell it leaves in the same step)
// the game ends and nothing moves. Onto the food the worm grows by one cell (its tail stays) and new
// food goes on a free cell. A game that is over stays over and returns its last event again.
enum worm_event worm_game_step(struct worm_game *game);
// The cell <index> places from the head (0 is the head, length - 1 the tail).
struct worm_point worm_game_cell(const struct worm_game *game, int index);

#endif // !WORM_GAME_H
