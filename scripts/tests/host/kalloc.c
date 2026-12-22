#define _GNU_SOURCE
#include "kalloc.h"
#include "host-rtc.h"
#include "status.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define ARENA_SIZE (64 * 1024 * 1024)
#define MAX_ALLOCS 32768

// Built with AddressSanitizer, the arena is poisoned except for the live blocks (exactly size bytes
// each), with a gap of at least 16 bytes after every block: a read or write past a block, or of a
// freed one, is a report like it would be on a malloc'd buffer.
#if defined(__SANITIZE_ADDRESS__)
#define KALLOC_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KALLOC_ASAN 1
#endif
#endif
#ifdef KALLOC_ASAN
void __asan_poison_memory_region(const volatile void *addr, size_t size);
void __asan_unpoison_memory_region(const volatile void *addr, size_t size);
#define REDZONE 16
#define NO_ASAN __attribute__((no_sanitize("address")))
#else
#define __asan_poison_memory_region(addr, size) ((void)0)
#define __asan_unpoison_memory_region(addr, size) ((void)0)
#define REDZONE 0
#define NO_ASAN
#endif

struct allocation
{
    unsigned char *ptr;
    size_t size;
    int live;
};

static unsigned char *arena;
static size_t arena_used;
static struct allocation allocs[MAX_ALLOCS];
static const void *callers[MAX_ALLOCS];
static int alloc_count;
static int call_count;
static int fail_at;
static int fail_happened;
static int bad_frees;
static size_t alignment = 16;
static size_t guard_size;
static int guard_where;
static int guard_call;
static int exhausted;
static size_t handed_out;

void kalloc_init(void)
{
    if (!arena)
    {
        // Below 2 GiB, so (int)pointer keeps the value and stays positive.
        arena = mmap(NULL, ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        if (arena == MAP_FAILED || (uintptr_t)arena + ARENA_SIZE > 0x7fffffffu)
        {
            fprintf(stderr, "kalloc: no memory below 2 GiB\n");
            exit(2);
        }
        __asan_poison_memory_region(arena, ARENA_SIZE);
    }
    // Blocks still live from the last run are not accessible any more.
    __asan_poison_memory_region(arena, arena_used);
    arena_used = 0;
    exhausted = 0;
    handed_out = 0;
    alloc_count = 0;
    call_count = 0;
    fail_at = 0;
    fail_happened = 0;
    bad_frees = 0;
    alignment = 16;
    guard_size = 0;
    guard_where = KALLOC_GUARD_NONE;
    guard_call = 0;
}

void kalloc_set_alignment(size_t align)
{
    if (align < 16 || (align & (align - 1)))
    {
        fprintf(stderr, "kalloc: bad alignment %zu\n", align);
        exit(2);
    }
    alignment = align;
}

NO_ASAN void kalloc_fill_unused(const void *pattern, size_t size, size_t bytes)
{
    if (!arena || size == 0 || arena_used + bytes > ARENA_SIZE)
    {
        fprintf(stderr, "kalloc: cannot fill %zu unused bytes\n", bytes);
        exit(2);
    }
    // Plain stores: the bytes are not accessible while they belong to no block.
    for (size_t i = 0; i < bytes; i++)
    {
        ((volatile unsigned char *)arena)[arena_used + i] = ((const unsigned char *)pattern)[i % size];
    }
}

size_t kalloc_handed_out(void)
{
    return handed_out;
}

int kalloc_exhausted(void)
{
    return exhausted;
}

void kalloc_guard_next(size_t size, int where)
{
    guard_size = size;
    guard_where = where;
    guard_call = 0;
}

int kalloc_guard_call(void)
{
    return guard_call;
}

// size bytes on pages of their own between two PROT_NONE pages, below 2 GiB like the arena.
static unsigned char *guarded(size_t size)
{
    size_t pages = (size + 4095) / 4096;
    unsigned char *base = mmap(NULL, (pages + 2) * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (base == MAP_FAILED || (uintptr_t)base + (pages + 2) * 4096 > 0x7fffffffu ||
        mprotect(base + 4096, pages * 4096, PROT_READ | PROT_WRITE) != 0)
    {
        fprintf(stderr, "kalloc: no guarded memory below 2 GiB\n");
        exit(2);
    }
    return guard_where == KALLOC_GUARD_BELOW ? base + 4096 : base + 4096 + pages * 4096 - size;
}

void kalloc_fail_at(int n)
{
    fail_at = n;
    fail_happened = 0;
}

int kalloc_failed(void)
{
    return fail_happened;
}

int kalloc_calls(void)
{
    return call_count;
}

static struct allocation *find(const void *ptr)
{
    for (int i = 0; i < alloc_count; i++)
    {
        if (allocs[i].ptr == ptr)
        {
            return &allocs[i];
        }
    }
    return NULL;
}

int kalloc_live(void)
{
    int n = 0;
    for (int i = 0; i < alloc_count; i++)
    {
        n += allocs[i].live;
    }
    return n;
}

int kalloc_is_live(const void *ptr)
{
    struct allocation *a = find(ptr);
    return a && a->live;
}

long kalloc_size(const void *ptr)
{
    struct allocation *a = find(ptr);
    return a && a->live ? (long)a->size : -1;
}

void *kalloc_live_at(int i)
{
    for (int j = 0; j < alloc_count; j++)
    {
        if (allocs[j].live && i-- == 0)
        {
            return allocs[j].ptr;
        }
    }
    return NULL;
}

int kalloc_live_overlapping(const void *start, const void *end, void **bases, int max)
{
    int n = 0;
    for (int j = 0; j < alloc_count && n < max; j++)
    {
        const unsigned char *base = allocs[j].ptr;
        if (allocs[j].live && base < (const unsigned char *)end && base + allocs[j].size > (const unsigned char *)start)
        {
            bases[n++] = allocs[j].ptr;
        }
    }
    return n;
}

int kalloc_bad_frees(void)
{
    return bad_frees;
}

NO_ASAN int kalloc_poison_errors(void)
{
    int n = 0;
    for (int i = 0; i < alloc_count; i++)
    {
        if (allocs[i].live)
        {
            continue;
        }
        for (size_t j = 0; j < allocs[i].size; j++)
        {
            if (allocs[i].ptr[j] != KALLOC_POISON)
            {
                n++;
                break;
            }
        }
    }
    return n;
}

const char *kalloc_caller(int n)
{
    Dl_info info;
    if (n < 1 || n > call_count || n > MAX_ALLOCS || !callers[n - 1])
    {
        return "?";
    }
    if (dladdr(callers[n - 1], &info) && info.dli_sname)
    {
        return info.dli_sname;
    }
    return "?";
}

static void *allocate(size_t size, const void *caller)
{
    call_count++;
    if (call_count <= MAX_ALLOCS)
    {
        callers[call_count - 1] = caller;
    }
    if (call_count == fail_at)
    {
        fail_happened = 1;
        return NULL;
    }
    // The kernel heap hands out whole 4 KiB blocks; size 0 gets nothing (K3).
    if (size == 0)
    {
        return NULL;
    }
    size_t start = (arena_used + REDZONE + alignment - 1) & ~(alignment - 1);
    size_t rounded = (size + 15) & ~(size_t)15;
    if (alloc_count == MAX_ALLOCS || start + rounded > ARENA_SIZE)
    {
        // Refused like a full heap; kalloc_exhausted() tells a harness that the input only ran out of test arena.
        exhausted = 1;
        return NULL;
    }
    struct allocation *a = &allocs[alloc_count++];
    a->size = size;
    a->live = 1;
    if (guard_where != KALLOC_GUARD_NONE && !guard_call && size == guard_size)
    {
        a->ptr = guarded(size);
        guard_call = call_count;
    }
    else
    {
        a->ptr = arena + start;
        arena_used = start + rounded;
        handed_out += rounded;
    }
    // Not zeroed for kmalloc: fill with a pattern that is neither 0 nor the poison.
    __asan_unpoison_memory_region(a->ptr, size);
    memset(a->ptr, 0x5A, size);
    return a->ptr;
}

void *kmalloc(size_t size)
{
    return allocate(size, __builtin_return_address(0));
}

void *kzalloc(size_t size)
{
    void *ptr = allocate(size, __builtin_return_address(0));
    if (ptr)
    {
        memset(ptr, 0, size);
    }
    return ptr;
}

void kfree(void *ptr)
{
    // The kernel heap ignores NULL (and anything outside the heap) since K4.
    if (!ptr)
    {
        return;
    }
    struct allocation *a = find(ptr);
    if (!a || !a->live)
    {
        bad_frees++;
        return;
    }
    a->live = 0;
    memset(a->ptr, KALLOC_POISON, a->size);
    if (a->ptr >= arena && a->ptr < arena + ARENA_SIZE)
    {
        __asan_poison_memory_region(a->ptr, a->size);
    }
}

// The kernel heap records allocation sizes only with CONFIG_HEAP_CHECKS; here every live
// allocation has its size.
size_t kheap_allocation_size(void *ptr)
{
    struct allocation *a = find(ptr);
    return a && a->live ? a->size : 0;
}

// Every host check that links kernel/task/process.c links this file too. process_terminate logs
// "# end <path>" to the debug port; most host checks don't need the line. Weak, so a check can
// capture the lines with its own.
__attribute__((weak)) void dbg_puts(const char *str) {}
__attribute__((weak)) void dbg_puts_printable(const char *str) {}
// The same for the protocol lines ("# end <path>", "# exit", "# fault"): a check that reads them
// links the real kernel/klog/protocol.c. (The kind is enum protocol_kind, an int.)
__attribute__((weak)) void protocol_line(int kind, const char *value, const char *text) {}
// process_free asserts that its revocation needs no table copy; checks without kernel/arch/i686/memory/paging
// or the paging stand-ins of process-host.c have no tables to look at.
struct paging_4gb_chunk;
__attribute__((weak)) _Bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end)
{
    return 1;
}

// kernel/task/task.c asserts that interrupts are off in task_next, as they are in the kernel.
int irqs_disabled(void) { return 1; }

// What else kernel/task/task.c calls outside its own file (idt.c, kstack.c, task.asm). No check
// here blocks a task; one that does (wait-queue) brings its own switch. Weak, so the real ones or
// a check's own win.
__attribute__((weak)) int irq_callback_running(void)
{
    return 0;
}
__attribute__((weak)) void irq_callback_abandon(void)
{
}
__attribute__((weak)) void syscall_record_save(void *record)
{
}
__attribute__((weak)) void syscall_record_restore(const void *record)
{
}
__attribute__((weak)) void task_kernel_stack_check_running(void)
{
}
__attribute__((weak)) void task_kernel_stack_check_own(const void *task)
{
}
__attribute__((weak)) void task_block_switch(uint32_t *save)
{
    abort();
}
__attribute__((weak)) void task_kernel_resume(uint32_t esp)
{
    abort();
}
// A killed process's end (task_enter_user, isr80h_handler): no host check kills one.
__attribute__((weak)) void task_call_on_own_stack(uint32_t stack_top, void (*function)(void))
{
    abort();
}
__attribute__((weak)) void process_kill_exit(void)
{
    abort();
}
// kill (syscall 42) for the checks that link kernel/isr80h/process.c without kernel/task/process.c.
struct process;
__attribute__((weak)) int process_kill(struct process *process, int killer_pid)
{
    return 0;
}
// process_kill (kernel/task/process.c) for the checks that link it without task.c.
struct task;
__attribute__((weak)) void task_interrupt(struct task *task)
{
    abort();
}

// process.c, streamer.c and fat16.c write kernel log lines; the host checks don't need them. Weak, so a
// check that links the real kernel/klog/klog.c gets that one.
__attribute__((weak)) void klog(int level, const char *subsys, const char *fmt, ...) {}
// Their arguments name the status codes; a check that reads the names links kernel/klog/errname.c.
__attribute__((weak)) const char *errname(int err) { return "E?"; }
__attribute__((weak)) const char *errmsg(int err) { return "unknown error"; }
// kernel/isr80h/process.c hands each program it starts to the syscall tracer (kernel/isr80h/trace.c).
struct process;
__attribute__((weak)) void trace_process_start(struct process *process, const struct process *parent) {}
// kernel/isr80h/file.c and fs.c check an open's mode against the promises (kernel/isr80h/pledge.c).
__attribute__((weak)) void pledge_check_open(uint32_t nr, int mode) {}
// kernel/isr80h/process.c's exit clears the running syscall's record (kernel/interrupt/interrupt.c).
__attribute__((weak)) void syscall_record_end(void) {}
// kernel/task/process.c's process_switch hands a waiting new keyboard owner its next key
// (kernel/keyboard/keyboard.c).
__attribute__((weak)) void keyboard_wake_waiter(struct process *process)
{
}
// kernel/task/process.c keeps each process's current directory with kernel/fs/path.c, and reads
// user paths through kernel/task/task.c; checks that need them link the real ones (path-resolve).
__attribute__((weak)) int path_is_normal(const char *path)
{
    return 1;
}
__attribute__((weak)) int path_resolve(const char *cwd, const char *in, char *out, size_t out_size)
{
    return -EINVARG;
}
// kernel/isr80h/process.c's spawn refuses the root by name before it parses the path (kernel/fs/file.c).
__attribute__((weak)) int file_path_is_root(const char *path)
{
    return 0;
}
// kernel/task/task.h's user pointer: one word, passed by value.
struct user_ptr
{
    uint32_t addr;
};
struct task;
__attribute__((weak)) int task_copy_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size)
{
    return -EINVARG;
}
// kernel/isr80h/process.c's get_environment checks the whole buffer first; a check that copies to
// user memory links the real one or a stand-in of its own.
__attribute__((weak)) int task_validate_user_span(struct task *task, struct user_ptr span, uint32_t size, int write)
{
    return -EINVARG;
}
// kernel/isr80h/fs.c's chdir, for the checks that link it without kernel/task/process.c.
__attribute__((weak)) int process_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size)
{
    return -EINVARG;
}
__attribute__((weak)) void process_set_cwd(struct process *process, const char *path)
{
}
// kernel/task/process.c gives each process an environment with kernel/task/environment.c; checks that
// need it link the real one (environment-block). Here every process gets an empty one.
__attribute__((weak)) int environment_validate(const char *block, size_t length)
{
    return 0;
}
__attribute__((weak)) int environment_default(char *out, size_t size)
{
    return 0;
}
// kernel/isr80h/process.c's spawn checks the path with kernel/fs/pparser.c's long-name rules and
// parses the argument block with kernel/task/args.c; checks that need them link the real ones
// (spawn-blocks). Here both refuse.
struct path_root;
__attribute__((weak)) struct path_root *pathparser_parse_extended(const char *path, int allow_root)
{
    return (struct path_root *)(intptr_t)-EINVARG;
}
__attribute__((weak)) void pathparser_free_extended(struct path_root *root)
{
}
struct command_argument;
__attribute__((weak)) int argument_block_parse(const char *block, size_t length, struct command_argument *nodes, int max)
{
    return -EINVARG;
}
// spawn's load, for the checks that link kernel/isr80h/process.c without kernel/task/process.c.
struct process_spawn_options;
__attribute__((weak)) int process_load_spawn(const char *filename, struct process **process, struct command_argument *root_argument,
                                             uint32_t promises, const struct process *starter,
                                             const struct process_spawn_options *options)
{
    return -EINVARG;
}
// spawn asks for the keyboard owner of the caller's console (kernel/task/process.c) when the load succeeds.
__attribute__((weak)) struct process *process_keyboard_owner(int console)
{
    return 0;
}
// The consoles (kernel/arch/x86/tty.c) for the checks that link process.c, idt.c or pledge.c
// without tty.c: console 1 is on the screen, and lines about ended processes go nowhere.
__attribute__((weak)) int vt_visible_console(void)
{
    return 0;
}
__attribute__((weak)) int vt_show(int console)
{
    return 0;
}
// A line for a process that has just ended goes to the screen through print, like the kernel's: a check that
// counts prints (host_prints) sees it. Checks that define no print get nothing.
__attribute__((weak)) void print(const char *str);
__attribute__((weak)) void vt_write_to(int console, const char *str)
{
    if (print)
    {
        print(str);
    }
}
// kernel/isr80h/process.c's sleep sets the waiting task's result (kernel/arch/i686/syscall.c); a
// check that runs a sleep links the real one.
struct task;
__attribute__((weak)) void arch_task_set_return(struct task *task, intptr_t value)
{
}
// The filesystem lock (kernel/fs/file.c) for the checks that link task.c or process.c without
// file.c, and what file.c needs of task.c for the checks that link it without task.c: no other
// task, so the lock is never contended and nobody waits.
__attribute__((weak)) void fs_lock(void)
{
}
__attribute__((weak)) void fs_unlock(void)
{
}
__attribute__((weak)) int fs_lock_held_by(const struct task *task)
{
    return 0;
}
__attribute__((weak)) struct task *fs_lock_owner(int *depth)
{
    *depth = 0;
    return 0;
}
__attribute__((weak)) struct task *task_current(void)
{
    return 0;
}
struct wait_queue;
__attribute__((weak)) int wait_queue_block(struct wait_queue *queue, const uint32_t *deadline)
{
    abort();
}
__attribute__((weak)) struct task *wake_up_one(struct wait_queue *queue)
{
    return 0;
}
// kernel/task/process.c wakes a parent waiting for its children (wait, syscall 40); nobody waits here.
__attribute__((weak)) int wake_up_all(struct wait_queue *queue)
{
    return 0;
}
// wait's records and the pid lookup (kernel/task/process.c), for the checks that link
// kernel/isr80h/process.c without it: no records and no processes.
__attribute__((weak)) int process_find_exit(const struct process *parent, int pid)
{
    return -1;
}
__attribute__((weak)) void process_remove_exit(struct process *parent, int index)
{
}
__attribute__((weak)) struct process *process_find_pid(int pid)
{
    return 0;
}
// process_list (syscall 41) for the same checks: no processes.
struct rorthox_process_info;
__attribute__((weak)) int process_list_info(struct rorthox_process_info *list)
{
    return 0;
}
// The lock's asserts (kernel/fs/file.c) for the checks that don't catch a PANIC themselves: a
// broken rule ends the check.
__attribute__((weak)) void PANIC(const char *msg, const char *file, int line)
{
    fprintf(stderr, "PANIC: %s at %s:%d\n", msg, file, line);
    abort();
}

// kernel/fs/fat/fat16.c stamps files with kernel/time/rtc/rtc.c's clock. Here the clock answers
// host_rtc_result (-EIO until a check sets it) and, on 0, host_rtc_time; host_rtc_reads counts
// the calls (host-rtc.h). Weak, so a check can bring the real rtc.c or its own.
struct rorthox_time host_rtc_time;
int host_rtc_result = -EIO;
int host_rtc_reads;
__attribute__((weak)) int rtc_read(struct rorthox_time *out)
{
    host_rtc_reads++;
    if (host_rtc_result == 0)
    {
        *out = host_rtc_time;
    }
    return host_rtc_result;
}
