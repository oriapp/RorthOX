/*
 * Test program for the kernel's stack protector (only copied into test images). Through the debug
 * log (tap.h):
 *   1-3  syscall 31 (debug_fault) refuses the kinds 2, 0x101 and -1 with -EINVARG
 * then it asks for kind 1, a stack protector hit in the kernel, which panics: the call never
 * returns. If it does, a fourth, failed check says so and main returns 1.
 */
#include "rorthox.h"
#include "stdlib.h"
#include "tap.h"

#define KIND_STACK_SMASH 1

int main(int argc, char const **argv)
{
    tap_ready("ssptest");
    tap_ok(rorthox_debug_fault(2) == -EINVARG, "kind 2 is refused");
    tap_ok(rorthox_debug_fault(0x101) == -EINVARG, "kind 0x101 is refused");
    tap_ok(rorthox_debug_fault(-1) == -EINVARG, "kind -1 is refused");

    int res = rorthox_debug_fault(KIND_STACK_SMASH);
    tap_fail("kind 1 panics the kernel", "the call returned");
    tap_note("result", res);
    return tap_done();
}
