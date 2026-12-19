#include "rorthox.h"
#include "format.h"

// Prints one line per entry of the directory <path>. Returns 0, or the error of the readdir call
// that failed.
static int ls_list(const char *path)
{
    struct rorthox_dirent entry;
    // The longest name, '/', the newline and the NUL
    char line[sizeof(entry.name) + 2];
    uint32_t cursor = 0;
    int next;
    while ((next = rorthox_readdir(path, cursor, &entry)) > 0)
    {
        int colour;
        int length = ls_format_entry(entry.name, entry.attributes, line, sizeof(line), &colour);
        if (length < 0)
        {
            return length;
        }
        if (length > 0)
        {
            if (colour == LS_COLOUR_DEFAULT)
            {
                print(line);
            }
            else
            {
                printc(line, colour);
            }
        }
        cursor = next;
    }
    return next;
}

// ls [path...]: lists each directory, or the current one; stops at the first error.
int main(int argc, char **argv)
{
    if (argc < 2)
    {
        return ls_list(".");
    }
    for (int i = 1; i < argc; i++)
    {
        int res = ls_list(argv[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}
