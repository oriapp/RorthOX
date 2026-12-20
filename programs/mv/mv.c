#include "rorthox.h"
#include "string.h"

// The longest path the file syscalls take, with its NUL (syscalls 20-25)
#define MV_PATH_SIZE 260

static char target[MV_PATH_SIZE];

// Writes <directory>/<the last component of old> to target. Returns 0, or -EINVARG when the
// path would be too long for the syscalls.
static int mv_join(const char *directory, const char *old)
{
    int end = strlen(old);
    while (end > 0 && old[end - 1] == '/')
    {
        end--;
    }
    int start = end;
    while (start > 0 && old[start - 1] != '/' && old[start - 1] != ':')
    {
        start--;
    }
    int length = strlen(directory);
    int slash = length > 0 && directory[length - 1] != '/';
    if (length + slash + (end - start) >= MV_PATH_SIZE)
    {
        return -EINVARG;
    }
    int used = 0;
    for (int i = 0; i < length; i++)
    {
        target[used++] = directory[i];
    }
    if (slash)
    {
        target[used++] = '/';
    }
    for (int i = start; i < end; i++)
    {
        target[used++] = old[i];
    }
    target[used] = 0;
    return 0;
}

// mv old new: renames old to new (syscall 21), or moves it into new under its own name when new
// is an existing directory. Returns 0, or the error of the call that failed.
int main(int argc, char **argv)
{
    if (argc != 3)
    {
        return -EINVARG;
    }
    struct rorthox_dirent entry;
    if (rorthox_readdir(argv[2], 0, &entry) < 0)
    {
        return rorthox_rename(argv[1], argv[2]);
    }
    int res = mv_join(argv[2], argv[1]);
    if (res < 0)
    {
        return res;
    }
    return rorthox_rename(argv[1], target);
}
