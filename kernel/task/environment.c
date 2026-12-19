#include "environment.h"
#include "config.h"
#include "status.h"
#include "rorthox/environment.h"

static const char environment_default_block[] = "PATH=" RORTHOX_DEFAULT_PATH;
_Static_assert(sizeof(environment_default_block) <= RORTHOX_ENVIRONMENT_SIZE, "PATH=<DEFAULT_PATH> must fit ENVIRONMENT_SIZE");
_Static_assert(RORTHOX_ENVIRONMENT_SIZE <= 65535, "an environment's length must fit 16 bits");

static int environment_name_char(char c, size_t position)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')
    {
        return 1;
    }
    return position > 0 && c >= '0' && c <= '9';
}

// The length of the NAME the entry at <entry> starts with (up to its '='), 0 if it has no valid one.
static size_t environment_name_length(const char *entry, size_t size)
{
    size_t n = 0;
    while (n < size && n <= RORTHOX_ENVIRONMENT_NAME_MAX && entry[n] != '=')
    {
        if (!environment_name_char(entry[n], n))
        {
            return 0;
        }
        n++;
    }
    if (n == 0 || n > RORTHOX_ENVIRONMENT_NAME_MAX || n == size)
    {
        return 0;
    }
    return n;
}

static int environment_same_name(const char *a, const char *b, size_t length)
{
    for (size_t i = 0; i < length; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

int environment_validate(const char *block, size_t length)
{
    size_t starts[RORTHOX_ENVIRONMENT_ENTRIES];
    size_t names[RORTHOX_ENVIRONMENT_ENTRIES];
    size_t count = 0;
    if (length == 0)
    {
        return 0;
    }
    // The last byte is a NUL, so every scan for an entry's end below stops inside the block.
    if (!block || length > RORTHOX_ENVIRONMENT_SIZE || block[length - 1] != 0)
    {
        return -EINVARG;
    }
    for (size_t at = 0; at < length;)
    {
        if (count == RORTHOX_ENVIRONMENT_ENTRIES)
        {
            return -EINVARG;
        }
        size_t name = environment_name_length(block + at, length - at);
        if (name == 0)
        {
            return -EINVARG;
        }
        size_t value = at + name + 1;
        size_t end = value;
        while (block[end])
        {
            if (block[end] < 0x20 || block[end] > 0x7E)
            {
                return -EINVARG;
            }
            end++;
        }
        if (end - value > RORTHOX_ENVIRONMENT_VALUE_MAX)
        {
            return -EINVARG;
        }
        for (size_t i = 0; i < count; i++)
        {
            if (names[i] == name && environment_same_name(block + starts[i], block + at, name))
            {
                return -EINVARG;
            }
        }
        starts[count] = at;
        names[count] = name;
        count++;
        at = end + 1;
    }
    return 0;
}

int environment_default(char *out, size_t size)
{
    if (!out || size < sizeof(environment_default_block))
    {
        return -EINVARG;
    }
    for (size_t i = 0; i < sizeof(environment_default_block); i++)
    {
        out[i] = environment_default_block[i];
    }
    return (int)sizeof(environment_default_block);
}
