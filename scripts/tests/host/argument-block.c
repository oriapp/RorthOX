/*
 * Host check for scripts/tests/spawn-blocks.sh: argument_block_parse (kernel/task/args.c), which
 * turns spawn's argument block into the command_argument nodes syscall 7 uses, with the address and
 * undefined-behaviour sanitizers. Every block is passed in a heap buffer of exactly its length and
 * the nodes in an array of exactly <max> entries, so a read or write past either is a sanitizer
 * report.
 *
 *   host-argument-block <seed> <count>
 *
 *  1. table:  fixed blocks with their verdict (docs/processes.md "Starting programs"): 1, 32 and 33
 *             words, words of 1, 511 and 512 bytes, an empty word (first, inside, last), a missing
 *             last NUL, bytes after it, 4096 and 4097 bytes, high and control bytes in a word,
 *             length 0, NULL block or nodes, max 0, and fewer nodes than words.
 *  2. random: <count> random blocks from <seed>, mostly near the rules, with a random max: the
 *             verdict of a model written here from the rules (it shares no code with args.c), and
 *             for a valid block the nodes: word i in node i with its NUL and zeros after it, linked
 *             in order, the last next NULL, and the nodes after the last one not written.
 *
 * Every accepted block also has its nodes checked against the input. Prints
 * "  <part>: <n> checks, <failed> failed" per part.
 */
#include "host.h"
#include "status.h"
#include "config.h"
#include "rorthox/process.h"
#include "task/args.h"

void *malloc(unsigned long size);
void free(void *ptr);
void *memcpy(void *dest, const void *src, unsigned long n);
void *memset(void *s, int c, unsigned long n);
long strtol(const char *s, char **end, int base);

#define WORD_MAX (RORTHOX_COMMAND_ARGUMENT_SIZE - 1)
#define UNTOUCHED 0x5A

static int checks;
static int failed;

static void expect(int ok, const char *part, const char *what, long detail)
{
    checks++;
    if (!ok && ++failed <= 30)
    {
        printf("  FAIL %s: %s (%ld)\n", part, what, detail);
    }
}

static void part_done(const char *part, int checks_before, int failed_before)
{
    printf("  %s: %d checks, %d failed\n", part, checks - checks_before, failed - failed_before);
}

// The rules, read straight from the docs: the verdict and the number of words.
static int model(const unsigned char *bytes, unsigned int length, int max)
{
    if (length < 1 || length > RORTHOX_ARGUMENT_BLOCK_SIZE || max < 1 || bytes[length - 1] != 0)
    {
        return -EINVARG;
    }
    int words = 0;
    unsigned int run = 0;
    for (unsigned int i = 0; i < length; i++)
    {
        if (bytes[i])
        {
            run++;
            continue;
        }
        if (run < 1 || run > WORD_MAX)
        {
            return -EINVARG;
        }
        words++;
        run = 0;
    }
    return words <= max ? words : -EINVARG;
}

// Parses <length> bytes of <bytes> into <max> nodes, both on the heap at exactly their size, and
// checks the result against the model and, when accepted, the nodes against the input.
static void run(const char *part, const char *what, const unsigned char *bytes, unsigned int length, int max)
{
    unsigned char *block = length ? malloc(length) : 0;
    if (length)
    {
        memcpy(block, bytes, length);
    }
    unsigned long size = (unsigned long)(max > 0 ? max : 1) * sizeof(struct command_argument);
    struct command_argument *nodes = malloc(size);
    memset(nodes, UNTOUCHED, size);
    int want = model(bytes, length, max);
    int res = argument_block_parse((const char *)block, length, nodes, max);
    expect(res == want, part, what, res);
    if (res > 0 && res == want)
    {
        unsigned int at = 0;
        int good = 1;
        for (int i = 0; i < res; i++)
        {
            unsigned int n = 0;
            while (bytes[at + n])
            {
                n++;
            }
            for (unsigned int j = 0; j < sizeof(nodes[i].argument); j++)
            {
                good = good && nodes[i].argument[j] == (j < n ? (char)bytes[at + j] : 0);
            }
            good = good && nodes[i].next == (i + 1 < res ? &nodes[i + 1] : 0);
            at += n + 1;
        }
        const unsigned char *rest = (const unsigned char *)&nodes[res];
        for (unsigned long j = 0; j < size - res * sizeof(struct command_argument); j++)
        {
            good = good && rest[j] == UNTOUCHED;
        }
        expect(good, part, what, res);
    }
    free(nodes);
    free(block);
}

static unsigned char big[2 * RORTHOX_ARGUMENT_BLOCK_SIZE];

// Words of the given sizes into big, each of 'a'..'z' and its NUL; returns the length.
static unsigned int words(const unsigned int *sizes, int count)
{
    unsigned int at = 0;
    for (int i = 0; i < count; i++)
    {
        for (unsigned int j = 0; j < sizes[i]; j++)
        {
            big[at++] = (unsigned char)('a' + (i + j) % 26);
        }
        big[at++] = 0;
    }
    return at;
}

// <count> words of <size> bytes into big; returns the length.
static unsigned int same_words(int count, unsigned int size)
{
    unsigned int sizes[64];
    for (int i = 0; i < count; i++)
    {
        sizes[i] = size;
    }
    return words(sizes, count);
}

#define CASE(what, text, want, max)                                                                               \
    do                                                                                                            \
    {                                                                                                             \
        run("table", what, (const unsigned char *)text, sizeof(text) - 1, max);                                   \
        expect(model((const unsigned char *)text, sizeof(text) - 1, max) == (want), "table", what " (model)", 0); \
    } while (0)

static void table(void)
{
    int c = checks, f = failed;
    const int max = RORTHOX_MAX_COMMAND_ARGUMENTS;
    struct command_argument node;
    expect(argument_block_parse(0, 4, &node, 1) == -EINVARG, "table", "NULL block", 0);
    expect(argument_block_parse("a", 2, 0, 1) == -EINVARG, "table", "NULL nodes", 0);
    expect(argument_block_parse("a", 2, &node, 0) == -EINVARG, "table", "max 0", 0);
    expect(argument_block_parse("a", 0, &node, 1) == -EINVARG, "table", "length 0", 0);
    CASE("one word", "blank.elf\0", 1, max);
    CASE("one byte", "x\0", 1, max);
    CASE("four words", "taptest.elf\0args\0a\0b\0", 4, max);
    CASE("spaces and high bytes in a word", "a b\0\351\377\0", 2, max);
    CASE("control bytes in a word", "\001\t\n\0", 1, max);
    CASE("empty word first", "\0a\0", -EINVARG, max);
    CASE("empty word inside", "a\0\0b\0", -EINVARG, max);
    CASE("empty word last", "a\0\0", -EINVARG, max);
    CASE("only a NUL", "\0", -EINVARG, max);
    CASE("missing last NUL", "a\0b", -EINVARG, max);
    CASE("bytes after the last NUL", "a\0b\0x", -EINVARG, max);
    CASE("two words, one node", "a\0b\0", -EINVARG, 1);
    CASE("two words, two nodes", "a\0b\0", 2, 2);

    unsigned int n = same_words(32, 3);
    run("table", "32 words", big, n, max);
    expect(model(big, n, max) == 32, "table", "32 words (model)", 0);
    n = same_words(33, 3);
    run("table", "33 words", big, n, max);
    expect(model(big, n, max) == -EINVARG, "table", "33 words (model)", 0);
    n = same_words(1, WORD_MAX);
    run("table", "a word of 511 bytes", big, n, max);
    expect(model(big, n, max) == 1, "table", "a word of 511 bytes (model)", 0);
    n = same_words(1, WORD_MAX + 1);
    run("table", "a word of 512 bytes", big, n, max);
    expect(model(big, n, max) == -EINVARG, "table", "a word of 512 bytes (model)", 0);
    // 6 words of 511 bytes and 3 of 341, 341 and 339 (each with its NUL): 4096 bytes; 341, 341 and 340: 4097.
    const unsigned int exact[] = {WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, 341, 341, 339};
    n = words(exact, 9);
    expect(n == RORTHOX_ARGUMENT_BLOCK_SIZE, "table", "the 4096-byte block is 4096 bytes", n);
    run("table", "4096 bytes", big, n, max);
    expect(model(big, n, max) == 9, "table", "4096 bytes (model)", 0);
    const unsigned int over[] = {WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, WORD_MAX, 341, 341, 340};
    n = words(over, 9);
    expect(n == RORTHOX_ARGUMENT_BLOCK_SIZE + 1, "table", "the 4097-byte block is 4097 bytes", n);
    run("table", "4097 bytes", big, n, max);
    expect(model(big, n, max) == -EINVARG, "table", "4097 bytes (model)", 0);
    part_done("table", c, f);
}

static unsigned long long state;

static unsigned int rnd(unsigned int below)
{
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned int)(state >> 33) % below;
}

static void random_blocks(unsigned long long seed, long count)
{
    int c = checks, f = failed;
    static const unsigned int sizes[] = {1, 2, 3, 7, WORD_MAX - 1, WORD_MAX, WORD_MAX + 1};
    static const int maxes[] = {1, 2, 3, RORTHOX_MAX_COMMAND_ARGUMENTS - 1, RORTHOX_MAX_COMMAND_ARGUMENTS,
                                RORTHOX_MAX_COMMAND_ARGUMENTS + 1};
    int valid = 0, refused = 0;
    state = seed;
    for (long k = 0; k < count; k++)
    {
        unsigned int length = 0;
        int count_words = (int)rnd(36);
        for (int i = 0; i < count_words && length < sizeof(big) - WORD_MAX - 2; i++)
        {
            unsigned int size = rnd(4) ? 1 + rnd(16) : sizes[rnd(sizeof(sizes) / sizeof(sizes[0]))];
            if (!rnd(50))
            {
                size = 0;
            }
            for (unsigned int j = 0; j < size; j++)
            {
                big[length++] = (unsigned char)(1 + rnd(255));
            }
            big[length++] = 0;
        }
        switch (rnd(20))
        {
        case 0:
            if (length)
            {
                length--;
            }
            break;
        case 1:
            big[length++] = (unsigned char)(1 + rnd(255));
            break;
        case 2:
            length = rnd(RORTHOX_ARGUMENT_BLOCK_SIZE + 2);
            break;
        default:
            break;
        }
        int max = maxes[rnd(sizeof(maxes) / sizeof(maxes[0]))];
        if (model(big, length, max) > 0)
        {
            valid++;
        }
        else
        {
            refused++;
        }
        run("random", "a random block", big, length, max);
    }
    expect(valid > count / 10 && refused > count / 10, "random", "both valid and refused blocks were made", valid);
    part_done("random", c, f);
}

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        printf("usage: host-argument-block <seed> <count>\n");
        return 2;
    }
    table();
    random_blocks((unsigned long long)strtol(argv[1], 0, 10), strtol(argv[2], 0, 10));
    printf("argument-block: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
