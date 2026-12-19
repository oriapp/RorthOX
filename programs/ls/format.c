#include "format.h"
#include "../../include/rorthox/status.h"

static int ls_name_is_program(const char *name, unsigned int length)
{
    static const char suffix[] = ".elf";
    const unsigned int suffix_length = sizeof(suffix) - 1;
    if (length < suffix_length)
    {
        return 0;
    }
    for (unsigned int i = 0; i < suffix_length; i++)
    {
        char c = name[length - suffix_length + i];
        if (c >= 'A' && c <= 'Z')
        {
            c = c - 'A' + 'a';
        }
        if (c != suffix[i])
        {
            return 0;
        }
    }
    return 1;
}

int ls_format_entry(const char *name, uint32_t attributes, char *out, unsigned int size, int *colour)
{
    if (!name || !out || !colour || !name[0])
    {
        return -EINVARG;
    }
    if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
    {
        return 0;
    }

    unsigned int length = 0;
    while (name[length])
    {
        length++;
    }
    const int directory = (attributes & LS_ATTRIBUTE_DIRECTORY) != 0;
    // The name, '/' for a directory, the newline and the NUL
    const unsigned int needed = length + (directory ? 1 : 0) + 2;
    if (needed < length || needed > size)
    {
        return -ERANGE;
    }

    unsigned int i;
    for (i = 0; i < length; i++)
    {
        out[i] = name[i];
    }
    if (directory)
    {
        out[i++] = '/';
    }
    out[i++] = '\n';
    out[i] = 0;

    if (directory)
    {
        *colour = LS_COLOUR_DIRECTORY;
    }
    else if (ls_name_is_program(name, length))
    {
        *colour = LS_COLOUR_PROGRAM;
    }
    else if (attributes & LS_ATTRIBUTE_READ_ONLY)
    {
        *colour = LS_COLOUR_READ_ONLY;
    }
    else
    {
        *colour = LS_COLOUR_DEFAULT;
    }
    return (int)i;
}
