#include "rorthox.h"

// rmdir dir...: removes each empty directory in turn (syscall 23); stops at the first error.
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        int res = rorthox_rmdir(argv[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}
