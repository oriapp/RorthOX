/*
 * Fuzz target for spawn's argument block (scripts/fuzz.sh, docs/development.md): the kernel's parser
 * argument_block_parse (kernel/task/args.c). An input is one byte for the number of nodes (its value
 * modulo MAX_COMMAND_ARGUMENTS + 2, so 0 and one more than the limit come up too), then the block
 * (at most RORTHOX_ARGUMENT_BLOCK_SIZE + 1 bytes). The block and the nodes have exactly their own
 * size on the C heap, so a read or write past either is a sanitizer report.
 *
 * Checked on top of what the sanitizers report, from the rules in docs/processes.md "Starting
 * programs": the parser accepts exactly the blocks of 1 to RORTHOX_ARGUMENT_BLOCK_SIZE bytes made of
 * 1 to <nodes> words of 1 to COMMAND_ARGUMENT_SIZE - 1 bytes, each with its NUL and nothing after
 * the last, and returns their number; then node i holds word i, its NUL and zeros after it, the
 * nodes are linked in order with the last next NULL, and the nodes after the last are untouched.
 */
#include "host.h"
#include "status.h"
#include "config.h"
#include "rorthox/process.h"
#include "task/args.h"

void abort(void) __attribute__((noreturn));
void *malloc(unsigned long size);
void free(void *ptr);

#define UNTOUCHED 0x5A

static void broken(const char *what)
{
    printf("fuzz argv: %s\n", what);
    fflush(0);
    abort();
}

// The verdict the rules give, counted here byte by byte.
static int expected(const unsigned char *block, unsigned long length, int max)
{
    if (length == 0 || length > RORTHOX_ARGUMENT_BLOCK_SIZE || max < 1 || block[length - 1] != 0)
    {
        return -EINVARG;
    }
    int words = 0;
    unsigned long start = 0;
    for (unsigned long i = 0; i < length; i++)
    {
        if (block[i] != 0)
        {
            continue;
        }
        unsigned long n = i - start;
        if (n == 0 || n >= RORTHOX_COMMAND_ARGUMENT_SIZE || ++words > max)
        {
            return -EINVARG;
        }
        start = i + 1;
    }
    return words;
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    if (size < 1)
    {
        return 0;
    }
    int max = data[0] % (RORTHOX_MAX_COMMAND_ARGUMENTS + 2);
    unsigned long length = size - 1;
    if (length > RORTHOX_ARGUMENT_BLOCK_SIZE + 1)
    {
        length = RORTHOX_ARGUMENT_BLOCK_SIZE + 1;
    }
    unsigned char *block = length ? malloc(length) : 0;
    for (unsigned long i = 0; i < length; i++)
    {
        block[i] = data[1 + i];
    }
    unsigned long bytes = (unsigned long)(max ? max : 1) * sizeof(struct command_argument);
    unsigned char *raw = malloc(bytes);
    for (unsigned long i = 0; i < bytes; i++)
    {
        raw[i] = UNTOUCHED;
    }
    struct command_argument *nodes = (struct command_argument *)raw;

    int want = expected(block, length, max);
    int res = argument_block_parse((const char *)block, length, nodes, max);
    if (res != want)
    {
        broken("the verdict or the word count differs from the rules");
    }
    if (res > 0)
    {
        unsigned long at = 0;
        for (int i = 0; i < res; i++)
        {
            unsigned long n = 0;
            while (block[at + n])
            {
                n++;
            }
            for (unsigned long j = 0; j < sizeof(nodes[i].argument); j++)
            {
                if (nodes[i].argument[j] != (j < n ? (char)block[at + j] : 0))
                {
                    broken("a node doesn't hold its word");
                }
            }
            if (nodes[i].next != (i + 1 < res ? &nodes[i + 1] : 0))
            {
                broken("the nodes are not linked in order");
            }
            at += n + 1;
        }
        for (unsigned long j = (unsigned long)res * sizeof(struct command_argument); j < bytes; j++)
        {
            if (raw[j] != UNTOUCHED)
            {
                broken("a node after the last one was written");
            }
        }
    }
    free(raw);
    free(block);
    return 0;
}
