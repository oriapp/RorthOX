/*
 * Host check for scripts/tests/worm-game.sh: the real programs/worm/worm_game.c (the rules of the
 * `worm` game), built on its own with the host C compiler.
 *
 * The reference is a model written here that keeps the worm as a list of cells from the head to
 * the tail and finds collisions by searching that list; it shares no code with the game, which keeps
 * a ring of cells and a map of the field.
 *
 * Parts:
 *   moves    the start, a step in each direction, the tail following the head
 *   reverse  a turn straight back is ignored, also as the second turn before one step
 *   growth   food in front: the worm grows by one, its tail stays, the score counts, new food
 *   wall     each of the four walls ends the game at the last cell inside; a step after the end
 *            changes nothing
 *   self     a worm of five running into itself ends the game; a worm of four may take the cell its
 *            tail leaves
 *   food     food never on the worm, for many seeds; the seeds spread it over the field
 *   model    10,000 seeded steps (turns towards the food, at random and straight back) against the
 *            model: every event, cell, freed cell, score and food position
 *
 * Prints "  <part>: <n> checks, <failed> failed" per part.
 */
#include <stdio.h>
#include <string.h>

#include "worm_game.h"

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

static unsigned int seed = 4242;

static unsigned int next_random(void)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7fff;
}

static struct worm_game game;

// The row the worm starts on, and how many seeds the food part tries (about 2.3 per cell)
#define START_Y (WORM_HEIGHT / 2)
#define FOOD_SEEDS (WORM_CELLS * 7 / 3)

// The model: cells[0] is the head, cells[length - 1] the tail.
struct model
{
    struct worm_point cells[WORM_CELLS];
    int length;
    int dx, dy;
    int next_dx, next_dy;
    int score;
};
static struct model model;

static void model_init(void)
{
    model.length = WORM_START_LENGTH;
    for (int i = 0; i < model.length; i++)
    {
        model.cells[i].x = WORM_START_X - i;
        model.cells[i].y = START_Y;
    }
    model.dx = model.next_dx = 1;
    model.dy = model.next_dy = 0;
    model.score = 0;
}

static void direction_delta(enum worm_direction d, int *dx, int *dy)
{
    *dx = 0;
    *dy = 0;
    if (d == WORM_LEFT || d == WORM_RIGHT)
    {
        *dx = d == WORM_LEFT ? -1 : 1;
    }
    else
    {
        *dy = d == WORM_UP ? -1 : 1;
    }
}

static void model_turn(enum worm_direction d)
{
    int dx, dy;
    direction_delta(d, &dx, &dy);
    if (dx == -model.dx && dy == -model.dy)
    {
        return;
    }
    model.next_dx = dx;
    model.next_dy = dy;
}

static int model_has(struct worm_point p, int count)
{
    for (int i = 0; i < count; i++)
    {
        if (model.cells[i].x == p.x && model.cells[i].y == p.y)
        {
            return 1;
        }
    }
    return 0;
}

// One step with the food at <food> (or none); <freed> gets the cell the tail left.
static enum worm_event model_step(int has_food, struct worm_point food, struct worm_point *freed)
{
    struct worm_point to = {model.cells[0].x + model.next_dx, model.cells[0].y + model.next_dy};
    if (to.x < 0 || to.y < 0 || to.x >= WORM_WIDTH || to.y >= WORM_HEIGHT)
    {
        return WORM_HIT_WALL;
    }
    int ate = has_food && to.x == food.x && to.y == food.y;
    if (model_has(to, ate ? model.length : model.length - 1))
    {
        return WORM_HIT_SELF;
    }
    *freed = model.cells[model.length - 1];
    memmove(&model.cells[1], &model.cells[0], (size_t)model.length * sizeof(model.cells[0]));
    model.cells[0] = to;
    if (ate)
    {
        model.length++;
        model.score++;
    }
    model.dx = model.next_dx;
    model.dy = model.next_dy;
    return ate ? (model.length == WORM_CELLS ? WORM_FILLED : WORM_ATE) : WORM_MOVED;
}

// The game's worm is the model's, cell by cell, and the food is inside the field and off the worm.
static int same_as_model(void)
{
    if (game.length != model.length || game.score != model.score)
    {
        return 0;
    }
    for (int i = 0; i < model.length; i++)
    {
        struct worm_point p = worm_game_cell(&game, i);
        if (p.x != model.cells[i].x || p.y != model.cells[i].y)
        {
            return 0;
        }
    }
    return 1;
}

static int food_ok(void)
{
    return game.has_food == (model.length < WORM_CELLS) &&
           (!game.has_food || (game.food.x >= 0 && game.food.x < WORM_WIDTH && game.food.y >= 0 && game.food.y < WORM_HEIGHT &&
                               !model_has(game.food, model.length)));
}

static void start(unsigned int s)
{
    worm_game_init(&game, s);
    model_init();
}

static void turn(enum worm_direction d)
{
    worm_game_turn(&game, d);
    model_turn(d);
}

// A step of both; returns the game's event after checking it against the model's.
static enum worm_event step(void)
{
    struct worm_point freed = {-1, -1};
    enum worm_event want = model_step(game.has_food, game.food, &freed);
    enum worm_event got = worm_game_step(&game);
    expect(got == want, "the event is the model's");
    expect(same_as_model(), "the worm is the model's");
    expect(food_ok(), "the food is in the field and off the worm");
    if (got == WORM_MOVED)
    {
        expect(game.has_freed && game.freed.x == freed.x && game.freed.y == freed.y, "the freed cell is the old tail");
    }
    return got;
}

// Puts the food right in front of the head.
static void food_ahead(int dx, int dy)
{
    struct worm_point head = worm_game_cell(&game, 0);
    game.food.x = head.x + dx;
    game.food.y = head.y + dy;
    game.has_food = 1;
}

// Puts the food in the top left corner, out of the way of the cases that don't eat.
static void food_away(void)
{
    game.food.x = 0;
    game.food.y = 0;
    game.has_food = 1;
}

static void part_moves(void)
{
    start(1);
    expect(same_as_model(), "the start: the start cells, going right");
    expect(!game.over && game.score == 0, "the start: not over, score 0");
    food_away();
    expect(step() == WORM_MOVED, "a step right");
    struct worm_point head = worm_game_cell(&game, 0);
    expect(head.x == WORM_START_X + 1 && head.y == START_Y, "the head is one cell right");
    turn(WORM_UP);
    step();
    turn(WORM_LEFT);
    step();
    turn(WORM_DOWN);
    step();
    head = worm_game_cell(&game, 0);
    expect(head.x == WORM_START_X && head.y == START_Y && game.length == WORM_START_LENGTH, "up, left, down: back next to the start, same length");
    part_end("moves");
}

static void part_reverse(void)
{
    start(2);
    food_away();
    turn(WORM_LEFT);
    expect(step() == WORM_MOVED && worm_game_cell(&game, 0).x == WORM_START_X + 1, "left while going right is ignored");
    turn(WORM_UP);
    turn(WORM_LEFT);
    step();
    struct worm_point head = worm_game_cell(&game, 0);
    expect(head.x == WORM_START_X + 1 && head.y == START_Y - 1, "up then left before one step: left is ignored, up goes");
    turn(WORM_DOWN);
    step();
    expect(worm_game_cell(&game, 0).y == START_Y - 2, "down while going up is ignored");
    turn(WORM_RIGHT);
    turn(WORM_LEFT);
    step();
    expect(worm_game_cell(&game, 0).x == WORM_START_X, "right then left before one step: the last turn wins");
    part_end("reverse");
}

static void part_growth(void)
{
    start(3);
    struct worm_point tail = worm_game_cell(&game, WORM_START_LENGTH - 1);
    food_ahead(1, 0);
    expect(step() == WORM_ATE, "food ahead is eaten");
    expect(game.length == WORM_START_LENGTH + 1 && game.score == 1, "the worm is one longer and the score is 1");
    struct worm_point new_tail = worm_game_cell(&game, WORM_START_LENGTH);
    expect(new_tail.x == tail.x && new_tail.y == tail.y, "the tail stayed");
    expect(!game.has_freed, "no cell was freed");
    for (int i = 0; i < 5; i++)
    {
        food_ahead(1, 0);
        step();
    }
    expect(game.length == WORM_START_LENGTH + 6 && game.score == 6, "six meals: six longer, score 6");
    food_away();
    expect(step() == WORM_MOVED && game.length == WORM_START_LENGTH + 6, "without food the length stays");
    part_end("growth");
}

static void part_wall(void)
{
    static const struct
    {
        enum worm_direction first, then;
        int steps;
        const char *what;
    } walls[] = {
        {WORM_RIGHT, WORM_RIGHT, WORM_WIDTH - 1 - WORM_START_X, "the right wall, after the last column"},
        {WORM_UP, WORM_UP, START_Y, "the top wall, after row 0"},
        {WORM_DOWN, WORM_DOWN, WORM_HEIGHT - 1 - START_Y, "the bottom wall, after the last row"},
        {WORM_UP, WORM_LEFT, 1 + WORM_START_X, "the left wall, after one step up and column 0"},
    };
    for (int w = 0; w < 4; w++)
    {
        start(4 + w);
        turn(walls[w].first);
        int n = 0;
        enum worm_event e;
        while ((e = step()) != WORM_HIT_WALL && n < 200)
        {
            n++;
            turn(walls[w].then);
        }
        expect(e == WORM_HIT_WALL && game.over && n == walls[w].steps, walls[w].what);
        struct worm_point head = worm_game_cell(&game, 0);
        int length = game.length;
        expect(worm_game_step(&game) == WORM_HIT_WALL, "a step after the end gives the same event");
        struct worm_point after = worm_game_cell(&game, 0);
        expect(after.x == head.x && after.y == head.y && game.length == length, "and moves nothing");
    }
    part_end("wall");
}

static void part_self(void)
{
    // Five long: right (eating), down, left, up runs into its own body
    start(8);
    food_ahead(1, 0);
    step();
    food_away();
    turn(WORM_DOWN);
    step();
    turn(WORM_LEFT);
    step();
    turn(WORM_UP);
    struct worm_point head = worm_game_cell(&game, 0);
    expect(step() == WORM_HIT_SELF && game.over, "a worm of five turning back into itself ends the game");
    struct worm_point after = worm_game_cell(&game, 0);
    expect(after.x == head.x && after.y == head.y && game.length == WORM_START_LENGTH + 1, "the worm didn't move");
    expect(worm_game_step(&game) == WORM_HIT_SELF, "a step after the end gives the same event");

    // Four long: the same square takes the cell the tail leaves, round and round
    _Static_assert(WORM_START_LENGTH == 4, "the tail-chase case needs a worm that starts four long");
    start(9);
    food_away();
    enum worm_direction square[] = {WORM_DOWN, WORM_LEFT, WORM_UP, WORM_RIGHT};
    int moved = 1;
    for (int i = 0; i < 12; i++)
    {
        turn(square[i % 4]);
        moved &= step() == WORM_MOVED;
    }
    expect(moved && !game.over, "a worm of four chases its tail round a square");
    part_end("self");
}

static void part_food(void)
{
    static unsigned char seen[WORM_HEIGHT][WORM_WIDTH];
    int distinct = 0, on_worm = 0;
    for (unsigned int s = 0; s < FOOD_SEEDS; s++)
    {
        start(s * 2654435761u);
        if (!food_ok())
        {
            on_worm++;
        }
        if (!seen[game.food.y][game.food.x]++)
        {
            distinct++;
        }
    }
    expect(on_worm == 0, "the seeds never put the food on the worm");
    expect(distinct > WORM_CELLS * 3 / 5, "the seeds put the food on more than 3/5 of the cells");
    // Many meals in one game: each new food is off the worm
    start(77);
    int ok = 1;
    for (int i = 0; i < 60 && !game.over; i++)
    {
        turn(i % 20 == 19 ? (i / 20 % 2 ? WORM_DOWN : WORM_UP) : WORM_RIGHT);
        int x = model.cells[0].x + model.next_dx, y = model.cells[0].y + model.next_dy;
        if (x < 0 || y < 0 || x >= WORM_WIDTH || y >= WORM_HEIGHT)
        {
            break;
        }
        food_ahead(model.next_dx, model.next_dy);
        if (step() != WORM_ATE)
        {
            break;
        }
        ok &= food_ok();
    }
    expect(ok && game.score >= 20, "twenty meals and more: each new food is off the worm");
    part_end("food");
}

// The direction from the head towards the food, along the longer distance.
static enum worm_direction towards_food(void)
{
    struct worm_point head = worm_game_cell(&game, 0);
    int dx = game.food.x - head.x, dy = game.food.y - head.y;
    if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy))
    {
        return dx < 0 ? WORM_LEFT : WORM_RIGHT;
    }
    return dy < 0 ? WORM_UP : WORM_DOWN;
}

// The model's next step in <d> would be taken and wouldn't end the game.
static int model_safe(enum worm_direction d)
{
    int dx, dy;
    direction_delta(d, &dx, &dy);
    struct worm_point to = {model.cells[0].x + dx, model.cells[0].y + dy};
    return !(dx == -model.dx && dy == -model.dy) && to.x >= 0 && to.y >= 0 && to.x < WORM_WIDTH && to.y < WORM_HEIGHT &&
           !model_has(to, model.length - 1);
}

static void part_model(void)
{
    int events[WORM_FILLED + 1] = {0};
    int longest = 0, steps = 0, games = 0;
    while (steps < 10000)
    {
        start(next_random() * 65536u + next_random());
        games++;
        while (!game.over && steps < 10000)
        {
            // Mostly a safe turn, towards the food when that is safe, so the worm gets long; now and then
            // any turns, straight back and into walls or the body too
            int r = next_random() % 100;
            if (r < 4)
            {
                turn((enum worm_direction)(next_random() % 4));
                if (r < 2)
                {
                    turn((enum worm_direction)(next_random() % 4));
                }
            }
            else
            {
                enum worm_direction want = r < 70 && game.has_food ? towards_food()
                                                                   : (enum worm_direction)(next_random() % 4);
                for (int i = 0; i < 4 && !model_safe(want); i++)
                {
                    want = (enum worm_direction)((want + 1) % 4);
                }
                turn(want);
            }
            events[step()]++;
            steps++;
            if (game.length > longest)
            {
                longest = game.length;
            }
            if (failed)
            {
                printf("  (game %d step %d)\n", games, steps);
                part_end("model");
                return;
            }
        }
    }
    printf("  (%d steps, %d games, %d meals, %d walls, %d self, longest %d)\n", steps, games, events[WORM_ATE],
           events[WORM_HIT_WALL], events[WORM_HIT_SELF], longest);
    expect(events[WORM_ATE] > 50 && events[WORM_HIT_WALL] > 0 && events[WORM_HIT_SELF] > 0,
           "the steps ate, hit walls and hit the worm itself");
    part_end("model");
}

int main(void)
{
    part_moves();
    part_reverse();
    part_growth();
    part_wall();
    part_self();
    part_food();
    part_model();
    return total_failed ? 1 : 0;
}
