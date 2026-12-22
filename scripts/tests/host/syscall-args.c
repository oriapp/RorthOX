/*
 * Host check of the i686 syscall registers (scripts/tests/syscall-registers.sh): the real
 * kernel/arch/i686/syscall.c on a frame laid out like isr80h_wrapper's.
 *   args    arch_syscall_args takes the number from eax and arguments 1-6 from ebx, ecx, edx,
 *           esi, edi and ebp, each value whole (high-bit values too), and changes no frame word
 *   pushad  it reads nothing past the pushad words: the frame is a 32-byte allocation, so ASan
 *           stops a read of the error code, ip, cs, flags, esp or ss (a ring 0 frame ends after
 *           flags, and the user's esp is never an argument)
 *   return  arch_syscall_set_return changes eax and no other frame word
 * Prints "syscall-args host check: <failed> of <cases> cases failed".
 */
#include <stddef.h>
#include <stdint.h>
#include "host.h"
#include <asm/frame.h>
#include "isr80h/syscall.h"

void *malloc(unsigned long size);
void free(void *ptr);
int memcmp(const void *a, const void *b, unsigned long n);
void *memset(void *s, int c, unsigned long n);

static int cases, failed;

static void check(int ok, const char *what, uint32_t value)
{
    cases++;
    if (!ok)
    {
        failed++;
        printf("  not ok %s (0x%x)\n", what, value);
    }
}

int main(void)
{
    static const uint32_t seeds[] = { 0x01020304U, 0x80000000U, 0xffffffffU, 0 };
    for (unsigned s = 0; s < sizeof(seeds) / sizeof(seeds[0]); s++)
    {
        struct interrupt_frame frame, before;
        uint32_t *word = (uint32_t *)&frame;
        for (unsigned i = 0; i < sizeof(frame) / 4; i++) word[i] = seeds[s] ^ (0x11111111U * (i + 1));
        before = frame;
        struct syscall_args args;
        memset(&args, 0xa5, sizeof(args));
        arch_syscall_args(&frame, &args);
        check(args.nr == frame.eax, "args: nr is eax", seeds[s]);
        const uint32_t want[SYSCALL_MAX_ARGS] = { frame.ebx, frame.ecx, frame.edx, frame.esi, frame.edi, frame.ebp };
        for (int i = 0; i < SYSCALL_MAX_ARGS; i++) check(args.arg[i] == want[i], "args: argument in its register", seeds[s]);
        check(memcmp(&frame, &before, sizeof(frame)) == 0, "args: frame unchanged", seeds[s]);

        const intptr_t results[] = { 5, -2, 0x7fffffff, (intptr_t)(int32_t)0x80000000U };
        for (unsigned r = 0; r < sizeof(results) / sizeof(results[0]); r++)
        {
            frame = before;
            arch_syscall_set_return(&frame, results[r]);
            check(frame.eax == (uint32_t)results[r], "return: eax holds the result", (uint32_t)results[r]);
            frame.eax = before.eax;
            check(memcmp(&frame, &before, sizeof(frame)) == 0, "return: no other word changed", (uint32_t)results[r]);
        }
    }

    // Only the pushad words exist: anything past them is outside the allocation.
    struct interrupt_frame *pushad = malloc(offsetof(struct interrupt_frame, error_code));
    memset(pushad, 0, offsetof(struct interrupt_frame, error_code));
    pushad->eax = 7;
    pushad->ebp = 6;
    struct syscall_args args;
    arch_syscall_args(pushad, &args);
    check(args.nr == 7 && args.arg[5] == 6, "pushad: a 32-byte frame is enough", 0);
    arch_syscall_set_return(pushad, 9);
    check(pushad->eax == 9, "pushad: the result fits it too", 0);
    free(pushad);

    printf("syscall-args host check: %d of %d cases failed\n", failed, cases);
    return failed != 0;
}
