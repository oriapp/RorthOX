#include "rorthox.h"

// A read moves at most this much (syscall 14)
#define CAT_CHUNK_SIZE 4096
// Print copies at most this many bytes before the NUL (syscall 1)
#define CAT_PRINT_MAX 1023

static char chunk[CAT_CHUNK_SIZE];
static char text[CAT_PRINT_MAX + 1];

// Prints <count> bytes of <buf> without its NUL bytes, in pieces print takes whole.
static void cat_print(const char *buf, int count)
{
    int used = 0;
    for (int i = 0; i < count; i++)
    {
        if (!buf[i])
        {
            continue;
        }
        text[used++] = buf[i];
        if (used == CAT_PRINT_MAX)
        {
            text[used] = 0;
            print(text);
            used = 0;
        }
    }
    if (used)
    {
        text[used] = 0;
        print(text);
    }
}

// Prints the file <path>. Returns 0, or the error of the call that failed.
static int cat_file(const char *path)
{
    int fd = rorthox_open_long(path, RORTHOX_FILE_READ);
    if (fd < 0)
    {
        return fd;
    }
    int res;
    while ((res = rorthox_read(fd, chunk, sizeof(chunk))) > 0)
    {
        cat_print(chunk, res);
    }
    int closed = rorthox_close(fd);
    return res < 0 ? res : closed;
}

// cat file...: prints each file in turn; stops at the first error.
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        int res = cat_file(argv[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}
