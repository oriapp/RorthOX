#include "args.h"
#include "config.h"
#include "status.h"
#include "rorthox/process.h"

int argument_block_parse(const char *block, size_t length, struct command_argument *nodes, int max)
{
    // The last byte is a NUL, so every scan for a word's end below stops inside the block.
    if (!block || !nodes || max <= 0 || length == 0 || length > RORTHOX_ARGUMENT_BLOCK_SIZE || block[length - 1] != 0)
    {
        return -EINVARG;
    }

    int count = 0;
    size_t start = 0;
    while (start < length)
    {
        size_t n = 0;
        while (block[start + n])
        {
            n++;
        }
        if (n == 0 || n >= sizeof(nodes[0].argument) || count == max)
        {
            return -EINVARG;
        }

        struct command_argument *node = &nodes[count];
        for (size_t i = 0; i < sizeof(node->argument); i++)
        {
            node->argument[i] = i < n ? block[start + i] : 0;
        }
        node->next = NULL;
        if (count > 0)
        {
            nodes[count - 1].next = node;
        }
        count++;
        start += n + 1;
    }
    return count;
}
