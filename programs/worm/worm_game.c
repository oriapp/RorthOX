#include "worm_game.h"

// xorshift32 starts from any value but 0
#define WORM_RANDOM_START 0x2545f491u

static uint32_t worm_random(struct worm_game *game)
{
    uint32_t x = game->random;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    game->random = x;
    return x;
}

// Puts the food on a free cell picked at random: the n-th free cell in row order. With no free cell
// left there is no food.
static void worm_place_food(struct worm_game *game)
{
    int free_cells = WORM_CELLS - game->length;
    game->has_food = false;
    if (free_cells <= 0)
    {
        return;
    }
    int n = (int)(worm_random(game) % (uint32_t)free_cells);
    for (int y = 0; y < WORM_HEIGHT; y++)
    {
        for (int x = 0; x < WORM_WIDTH; x++)
        {
            if (game->occupied[y][x])
            {
                continue;
            }
            if (n-- == 0)
            {
                game->food.x = x;
                game->food.y = y;
                game->has_food = true;
                return;
            }
        }
    }
}

void worm_game_init(struct worm_game *game, uint32_t seed)
{
    for (int y = 0; y < WORM_HEIGHT; y++)
    {
        for (int x = 0; x < WORM_WIDTH; x++)
        {
            game->occupied[y][x] = false;
        }
    }
    // The tail first, so the head ends at body[WORM_START_LENGTH - 1]
    for (int i = 0; i < WORM_START_LENGTH; i++)
    {
        game->body[i].x = WORM_START_X - (WORM_START_LENGTH - 1) + i;
        game->body[i].y = WORM_HEIGHT / 2;
        game->occupied[game->body[i].y][game->body[i].x] = true;
    }
    game->head = WORM_START_LENGTH - 1;
    game->length = WORM_START_LENGTH;
    game->moved = WORM_RIGHT;
    game->next = WORM_RIGHT;
    game->has_freed = false;
    game->score = 0;
    game->over = false;
    game->event = WORM_MOVED;
    game->random = seed ? seed : WORM_RANDOM_START;
    worm_place_food(game);
}

// The direction straight back from <direction>
static enum worm_direction worm_reverse(enum worm_direction direction)
{
    switch (direction)
    {
    case WORM_UP:
        return WORM_DOWN;
    case WORM_DOWN:
        return WORM_UP;
    case WORM_LEFT:
        return WORM_RIGHT;
    default:
        return WORM_LEFT;
    }
}

void worm_game_turn(struct worm_game *game, enum worm_direction direction)
{
    if (direction != worm_reverse(game->moved))
    {
        game->next = direction;
    }
}

struct worm_point worm_game_cell(const struct worm_game *game, int index)
{
    return game->body[(game->head - index + WORM_CELLS) % WORM_CELLS];
}

// Ends the game with <event>
static enum worm_event worm_end(struct worm_game *game, enum worm_event event)
{
    game->over = true;
    game->event = event;
    game->has_freed = false;
    return event;
}

enum worm_event worm_game_step(struct worm_game *game)
{
    if (game->over)
    {
        return game->event;
    }
    struct worm_point to = game->body[game->head];
    switch (game->next)
    {
    case WORM_UP:
        to.y--;
        break;
    case WORM_DOWN:
        to.y++;
        break;
    case WORM_LEFT:
        to.x--;
        break;
    default:
        to.x++;
        break;
    }
    if (to.x < 0 || to.x >= WORM_WIDTH || to.y < 0 || to.y >= WORM_HEIGHT)
    {
        return worm_end(game, WORM_HIT_WALL);
    }
    bool ate = game->has_food && to.x == game->food.x && to.y == game->food.y;
    struct worm_point tail = worm_game_cell(game, game->length - 1);
    // The tail leaves its cell in this step unless the worm grows, so the head may take it
    bool tail_leaves = !ate && to.x == tail.x && to.y == tail.y;
    if (game->occupied[to.y][to.x] && !tail_leaves)
    {
        return worm_end(game, WORM_HIT_SELF);
    }

    game->moved = game->next;
    game->has_freed = !ate;
    if (!ate)
    {
        game->freed = tail;
        game->occupied[tail.y][tail.x] = false;
        game->length--;
    }
    game->head = (game->head + 1) % WORM_CELLS;
    game->body[game->head] = to;
    game->occupied[to.y][to.x] = true;
    game->length++;
    if (!ate)
    {
        game->event = WORM_MOVED;
        return WORM_MOVED;
    }
    game->score++;
    worm_place_food(game);
    if (!game->has_food)
    {
        return worm_end(game, WORM_FILLED);
    }
    game->event = WORM_ATE;
    return WORM_ATE;
}
