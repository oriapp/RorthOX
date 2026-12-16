#include "rorthox.h"

// Prints the kernel log, oldest line first.
int main(int argc, char const **argv)
{
    char buf[256];
    uint32_t cursor = 0;
    int res;
    while ((res = rorthox_klog_read(&cursor, buf, sizeof(buf))) > 0)
    {
        print(buf);
    }
    return res < 0 ? 1 : 0;
}
