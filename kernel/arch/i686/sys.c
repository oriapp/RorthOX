#include "include/kernel/sys.h"
#include "include/kernel/tty.h"
#include "include/kernel/panic.h"
#include "config.h"
#include "kernel.h"
#include "string/string.h"

/*
 * Implement a blue screen, with reasons and etc.
 * Please future me! MAKE IT GENERIC.
 */
char whatToDo[][138] = {
    "A problem has been detected and RorthOX has been shut down to prevent damage to your computer.\n",
    "If this is the first time you've seen this stop error screen, restart your computer. If this screen appears again, follow these steps: \n",
    "Check to make sure any new hardware or software is properly installed.\n",
    "If this is a new install, check your software/hardware vendor for\n",
    "any drivers or OS updates you may need.\n",
    "If problems continue, remove any newly installed hardware or software.\n",
    "Disable BIOS memory options such as caching or shadowing.\n",
    "\n",
    "Finally, if all else fails, go to https://github.com/oriapp/RorthOX/issues\n",
    "and submit an issue with the information below.\n",
    "\n",
    "Reason: ",
};

static void panic_debug_field(const char *str)
{
    size_t i = 0;
    while (i < 1023 && str[i])
    {
        dbg_putc(str[i++]);
    }
    if (i == 1023 && str[i])
    {
        dbg_puts("...");
    }
}

static void panic_screen_field(const char *str, size_t max)
{
    size_t length = 0;
    while (length < max && str[length])
    {
        length++;
    }
    int truncated = length == max && str[length];
    if (truncated)
    {
        length -= 3;
    }
    for (size_t i = 0; i < length; i++)
    {
        unsigned char c = str[i];
        terminal_writechar(c < 32 || c == 127 ? ' ' : c, VGA_COLOR_WHITE);
    }
    if (truncated)
    {
        print("...");
    }
}

int irqs_disabled(void)
{
    unsigned long flags;
    // "=r", not "=rm": a pop to an ESP-relative memory operand computes the address with the ESP
    // after the pop (Intel SDM Vol. 2B, POP).
    asm volatile("pushf; pop %0" : "=r"(flags));
    return !(flags & 0x200); // EFLAGS.IF, bit 9
}

// fpu.asm
int fpu_has_cpuid(void);
void fpu_cpuid(uint32_t leaf, uint32_t *eax, uint32_t *edx);

// CPUID.01H:EDX bit 4: the CPU has a time-stamp counter (Intel SDM Vol. 2A, CPUID)
#define CPUID_EDX_TSC (1u << 4)

int arch_cycles(uint64_t *cycles)
{
    // 0 not asked yet, 1 there is a TSC, 2 there isn't
    static int tsc_state;
    uint32_t max_leaf;
    uint32_t eax;
    uint32_t edx;

    if (tsc_state == 0)
    {
        tsc_state = 2;
        if (fpu_has_cpuid())
        {
            fpu_cpuid(0, &max_leaf, &edx);
            if (max_leaf >= 1)
            {
                fpu_cpuid(1, &eax, &edx);
                if (edx & CPUID_EDX_TSC)
                {
                    tsc_state = 1;
                }
            }
        }
    }
    if (tsc_state != 1)
    {
        return 0;
    }
    // RDTSC never faults at CPL 0 (CR4.TSD only limits CPL > 0); "=A" is EDX:EAX on i686.
    asm volatile("rdtsc" : "=A"(*cycles));
    return 1;
}

// Set by the first PANIC. A PANIC while its report is written (a fault or a failed assert in
// it) writes one line and halts, so the first panic's screen and report stay.
volatile int panic_in_progress;
volatile int panic_halted;

void PANIC(const char *msg, const char *file, int line)
{
    IRQ_OFF();
    if (!msg)
    {
        msg = "(no message)";
    }
    if (!file)
    {
        file = "(no file)";
    }
    char num[12];
    snprintf(num, sizeof(num), "%d", line);
    if (panic_in_progress)
    {
        dbg_puts("panic during the panic report: ");
        panic_debug_field(msg);
        dbg_puts(" at ");
        panic_debug_field(file);
        dbg_puts(":");
        dbg_puts(num);
        dbg_puts("\n");
        panic_halted = 1;
        PAUSE();
    }
    panic_in_progress = 1;
    dbg_puts("\33[31m\n");
    dbg_puts("\033[1m[PANIC]: ");
    panic_debug_field(msg);
    dbg_puts(" at ");
    panic_debug_field(file);
    dbg_puts(":");
    dbg_puts(num);
    dbg_puts("\033[0m\n");
    terminal_initialize(VGA_COLOR_RED);
    for (size_t i = 0; i < ARRAY_SIZE(whatToDo); i++)
    {
        print(whatToDo[i]);
        if (i == 11)
        {
            panic_screen_field(msg, 71);
            print("\nat ");
            panic_screen_field(file, 64);
            print(":");
            print(num);
            print("\n");
        }
    }
    // The first line and the screen are out; now the details, which read the stack.
    panic_report((uintptr_t)__builtin_frame_address(0));
    panic_halted = 1;
    PAUSE();
}
