/*
 * Syscall fuzzer for scripts/tests/syscall-fuzz.sh (only copied into test images). It makes <calls> random
 * system calls (default 2000) from the seed in argv[1] and ends with "ok 1 survived" and status 0 if the
 * kernel is still there. The calls are a function of the seed (apart from timing): the same seed and count
 * make the same calls. A third argument, "v", writes every call to the debug log first, to find the one
 * that hurt.
 *
 * Every call comes from the table of rorthox-syscall-types.h: a number from the table (and a few past it)
 * and each argument made from its kind. A string is empty, cut at, just under and just over its limit,
 * 4,096 long or without its NUL at the end of the scratch area. A buffer gets the lengths 0, 1, a page,
 * two pages and 0x7FFFFFFF. A pointer is the scratch area (also across a page and across its end) or an
 * address the program doesn't own: the null page, the kernel image, the heap table, unmapped memory, the
 * top of the address space. A ranged number gets its limits and the values next to them. Left out: exit,
 * debug_exit, pledge and debug_fault (they end or narrow the program or the machine), spawn (it would start
 * random programs), kill (it would end the test's own programs), getkey_wait (it would wait for a key nobody
 * types), and rows this build has no handler for. sleep waits at most 20 ms. wait is in: the fuzzer never
 * spawns, so it has no child to wait for and every wait returns an error at once.
 *
 * Pointers the kernel may write through point only into the scratch area or at memory the program doesn't
 * own. The area is the last thing in the program's segment (its own section, a whole number of pages), so a
 * write that stays inside what the program owns can't reach its live data, and what follows it is not owned.
 * Nothing live (the stack, tap's line, memory from malloc) is ever the target of a write, and the program
 * never reads through a pointer it made up. Syscalls 6 and 7 start blank.elf now and then.
 *
 * Result oracle: a call that is given a pointer at memory the program doesn't own (a string, a buffer with a
 * length above 0, an object) must return a negative result, except syscall 6 ("other failures return 0").
 * Such memory is the low pages, the kernel image, the heap table, the kernel heap, the gaps around the stack
 * and the program's image, a block the program has freed, unmapped memory and the top of the address space;
 * and the end of the area, where a string without its NUL runs into the page after the segment.
 */
#include <stdbool.h>
#include <stdint.h>
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"
#include "tap.h"
#define SYSCALL_TYPES_TABLE
#include "rorthox-syscall-types.h"
#include "../filetest/rawcall.h"

#define PAGE 4096u
// Argument <i> points into page <i> of the scratch pages. Behind them is room for the longest buffer a call
// is given there: LONG_BUFFER bytes from the last 8 bytes of the scratch pages.
#define SCRATCH_PAGES 3u
#define SCRATCH (SCRATCH_PAGES * PAGE)
#define LONG_BUFFER (2 * PAGE)
#define AREA (SCRATCH + 3 * PAGE)
_Static_assert(SCRATCH - 8 + LONG_BUFFER <= AREA, "a long buffer at the end of the scratch pages stays in the area");
#define PAST_TABLE 4
#define SLEEP_MAX_MS 20
#define PROGRESS_EVERY 500
#define KERNEL_HEAP 0x01000000u // in the kernel heap: the blocks malloc gives come from above 6 MiB
#define KEPT 16
#define FREED 32

// Its own section, after .bss in the segment (the linker script puts an unknown NOBITS section last): nothing
// the program owns follows it.
static char area[AREA] __attribute__((aligned(PAGE), section(".zarea,\"aw\",@nobits#")));
static uint32_t rng = 1;
static int last_fd;
static uint32_t kept[KEPT];
static uint32_t kept_size[KEPT];
static int kept_count;
static uint32_t freed[FREED];
static int freed_count;
// Set while the arguments of a call are made: the kernel has to refuse the call (see "Result oracle").
static bool refuse;

static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static uint32_t below(uint32_t n)
{
    return rnd() % n;
}

static uint32_t base(void)
{
    return (uint32_t)(uintptr_t)area;
}

static char *page_of(unsigned slot)
{
    return area + (slot % SCRATCH_PAGES) * PAGE;
}

// Addresses the program doesn't own: a kernel that reads or writes them for a call is wrong. Beside the kernel
// image, low memory (0x7E00, where the heap table used to be), unmapped memory and the top: an address in the
// kernel heap, the byte under the user stack, the page over it, and the first address past the program's image area.
static const uint32_t foreign[] = {0, 0x1, 0xFFC, 0x100000, 0x7E00, 0x800000, KERNEL_HEAP, RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START - USER_PROGRAM_STACK_SIZE - 4,
                                   RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START, RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START + 0xFFC,
                                   RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT, 0x7FFFFFFF, 0x80000000, 0xC0000000, 0xFFFFF000, 0xFFFFFFFC, 0xFFFFFFFF};

static uint32_t area_end(void)
{
    return (uint32_t)(uintptr_t)area + AREA;
}

static uint32_t foreign_pointer(void)
{
    switch (below(8))
    {
    case 0:
        return area_end();
    case 1:
    case 2:
        if (freed_count > 0)
        {
            return freed[below((uint32_t)freed_count)];
        }
        // fall through
    default:
        return foreign[below(sizeof(foreign) / sizeof(foreign[0]))];
    }
}

// True if <address> is inside a block malloc gave and the program still has (or may have: one the program
// freed through syscall 5 stays here until the list is swept).
static bool in_live_block(uint32_t address)
{
    for (int i = 0; i < kept_count; i++)
    {
        uint64_t span = ((uint64_t)kept_size[i] + PAGE - 1) / PAGE * PAGE; // heap blocks are one page
        if (address >= kept[i] && (uint64_t)address < (uint64_t)kept[i] + span)
        {
            return true;
        }
    }
    return false;
}

// True if the program doesn't own <address>: a made-up foreign address (but not one that falls into a live
// block: the first block of the kernel heap may be the program's), the end of the area, or a freed block.
static bool unowned(uint32_t address)
{
    if (in_live_block(address))
    {
        return false;
    }
    if (address == area_end())
    {
        return true;
    }
    for (unsigned i = 0; i < sizeof(foreign) / sizeof(foreign[0]); i++)
    {
        if (foreign[i] == address)
        {
            return true;
        }
    }
    for (int i = 0; i < freed_count; i++)
    {
        if (freed[i] == address)
        {
            return true;
        }
    }
    return false;
}

// A pointer the kernel may write through.
static uint32_t out_pointer(unsigned slot)
{
    uint32_t page = (uint32_t)(uintptr_t)page_of(slot);
    switch (below(8))
    {
    case 0:
    case 1:
    case 2:
        return page;
    case 3:
        return page + PAGE - 4; // across the page
    case 4:
        return base() + SCRATCH - 8; // across the end of the scratch pages
    default:
        return foreign_pointer();
    }
}

// Paths need the drive ("0:/"); the first ones name files and a directory the fuzzer makes itself. The
// relative ones are for chdir, which takes them (and moves the fuzzer's current directory around).
static const char *const names[] = {"0:/fz.txt", "0:/fz.txt", "0:/fz.txt", "0:/fz2.txt", "0:/fzdir", "0:/fzdir", "0:/fzdir/a.txt", "0:/fzdir/b.txt", "0:/blank.elf", "0:/fzdir/..", "0:/fz.txt/x", "0:/a b", "0:/FZ.TXT", "0:/", "0:", "/", ".", "..", "x", "fz.txt", "fzdir", "../fzdir/."};
static const char fillers[] = {'a', 'a', '/', '.', ' ', '~', 'A', (char)0xE9};
// Syscalls 13 and 20-25 take relative paths, so the fillers above can name a file the fuzzer creates. The strings
// for the calls that start a program use these, which no file can be named with (VFAT forbids * ? |).
static const char launch_fillers[] = {'*', '?', '|', '/'};
// For the calls that start a program. A file the fuzzer made would run as a raw program (any file that isn't
// ELF does), so its names stay out: blank.elf, a directory, and names no file has.
static const char *const launch_names[] = {"blank.elf", "blank.elf", "blank.elf", "0:/blank.elf", "0:/fzdir", "0:/", "0:", "nosuch.elf", "..", "0:/nosuch/x.elf"};

// A string of <length> bytes (cut to a page) and a NUL in the page of argument <slot>. <launch>: the name of a program
// to start.
static uint32_t fill_string(unsigned slot, uint32_t length, bool launch)
{
    char *s = page_of(slot);
    uint32_t k = below(sizeof(fillers));
    char c = launch ? launch_fillers[k % sizeof(launch_fillers)] : fillers[k];
    if (length > PAGE)
    {
        length = PAGE;
    }
    for (uint32_t i = 0; i < length; i++)
    {
        s[i] = c;
    }
    s[length] = 0;
    return (uint32_t)(uintptr_t)s;
}

// A string argument of at most <max> bytes with its NUL. <launch>: the name of a program to start. Sets
// <refuse> for a string at memory the program doesn't own.
static uint32_t string_argument(unsigned slot, uint32_t max, bool launch)
{
    uint32_t lengths[] = {0, 1, max - 2, max - 1, max, max + 1, PAGE};
    switch (below(20))
    {
    case 0:
    {
        uint32_t p = foreign_pointer();
        refuse = refuse || unowned(p);
        return p;
    }
    case 1:
    {
        // No NUL up to the end of the area: the string runs into the page after the program's segment.
        uint32_t n = 1 + below(64);
        for (uint32_t i = 1; i <= n; i++)
        {
            area[AREA - i] = 'a';
        }
        refuse = true;
        return area_end() - n;
    }
    case 2:
    case 3:
    case 4:
    case 5:
        return fill_string(slot, lengths[below(sizeof(lengths) / sizeof(lengths[0]))], launch);
    default:
    {
        const char *name = launch ? launch_names[below(sizeof(launch_names) / sizeof(launch_names[0]))] : names[below(sizeof(names) / sizeof(names[0]))];
        char *s = page_of(slot);
        uint32_t i = 0;
        do
        {
            s[i] = name[i];
        } while (name[i++]);
        return (uint32_t)(uintptr_t)s;
    }
    }
}

// A pointer to an object or a buffer the kernel reads: its first <n> bytes are made up here.
static uint32_t in_pointer(unsigned slot, uint32_t n, bool launch)
{
    uint32_t p = out_pointer(slot);
    char *page = page_of(slot);
    if (launch && below(4) == 0)
    {
        // A command that starts blank.elf: its name, no arguments, no next node.
        static const char blank[] = "blank.elf";
        for (uint32_t i = 0; i < n; i++)
        {
            page[i] = i < sizeof(blank) ? blank[i] : 0;
        }
        return (uint32_t)(uintptr_t)page;
    }
    switch (below(4))
    {
    case 0:
        for (uint32_t i = 0; i < n; i++)
        {
            page[i] = 0;
        }
        break;
    case 1:
        for (uint32_t i = 0; i < n; i++)
        {
            page[i] = (char)rnd();
        }
        break;
    case 2:
        for (uint32_t i = 0; i < n; i++)
        {
            page[i] = launch ? launch_fillers[0] : 'a';
        }
        page[below(n)] = 0;
        break;
    default:
    {
        bool outer = refuse;
        (void)string_argument(slot, 108, launch);
        refuse = outer; // only fills the page: not an argument of the call
        // The last word of a command_argument is the pointer to the next one: none, or one at times.
        uint32_t next = below(3) ? 0 : (below(2) ? foreign_pointer() : base() + below(3) * PAGE);
        for (int i = 0; i < 4 && n >= 8; i++)
        {
            page[n - 4 + i] = (char)(next >> (8 * i));
        }
        // The kernel follows the pointer to the next node (syscall 7): a node in memory the program doesn't own is refused.
        refuse = refuse || (launch && p == (uint32_t)(uintptr_t)page && n >= 8 && next && unowned(next));
        break;
    }
    }
    return p;
}

static uint32_t number_pool(void)
{
    static const uint32_t pool[] = {0, 1, 2, 3, 16, 17, 80, 255, 256, 0x10000, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFB0, 0xFFFFFFFE, 0xFFFFFFFF};
    switch (below(13))
    {
    case 0:
        return below(5);
    case 1:
        return below(32);
    case 2:
    case 12:
        return (uint32_t)last_fd;
    case 3:
        return PAGE - 1 + below(3);
    case 4:
        return rnd();
    case 5:
        return rnd() & 0xFF;
    default:
        return pool[below(sizeof(pool) / sizeof(pool[0]))];
    }
}

// A number for a ranged argument: its limits, the values next to them, one inside, or any other number.
static uint32_t ranged(const struct syscall_arg_type *t)
{
    int64_t lo = t->lo;
    int64_t hi = t->hi;
    switch (below(7))
    {
    case 0:
        return (uint32_t)(lo - 1);
    case 1:
        return (uint32_t)lo;
    case 2:
        return (uint32_t)hi;
    case 3:
        return (uint32_t)(hi + 1);
    case 4:
        return (uint32_t)((lo + hi) >> 1);
    case 5:
        return (uint32_t)lo + (hi - lo < 0xFFFFFFFFLL ? below((uint32_t)(hi - lo) + 1) : rnd());
    default:
        return number_pool();
    }
}

static uint32_t buffer_length(void)
{
    static const uint32_t pool[] = {0, 1, 2, 16, PAGE - 1, PAGE, PAGE + 1, LONG_BUFFER, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
    return pool[below(sizeof(pool) / sizeof(pool[0]))];
}

// For free: pointers malloc gave (also freed ones) and made-up ones. Never read or written through.
static uint32_t free_argument(void)
{
    if (kept_count > 0 && below(3) != 0)
    {
        return kept[below((uint32_t)kept_count)];
    }
    return below(2) ? foreign_pointer() : base() + below(AREA);
}

// Remembers a pointer malloc gave (and its size) and drops the freed blocks it covers; frees them all when the
// list is full, so that the heap budget lasts.
static void keep(uint32_t pointer, uint32_t size)
{
    if (kept_count == KEPT)
    {
        for (int i = 0; i < KEPT; i++)
        {
            (void)rorthox_free((void *)(uintptr_t)kept[i]);
            if (freed_count < FREED)
            {
                freed[freed_count++] = kept[i];
            }
        }
        kept_count = 0;
    }
    kept[kept_count] = pointer;
    kept_size[kept_count++] = size;
    // The program owns the block again, and every block the new one covers.
    for (int i = 0; i < freed_count;)
    {
        if (in_live_block(freed[i]))
        {
            freed[i] = freed[--freed_count];
        }
        else
        {
            i++;
        }
    }
}

// The argument words of a call, made from the types of its row. Sets <refuse> when the kernel has to refuse the call.
static void make_arguments(uint32_t nr, uint32_t word[SYSCALL_TYPE_MAX_ARGS])
{
    int length_arg[SYSCALL_TYPE_MAX_ARGS];
    bool pointer_unowned[SYSCALL_TYPE_MAX_ARGS];
    int words = 0;
    refuse = false;
    for (int i = 0; i < SYSCALL_TYPE_MAX_ARGS; i++)
    {
        word[i] = rnd();
        length_arg[i] = -1;
        pointer_unowned[i] = false;
    }
    if (nr >= SYSCALL_COUNT)
    {
        return;
    }
    const struct syscall_type *row = &syscall_types[nr];
    bool launch = nr == SYSCALL_PROCESS_LOAD_START || nr == SYSCALL_INVOKE_SYSTEM_COMMAND;
    for (uint32_t i = 0; launch && i < AREA; i++)
    {
        // A pointer across a page reads a command partly from what earlier calls left; none of it may name a file.
        area[i] = 0;
    }
    for (int i = 0; i < row->nargs && words < SYSCALL_TYPE_MAX_ARGS; i++)
    {
        const struct syscall_arg_type *t = &row->arg[i];
        unsigned slot = (unsigned)words;
        length_arg[words] = t->length;
        switch (t->kind)
        {
        case SYSCALL_KIND_STRING:
            word[words] = string_argument(slot, t->max, launch);
            break;
        case SYSCALL_KIND_BUF_IN:
            word[words] = in_pointer(slot, 512, false);
            pointer_unowned[words] = unowned(word[words]);
            break;
        case SYSCALL_KIND_OBJ_IN:
            word[words] = in_pointer(slot, 516, launch);
            pointer_unowned[words] = unowned(word[words]);
            break;
        case SYSCALL_KIND_OBJ_INOUT:
            word[words] = in_pointer(slot, 8, false);
            pointer_unowned[words] = unowned(word[words]);
            break;
        case SYSCALL_KIND_BUF_OUT:
        case SYSCALL_KIND_OBJ_OUT:
            word[words] = out_pointer(slot);
            pointer_unowned[words] = unowned(word[words]);
            break;
        case SYSCALL_KIND_ADDR:
            word[words] = free_argument();
            break;
        default:
            word[words] = (t->flags & SYSCALL_ARG_RANGE) ? ranged(t) : number_pool();
            break;
        }
        words++;
        if ((t->kind == SYSCALL_KIND_INT64 || t->kind == SYSCALL_KIND_UINT64) && words < SYSCALL_TYPE_MAX_ARGS)
        {
            word[words++] = below(2) ? 0 : rnd();
        }
    }
    // A buffer's size argument: the lengths worth trying, or its own range half the time if it has one.
    for (int i = 0; i < words; i++)
    {
        int j = length_arg[i];
        if (j > 0 && j < words && !((row->arg[j].flags & SYSCALL_ARG_RANGE) && below(2)))
        {
            word[j] = buffer_length();
        }
    }
    // The calls that take a descriptor mostly get the last one opened: the kernel only looks at the pointer once
    // the descriptor is good.
    if ((nr == SYSCALL_FILE_READ || nr == SYSCALL_FILE_WRITE || nr == SYSCALL_FILE_STAT) && below(4) != 0)
    {
        word[0] = (uint32_t)last_fd;
    }
    // A buffer at memory the program doesn't own is refused when the kernel has bytes to move through it; an
    // object always has some.
    for (int i = 0; i < words; i++)
    {
        int j = length_arg[i];
        bool bytes = j <= 0 || j >= words || word[j] != 0;
        refuse = refuse || (pointer_unowned[i] && bytes);
    }
    if (nr == SYSCALL_SLEEP && (int32_t)word[0] > SLEEP_MAX_MS)
    {
        word[0] = SLEEP_MAX_MS;
    }
}

static bool excluded(uint32_t nr)
{
    if (nr >= SYSCALL_COUNT)
    {
        return false;
    }
    return nr == SYSCALL_EXIT || nr == SYSCALL_DEBUG_EXIT || nr == SYSCALL_PLEDGE || nr == SYSCALL_DEBUG_FAULT ||
           nr == SYSCALL_GETKEY_WAIT || nr == SYSCALL_SPAWN || nr == SYSCALL_KILL ||
           syscall_types[nr].result == SYSCALL_KIND_NONE;
}

static uint32_t number(const char *text, uint32_t otherwise)
{
    if (!text || !*text)
    {
        return otherwise;
    }
    uint32_t n = 0;
    for (; *text >= '0' && *text <= '9'; text++)
    {
        n = n * 10 + (uint32_t)(*text - '0');
    }
    return n;
}

// "# call <n> <number and arguments in hex>": what the call is, before it is made.
static void note_call(int n, uint32_t nr, const uint32_t word[SYSCALL_TYPE_MAX_ARGS])
{
    static const char digits[] = "0123456789abcdef";
    char line[(SYSCALL_TYPE_MAX_ARGS + 1) * 9 + 1];
    int len = 0;
    for (int i = -1; i < SYSCALL_TYPE_MAX_ARGS; i++)
    {
        uint32_t v = i < 0 ? nr : word[i];
        line[len++] = ' ';
        for (int shift = 28; shift >= 0; shift -= 4)
        {
            line[len++] = digits[(v >> shift) & 15];
        }
    }
    line[len] = 0;
    tap_note_string("call", n, line);
}

int main(int argc, char const **argv)
{
    uint32_t seed = number(argc > 1 ? argv[1] : 0, 1);
    uint32_t calls = number(argc > 2 ? argv[2] : 0, 2000);
    bool verbose = argc > 3;
    rng = seed ? seed : 0x9E3779B9;
    tap_note("seed", (int)seed);
    int accepted = 0;

    for (uint32_t n = 0; n < calls; n++)
    {
        uint32_t nr;
        do
        {
            nr = below(SYSCALL_COUNT + PAST_TABLE);
        } while (excluded(nr));
        uint32_t word[SYSCALL_TYPE_MAX_ARGS];
        make_arguments(nr, word);
        struct raw_call call = {.eax = nr, .ebx = word[0], .ecx = word[1], .edx = word[2], .esi = word[3], .edi = word[4], .ebp = word[5]};
        if (verbose)
        {
            note_call((int)n, nr, word);
        }
        int res = raw_syscall(&call);
        // A call refuses a pointer it can't use with a negative result (docs/syscalls.md), except syscall 6: "other
        // failures return 0".
        if (refuse && nr != SYSCALL_PROCESS_LOAD_START && res >= 0)
        {
            if (!accepted++)
            {
                tap_note("accepted call", (int)n);
                tap_note("accepted number", (int)nr);
            }
        }
        if (nr == SYSCALL_MALLOC && res != 0)
        {
            keep((uint32_t)res, word[0]);
        }
        if ((nr == SYSCALL_FILE_OPEN || nr == SYSCALL_OPEN_LONG) && res >= 0)
        {
            last_fd = res;
        }
        if (n % PROGRESS_EVERY == PROGRESS_EVERY - 1)
        {
            tap_note("progress", (int)n + 1);
        }
    }
    tap_ok(true, "survived");
    if (accepted)
    {
        tap_fail("a pointer at memory the program does not own is refused", "a call returned success");
    }
    else
    {
        tap_ok(true, "a pointer at memory the program does not own is refused");
    }
    return tap_done();
}
