/*
 * Test program for scripts/tests/syscall-trace.sh (only copied into test images): asks the kernel
 * to trace the program named by its first argument (syscall 29) and exits with the answer. The
 * request belongs to this process, so it must not reach programs the shell starts afterwards.
 */
#include "rorthox.h"

int main(int argc, char const **argv)
{
    return rorthox_trace(argc > 1 ? argv[1] : "");
}
