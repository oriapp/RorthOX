#include "rorthox.h"

// mkdir dir...: creates each directory in turn (syscall 22); stops at the first error.
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        int res = rorthox_mkdir(argv[i]);
        if (res < 0)
        {
            return res;
        }
    }
    return 0;
}
