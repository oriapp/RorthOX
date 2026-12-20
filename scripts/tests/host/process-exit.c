/*
 * Host check of ending a process (scripts/tests/process-exit.sh): the real process.c, task.c,
 * elfloader.c and isr80h/process.c on the stand-ins of process-host.c.
 *
 * Each case loads blank.elf as the caller (slot 0, the only task), then a child into slot 1 with
 * two arguments, one more allocation and two open files, as an ELF file and as a flat binary, and
 * makes the child the running task and the keyboard process:
 *   refused  the child's file type is made invalid: process_terminate fails and changes nothing
 *            (the process, its task in the list, the current task, its page directory and user
 *            mappings, its allocations, open files, stack and program memory, the slots, the
 *            keyboard process, the heap); with the type put back it ends normally
 *   fault    process_terminate as a ring-3 fault calls it: "# end <path>" and no "# exit" line
 *   exit     syscall 9 with status 0, 7 and -1: the child ends and the caller runs, and the debug
 *            log has "# exit <status> <path>", then "# end <path>", and nothing else
 *   stop     syscall 9 with an invalid file type stops the kernel (PANIC) with nothing changed and
 *            never runs another task
 *   orphan   syscall 9 from a task its process doesn't own any more (the process's slot holds
 *            something else, or the process has another task) stops the kernel the same way,
 *            before ending anything
 *   revoke   one revocation of the child's allocations fails during process_terminate (each in
 *            turn): no allocation is left once the page directory is gone
 *   discard  a launch whose argument copy runs out of memory, with one revocation of the copies
 *            made so far failing (each allocation and each revocation in turn): nothing is left
 * After every end the heap, the task list, the slots, the open files and the keyboard process are
 * as before the child was loaded, the current task is the caller after an exit and none right
 * after process_terminate (the child was the running task), the page directory was destroyed before
 * any memory it maps was freed, nothing was freed twice or written after kfree, and no message
 * was printed (the shell reports a status now). Every case runs in its own process.
 *
 * Exit records and wait (syscall 40), with children of the caller started through process_load_spawn,
 * checked through wait alone:
 *   records  13 children end with statuses 100..112: the first is dropped (-ECHILD); wait takes one
 *            from the middle once (pid and status); a NULL status reaps; a status the caller
 *            doesn't own is -EFAULT and the record stays; once the set is full again, each new
 *            end drops the oldest record left, in the order the children ended, and every other
 *            record keeps its status
 *   live     wait for a running child: NOHANG gives 0 and writes nothing; pid 0, -1, an unknown
 *            flag are -EINVARG and a status the caller doesn't own -EFAULT (checked before anything else),
 *            the caller itself and a pid nobody has -ECHILD; once it ended with 3, wait gives its pid
 *            and 3, once
 *   woken    a blocking wait for A that B's end wakes blocks again, and gives A's status once A ends
 *   legacy   a child started like 6/7 leaves no record and can't be waited for, running or ended
 *   orphan   a running grandchild can't be waited for (-ECHILD); a child whose parent ended first
 *            leaves no record anywhere (the parent's own record stays with the caller)
 *   reused   a new process that gets the pid of a parent that ended is not the parent of its
 *            children (no wait, no record) and doesn't get the keyboard they took from it
 *   keys     the keyboard goes back to the process it was taken from, not to the parent: the caller
 *            gives it to P, P's background child B starts C, which takes it from P; when C ends P has
 *            it, when P ends the caller; a process whose giver has ended hands it to the lowest slot
 * Listing processes (syscall 41):
 *   list     the live processes in slot order with no gap for an ended one: pid, parent, console
 *            1-4, task state, the keyboard and leader flags and the file name cut to 31 characters,
 *            the rest of each entry zero; whole entries only, at most what the size allows, and the
 *            number alive as the result; a size below one entry is -EINVARG, a buffer the caller
 *            can't write for the entries it gets -EFAULT, and then nothing is written
 * Killing a process (process_kill, syscall 42), with a child of the caller as the target:
 *   state    the task is runnable, sleeping, waiting for a key, blocked on the child's own child_wait, blocked on
 *            another queue (a disk or filesystem lock wait), the target is exiting, or it has no task: the kill marks
 *            the process (kill_pending) and makes a sleeper and a key waiter runnable and takes a child waiter off
 *            its queue with the result WAIT_INTERRUPTED; it leaves the other queue's waiter blocked on its queue, and an
 *            exiting or task-less target entirely alone; saved registers never change, a second kill changes nothing
 *            and logs nothing (one log line per kill, none for an exiting or task-less target)
 *   exiting  a kill that comes while process_terminate closes the files (the step that may block) changes nothing
 *   syscall  kill: -ESRCH for pid 0, -1, INT_MIN and a pid nobody has, -EPERM for a console's shell, 0 and a runnable
 *            task for a sleeper, 0 and nothing for an exiting process, 0 and kill_pending on the caller itself
 *   wait     a wait killed while it blocks, while it was awake for another child's end (before it blocks again) or
 *            before it waits gives -EINTR with the caller runnable, off the queue and pending
 * Prints "process-exit host check: <failed> of <cases> cases failed".
 */
#include <limits.h>
#include <setjmp.h>
#include "host.h"
#include "kalloc.h"
#include "process-host.h"
#include "config.h"
#include "status.h"
#include "memory/memory.h"
#include "string/string.h"
#include "memory/paging/paging.h"
#include "fs/file.h"
#include "task/task.h"
#include "task/process.h"
#include "isr80h/syscall.h"
#include "../../../include/rorthox/process.h"

#define NOT_REACHED 10
#define BAD_TYPE 2

extern struct task *current_task;

static unsigned char blank[PROGRAM_FILE_ROOM];
static int blank_size;
// A flat binary: anything without the ELF magic.
static unsigned char raw[3 * PAGING_PAGE_SIZE + 100];
static char message[200];
static struct process *caller;
static struct host_snapshot baseline;
static struct command_argument args[3];

// Set by a stop case: PANIC checks that nothing changed before it ends the case.
static struct process *stop_child;
static struct host_snapshot stop_before;
static struct process stop_copy;
// The PANIC message a stop case expects, if it checks one.
static const char *stop_message;
static int unchanged(const char *what, struct process *child, const struct host_snapshot *before, const struct process *copy);

void __real_PANIC(const char *msg, const char *file, int line);
void __wrap_PANIC(const char *msg, const char *file, int line)
{
    printf("PANIC: %s\n", msg);
    int bad = stop_child && unchanged("stop: at the PANIC", stop_child, &stop_before, &stop_copy);
    if (stop_message && strncmp(msg, stop_message, 100))
    {
        printf("stop: PANIC message is not \"%s\"\n", stop_message);
        bad = 1;
    }
    fflush(0);
    _exit(bad ? 1 : 3);
}

static void copy_text(char *to, const char *from)
{
    while ((*to++ = *from++))
        ;
}

// The debug-port lines the kernel writes ("# exit", "# end"), in order.
static char debug_log[600];
static size_t debug_length;

void dbg_puts(const char *str)
{
    while (*str && debug_length + 1 < sizeof(debug_log))
    {
        debug_log[debug_length++] = *str++;
    }
    debug_log[debug_length] = 0;
}

void dbg_puts_printable(const char *str)
{
    for (; *str; str++)
    {
        char c[2] = { *str >= 0x20 && *str <= 0x7e ? *str : '?', 0 };
        dbg_puts(c);
    }
}

// The debug lines since the last call are exactly <want>.
static int debug_lines(const char *what, const char *want)
{
    int bad = strncmp(debug_log, want, sizeof(debug_log)) != 0;
    if (bad)
    {
        printf("%s: debug log \"%s\", expected \"%s\"\n", what, debug_log, want);
    }
    debug_length = 0;
    debug_log[0] = 0;
    return bad;
}

// The arguments of a launch: "child one" (or "child one two").
static struct command_argument *arguments(int count)
{
    static const char *const words[] = {"child", "one", "two"};
    for (int i = 0; i < count; i++)
    {
        copy_text(args[i].argument, words[i]);
        args[i].next = i + 1 < count ? &args[i + 1] : 0;
    }
    return &args[0];
}

// The caller in slot 0, running, with the keyboard; the baseline taken after it.
static void start(int elf)
{
    kalloc_init();
    kalloc_set_alignment(PAGING_PAGE_SIZE);
    host_reset();
    host_file_serve(blank, blank_size);
    caller = host_load_caller();
    host_reset();
    host_prints = 0;
    if (!host_snapshot_take(&baseline, message, sizeof(message)))
    {
        printf("baseline: %s\n", message);
        exit(2);
    }
    if (elf)
    {
        host_file_serve(blank, blank_size);
    }
    else
    {
        host_file_serve(raw, sizeof(raw));
    }
}

static struct process *setup(int elf)
{
    start(elf);
    struct process *child = 0;
    int res = process_load_with_arguments("0:/child", &child, arguments(2), RORTHOX_PLEDGE_ALL, 0);
    if (res < 0 || !child || process_get(1) != child ||
        child->filetype != (elf ? PROCESS_FILETYPE_ELF : PROCESS_FILETYPE_BINARY))
    {
        printf("could not load the child (%d)\n", res);
        exit(2);
    }
    void *extra = process_malloc(child, 100);
    int h1 = process_open_file(child, "0:/child", FILE_MODE_READ);
    int h2 = process_open_file(child, "0:/child", FILE_MODE_READ);
    if (!extra || h1 != 1 || h2 != 2 || host_paging_problems)
    {
        printf("could not set up the child (%p %d %d %d)\n", extra, h1, h2, host_paging_problems);
        exit(2);
    }
    process_switch(child);
    current_task = child->task;
    return child;
}

// A refused termination: everything the child had is still there, nothing else changed.
static int unchanged(const char *what, struct process *child, const struct host_snapshot *before, const struct process *copy)
{
    struct host_snapshot now;
    if (!host_snapshot_take(&now, message, sizeof(message)) || host_snapshot_compare(before, &now, message, sizeof(message)))
    {
        printf("%s: %s\n", what, message);
        return 1;
    }
    if (!kalloc_is_live(child) || memcmp(child, (void *)copy, sizeof(*copy)))
    {
        printf("%s: the process was freed or changed\n", what);
        return 1;
    }
    struct task *task = copy->task;
    if (!task || !kalloc_is_live(task) || task->process != child || !kalloc_is_live(task->page_directory) ||
        !kalloc_is_live(copy->stack) || !kalloc_is_live(copy->ptr))
    {
        printf("%s: the task, its page directory, the stack or the program memory is gone\n", what);
        return 1;
    }
    uint32_t *directory = task->page_directory->directory_entry;
    for (int i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        void *ptr = copy->allocations[i].ptr, *out = 0;
        if (ptr && (!kalloc_is_live(ptr) || paging_user_translate(directory, (uint32_t)(unsigned long)ptr, 1, &out) != 0))
        {
            printf("%s: allocation %d was freed or unmapped\n", what, i);
            return 1;
        }
    }
    if (host_paging_problems || host_prints || kalloc_bad_frees() || kalloc_poison_errors())
    {
        printf("%s: paging problem (%s), a message printed, bad kfree or write after kfree\n", what,
               host_paging_problems ? host_paging_problem : "none");
        return 1;
    }
    return 0;
}

// After an end: back to the baseline, the page directory gone before the memory it mapped. current
// is the current task to expect: NULL right after process_terminate of the running child (its
// stack works for nobody until the next task runs), the caller after an exit switched to it.
static int ended(const char *what, struct task *current)
{
    struct host_snapshot after, want = baseline;
    want.current_task = current;
    if (!host_snapshot_take(&after, message, sizeof(message)) || host_snapshot_compare(&want, &after, message, sizeof(message)))
    {
        printf("%s: %s\n", what, message);
        return 1;
    }
    if (host_paging_problems)
    {
        printf("%s: %s\n", what, host_paging_problem);
        return 1;
    }
    if (kalloc_bad_frees() || kalloc_poison_errors() || host_prints)
    {
        printf("%s: %d bad frees, %d writes after kfree, %d messages printed (none expected)\n", what,
               kalloc_bad_frees(), kalloc_poison_errors(), host_prints);
        return 1;
    }
    return 0;
}

static const char *kind(int elf) { return elf ? "ELF" : "flat binary"; }

static int refused_case(int elf)
{
    char what[80];
    host_snprintf(what, sizeof(what), "refused (%s)", kind(elf));
    struct process *child = setup(elf);
    child->filetype = BAD_TYPE;
    struct host_snapshot before;
    struct process copy;
    host_snapshot_take(&before, message, sizeof(message));
    memcpy(&copy, child, sizeof(copy));
    int res = process_terminate(child);
    if (res >= 0)
    {
        printf("%s: process_terminate returned %d for an invalid file type\n", what, res);
        return 1;
    }
    if (unchanged(what, child, &before, &copy))
    {
        return 1;
    }
    child->filetype = elf ? PROCESS_FILETYPE_ELF : PROCESS_FILETYPE_BINARY;
    res = process_terminate(child);
    if (res != 0)
    {
        printf("%s: with the type put back process_terminate returned %d\n", what, res);
        return 1;
    }
    return ended(what, NULL);
}

static int fault_case(int elf)
{
    char what[80], want[300];
    host_snprintf(what, sizeof(what), "fault (%s)", kind(elf));
    struct process *child = setup(elf);
    host_snprintf(want, sizeof(want), "# end %s\n", child->filename);
    debug_lines("fault: before", "");
    int res = process_terminate(child);
    if (res != 0)
    {
        printf("%s: process_terminate returned %d\n", what, res);
        return 1;
    }
    // A fault leaves no exit status: only "# end".
    if (debug_lines(what, want))
    {
        return 1;
    }
    return ended(what, NULL);
}

static int exit_case(int elf, int status)
{
    char what[80], want[300];
    host_snprintf(what, sizeof(what), "exit %d (%s)", status, kind(elf));
    struct process *child = setup(elf);
    // "# exit <status> <path>" before "# end <path>", once.
    host_snprintf(want, sizeof(want), "# exit %d %s\n# end %s\n", status, child->filename, child->filename);
    debug_lines("exit: before", "");
    struct task *next = caller->task;
    host_task_return_armed = 1;
    if (!setjmp(host_task_return_jump))
    {
        HOST_SYSCALL(exit, status);
        printf("%s: syscall 9 returned\n", what);
        return 1;
    }
    if (host_task_return_regs != &next->registers || host_switch_count < 1 ||
        host_switches[host_switch_count - 1] != next->page_directory)
    {
        printf("%s: the caller does not run next\n", what);
        return 1;
    }
    if (debug_lines(what, want))
    {
        return 1;
    }
    return ended(what, next);
}

static int stop_case(int elf)
{
    struct process *child = setup(elf);
    child->filetype = BAD_TYPE;
    host_snapshot_take(&stop_before, message, sizeof(message));
    memcpy(&stop_copy, child, sizeof(stop_copy));
    stop_child = child;
    host_task_return_armed = 1;
    if (!setjmp(host_task_return_jump))
    {
        HOST_SYSCALL(exit);
        printf("stop (%s): syscall 9 returned after a failed termination\n", kind(elf));
        return 1;
    }
    printf("stop (%s): another task runs after a failed termination\n", kind(elf));
    return 1;
}

// variant 0: the child's id names an empty slot; 1: the running task is a copy of the child's
// task, so the child points to another task.
static int orphan_case(int elf, int variant)
{
    static struct task stale;
    struct process *child = setup(elf);
    if (variant == 0)
    {
        child->id = RORTHOX_MAX_PROCESSES - 1;
    }
    else
    {
        memcpy(&stale, child->task, sizeof(stale));
        current_task = &stale;
    }
    host_snapshot_take(&stop_before, message, sizeof(message));
    memcpy(&stop_copy, child, sizeof(stop_copy));
    stop_child = child;
    stop_message = "exit: Invalid exiting task";
    host_task_return_armed = 1;
    if (!setjmp(host_task_return_jump))
    {
        HOST_SYSCALL(exit);
        printf("orphan (%s) %d: syscall 9 returned\n", kind(elf), variant);
        return 1;
    }
    printf("orphan (%s) %d: another task runs\n", kind(elf), variant);
    return 1;
}

static int revoke_case(int elf, int n)
{
    char what[80];
    host_snprintf(what, sizeof(what), "revoke (%s): revocation %d fails", kind(elf), n);
    struct process *child = setup(elf);
    host_fail_unmap_at = host_unmap_calls + n;
    int res = process_terminate(child);
    if (!host_unmap_failed)
    {
        return res == 0 && !ended(what, NULL) ? NOT_REACHED : 1;
    }
    if (res != 0)
    {
        printf("%s: process_terminate returned %d\n", what, res);
        return 1;
    }
    return ended(what, NULL);
}

static int discard_case(int elf, int combo)
{
    int n = combo / 4 + 1, m = combo % 4 + 1;
    char what[80];
    host_snprintf(what, sizeof(what), "discard (%s): allocation %d and revocation %d fail", kind(elf), n, m);
    start(elf);
    kalloc_fail_at(kalloc_calls() + n);
    host_fail_unmap_at = m;
    struct process *child = (struct process *)0x1234;
    int res = process_load_with_arguments("0:/child", &child, arguments(3), RORTHOX_PLEDGE_ALL, 0);
    if (!kalloc_failed() || !host_unmap_failed)
    {
        return NOT_REACHED;
    }
    if (res >= 0 || child != (struct process *)0x1234)
    {
        printf("%s: returned %d\n", what, res);
        return 1;
    }
    struct host_snapshot after;
    if (!host_snapshot_take(&after, message, sizeof(message)) || host_snapshot_compare(&baseline, &after, message, sizeof(message)))
    {
        printf("%s: %s\n", what, message);
        return 1;
    }
    if (host_paging_problems || kalloc_bad_frees() || kalloc_poison_errors())
    {
        printf("%s: paging problem (%s), %d bad frees, %d writes after kfree\n", what,
               host_paging_problems ? host_paging_problem : "none", kalloc_bad_frees(), kalloc_poison_errors());
        return 1;
    }
    return 0;
}

static int failed, cases, reached;

// A child of starter started the way spawn starts one (waitable), running, without the keyboard.
static struct process *spawn_child(struct process *starter)
{
    struct process_spawn_options options = {.environment = "", .environment_size = 0};
    struct process *child = 0;
    int res = process_load_spawn("0:/child", &child, arguments(2), RORTHOX_PLEDGE_ALL, starter, &options);
    if (res < 0 || !child || !child->waitable)
    {
        printf("could not spawn a child (%d)\n", res);
        exit(2);
    }
    return child;
}

// Ends process with status as syscall 9 or a fault would, then makes the caller the running task.
static void end_with(struct process *process, int status)
{
    process->exit_status = status;
    current_task = process->task;
    if (process_terminate(process) != 0)
    {
        printf("could not end pid %d\n", process->pid);
        exit(2);
    }
    current_task = caller->task;
}

// wait (syscall 40) as the running process waiter.
static int wait_as(struct process *waiter, int pid, uint32_t status, unsigned int flags)
{
    current_task = waiter->task;
    int res = (int)HOST_SYSCALL(wait, pid, status, flags);
    current_task = caller->task;
    return res;
}

static int wait_for(int pid, uint32_t status, unsigned int flags)
{
    return wait_as(caller, pid, status, flags);
}

// What a blocking wait does instead of switching to another task: the next of these children
// ends (as if it had run meanwhile), which must wake the caller. A wait that blocks once more than
// that fails the case.
static struct process *block_ends[2];
static int block_statuses[2], blocks, block_count;
// A process to kill while it waits (process_kill, as the keyboard or another process does), in place of ending a child;
// block_ends_too ends the first child as well, so the wait is woken for it and killed on its way to the next block
static struct process *block_kill;
static int block_ends_too;

void task_block_switch(uint32_t *save)
{
    if (block_kill)
    {
        if (blocks > 4)
        {
            printf("wait blocked again and again after a kill\n");
            fflush(0);
            _exit(1);
        }
        blocks++;
        if (block_ends_too)
        {
            end_with(block_ends[0], block_statuses[0]);
        }
        process_kill(block_kill, 1);
        return;
    }
    if (blocks >= block_count)
    {
        printf("wait blocked with no child left to end\n");
        fflush(0);
        _exit(1);
    }
    int i = blocks++;
    end_with(block_ends[i], block_statuses[i]);
}

static int expect_wait(const char *what, int res, int want)
{
    if (res != want)
    {
        printf("%s: wait returned %d, expected %d\n", what, res, want);
        return 1;
    }
    return 0;
}

// wait for pid gives pid and status (written to *box at at).
static int expect_status(const char *what, int *box, uint32_t at, int pid, int status, unsigned int flags)
{
    *box = 0x55aa;
    if (expect_wait(what, wait_for(pid, at, flags), pid))
    {
        return 1;
    }
    if (*box != status)
    {
        printf("%s: status %d, expected %d\n", what, *box, status);
        return 1;
    }
    return 0;
}

// Ends a new child of the caller with status, and returns its pid.
static int end_new_child(int status)
{
    struct process *child = spawn_child(caller);
    int pid = child->pid;
    end_with(child, status);
    return pid;
}

static int records_case(int unused, int unused2)
{
    start(1);
    int *box = process_malloc(caller, sizeof(int));
    if (!box)
    {
        return 2;
    }
    uint32_t at = (uint32_t)(unsigned long)box;
    int count = RORTHOX_MAX_PROCESSES + 1;
    int pids[RORTHOX_MAX_PROCESSES + 1];
    for (int i = 0; i < count; i++)
    {
        pids[i] = end_new_child(100 + i);
    }
    // A full set drops the oldest. One from the middle: its pid and status, once.
    if (expect_wait("records: the dropped first child", wait_for(pids[0], at, 0), -ECHILD) ||
        expect_status("records: the sixth child", box, at, pids[5], 105, 0) ||
        expect_wait("records: the sixth again", wait_for(pids[5], at, 0), -ECHILD) ||
        expect_wait("records: a NULL status", wait_for(pids[1], 0, 0), pids[1]) ||
        expect_wait("records: the second again", wait_for(pids[1], at, 0), -ECHILD))
    {
        return 1;
    }
    // A status the caller can't write: refused before anything else, the record stays.
    if (expect_wait("records: an unowned status", wait_for(pids[2], 0x100000, 0), -EFAULT) ||
        expect_status("records: then with a good status", box, at, pids[2], 102, 0))
    {
        return 1;
    }
    // 9 records are left (3, 4, 6..12). Three more ends fill the set without a drop; after that
    // each end drops the oldest left, in the order they ended (5 was taken: 3, 4, 6, 7).
    int news[RORTHOX_MAX_PROCESSES];
    for (int i = 0; i < 3; i++)
    {
        news[i] = end_new_child(200 + i);
    }
    int dropped[] = {3, 4, 6, 7};
    for (int i = 0; i < 4; i++)
    {
        news[3 + i] = end_new_child(203 + i);
        if (expect_wait("records: the oldest left, dropped", wait_for(pids[dropped[i]], at, 0), -ECHILD))
        {
            printf("records: after the end of new child %d\n", 3 + i);
            return 1;
        }
    }
    // Every other record is there with its status.
    for (int i = 8; i < count; i++)
    {
        if (expect_status("records: an old child", box, at, pids[i], 100 + i, 0))
        {
            return 1;
        }
    }
    for (int i = 0; i < 7; i++)
    {
        if (expect_status("records: a new child", box, at, news[i], 200 + i, RORTHOX_WAIT_NOHANG))
        {
            return 1;
        }
    }
    return 0;
}

static int live_case(int unused, int unused2)
{
    start(1);
    int *box = process_malloc(caller, sizeof(int));
    if (!box)
    {
        return 2;
    }
    uint32_t at = (uint32_t)(unsigned long)box;
    struct process *child = spawn_child(caller);
    int pid = child->pid;
    *box = 0x55;
    if (expect_wait("live: NOHANG", wait_for(pid, at, RORTHOX_WAIT_NOHANG), 0) || *box != 0x55 ||
        expect_wait("live: pid 0", wait_for(0, at, RORTHOX_WAIT_NOHANG), -EINVARG) ||
        expect_wait("live: pid -1", wait_for(-1, at, RORTHOX_WAIT_NOHANG), -EINVARG) ||
        expect_wait("live: flag 2", wait_for(pid, at, 2), -EINVARG) ||
        expect_wait("live: an unowned status", wait_for(pid, 0x100000, RORTHOX_WAIT_NOHANG), -EFAULT) ||
        expect_wait("live: the caller itself", wait_for(caller->pid, at, RORTHOX_WAIT_NOHANG), -ECHILD) ||
        expect_wait("live: a pid nobody has", wait_for(pid + 100, at, RORTHOX_WAIT_NOHANG), -ECHILD))
    {
        return 1;
    }
    end_with(child, 3);
    return expect_status("live: after its end", box, at, pid, 3, RORTHOX_WAIT_NOHANG) ||
           expect_wait("live: again", wait_for(pid, at, RORTHOX_WAIT_NOHANG), -ECHILD);
}

// A blocking wait that another child's end wakes blocks again until its own child ends.
static int woken_case(int unused, int unused2)
{
    start(1);
    int *box = process_malloc(caller, sizeof(int));
    if (!box)
    {
        return 2;
    }
    uint32_t at = (uint32_t)(unsigned long)box;
    struct process *a = spawn_child(caller);
    struct process *b = spawn_child(caller);
    int pid_a = a->pid, pid_b = b->pid;
    block_ends[0] = b;
    block_statuses[0] = 7;
    block_ends[1] = a;
    block_statuses[1] = 8;
    block_count = 2;
    if (expect_status("woken: the child waited for", box, at, pid_a, 8, 0))
    {
        return 1;
    }
    if (blocks != 2)
    {
        printf("woken: the wait blocked %d times, expected 2\n", blocks);
        return 1;
    }
    return expect_status("woken: the other child", box, at, pid_b, 7, RORTHOX_WAIT_NOHANG);
}

static int legacy_case(int unused, int unused2)
{
    start(1);
    struct process *child = 0;
    if (process_load_with_arguments("0:/child", &child, arguments(2), RORTHOX_PLEDGE_ALL, caller) < 0 || !child ||
        child->parent_pid != caller->pid || child->waitable)
    {
        printf("legacy: could not load the child\n");
        return 2;
    }
    int pid = child->pid;
    if (expect_wait("legacy: running", wait_for(pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD))
    {
        return 1;
    }
    end_with(child, 4);
    return expect_wait("legacy: ended", wait_for(pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD);
}

static int orphan_records_case(int unused, int unused2)
{
    start(1);
    int *box = process_malloc(caller, sizeof(int));
    if (!box)
    {
        return 2;
    }
    uint32_t at = (uint32_t)(unsigned long)box;
    struct process *parent = spawn_child(caller);
    struct process *child = spawn_child(parent);
    int parent_pid = parent->pid, pid = child->pid;
    // A running grandchild is not the caller's child.
    if (expect_wait("orphan: the running grandchild", wait_for(pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD))
    {
        return 1;
    }
    end_with(parent, 5);
    end_with(child, 6);
    return expect_wait("orphan: the grandchild", wait_for(pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD) ||
           expect_status("orphan: the parent", box, at, parent_pid, 5, RORTHOX_WAIT_NOHANG);
}

// The pid of a process that ended comes back for a new one (after 2^31 starts the pids wrap; the
// case gives it by hand): the new one is not the parent of the old one's children, and the
// keyboard taken from the old one doesn't go to it.
static int reused_pid_case(int unused, int unused2)
{
    start(1);
    struct process *parent = spawn_child(caller);
    process_switch(parent);
    struct process *child = spawn_child(parent);
    process_switch(child);
    int old = parent->pid, pid = child->pid;
    end_with(parent, 0);
    struct process *stranger = spawn_child(caller);
    stranger->pid = old;
    if (expect_wait("reused pid: the running orphan", wait_as(stranger, pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD))
    {
        return 1;
    }
    end_with(child, 9);
    if (process_current() == stranger)
    {
        printf("reused pid: the orphan handed the keyboard to the new process\n");
        return 1;
    }
    return expect_wait("reused pid: the ended orphan", wait_as(stranger, pid, 0, RORTHOX_WAIT_NOHANG), -ECHILD);
}

static int keys_case(int variant, int unused)
{
    start(1);
    struct process *p = spawn_child(caller);
    process_switch(p);
    struct process *b = spawn_child(p);
    struct process *c = spawn_child(b);
    // As syscall 7 from B does: it takes the keyboard from its owner, P.
    process_switch(c);
    if (variant == 0)
    {
        end_with(c, 0);
        if (process_current() != p)
        {
            printf("keys: C ended, the keyboard is not P's\n");
            return 1;
        }
        end_with(p, 0);
        if (process_current() != caller)
        {
            printf("keys: P ended, the keyboard is not the caller's\n");
            return 1;
        }
        return 0;
    }
    // P, which C took the keyboard from, ends first: then C hands it to the console's leader (the
    // caller, like the shell on console 1).
    end_with(p, 0);
    if (process_current() != c)
    {
        printf("keys: P ended without the keyboard, and it moved\n");
        return 1;
    }
    end_with(c, 0);
    if (process_current() != caller)
    {
        printf("keys: C ended after its giver, the keyboard is not the console leader's\n");
        return 1;
    }
    return 0;
}

// The console on the screen (kernel/arch/i686/tty.c): set by the consoles case
static int visible_console;
int vt_visible_console(void)
{
    return visible_console;
}

// Each console has its own keyboard owner: a program inherits its starter's console, takes only
// that console's keys, and when it ends they go back on that console (to the process it took
// them from, else to the console's leader, else to nobody), never to another console's process.
static int consoles_case(int variant, int unused)
{
    start(1);
    // A second console's shell: a leader on console 2 with the keys of console 2
    struct process *leader = spawn_child(caller);
    leader->console = 1;
    leader->console_leader = true;
    process_switch(leader);
    struct process *b = spawn_child(leader);
    struct process *c = spawn_child(b);
    if (b->console != 1 || c->console != 1)
    {
        printf("consoles: children are on consoles %d and %d, not on their starter's\n", b->console + 1, c->console + 1);
        return 1;
    }
    process_switch(b);
    process_switch(c);
    if (process_keyboard_owner(0) != caller || process_keyboard_owner(1) != c)
    {
        printf("consoles: a switch on console 2 moved console 1's keys\n");
        return 1;
    }
    visible_console = 0;
    struct process *front1 = process_current();
    visible_console = 1;
    struct process *front2 = process_current();
    if (front1 != caller || front2 != c)
    {
        printf("consoles: the keys of the console on the screen don't go to its owner\n");
        return 1;
    }
    if (variant == 0)
    {
        // B, which C took the keys from, ends first: C's keys then go to console 2's leader, not to
        // the lowest slot (the caller, on console 1)
        end_with(b, 0);
        end_with(c, 0);
        if (process_keyboard_owner(1) != leader || process_keyboard_owner(0) != caller)
        {
            printf("consoles: C ended after its giver, console 2's keys are not its leader's\n");
            return 1;
        }
        return 0;
    }
    // Console 2's leader ends first, then B and C: nobody gets console 2's keys, console 1 keeps its owner
    end_with(leader, 0);
    end_with(b, 0);
    end_with(c, 0);
    if (process_keyboard_owner(1) != NULL || process_keyboard_owner(0) != caller || process_current() != NULL)
    {
        printf("consoles: console 2 has no process left, but its keys go to pid %d\n",
               process_keyboard_owner(1) ? process_keyboard_owner(1)->pid : 0);
        return 1;
    }
    return 0;
}

// process_list (syscall 41) as the caller: n entries expected, in slot order.
static int list_as_caller(uint32_t at, uint32_t size)
{
    current_task = caller->task;
    return (int)HOST_SYSCALL(process_list, at, size);
}

static void list_entry(struct rorthox_process_info *info, const struct process *process, int console, int state, int flags,
                       const char *name)
{
    memset(info, 0, sizeof(*info));
    info->pid = process->pid;
    info->parent_pid = process->parent_pid;
    info->console = console;
    info->state = state;
    info->flags = flags;
    copy_text(info->name, name);
}

// Every byte of the count entries at box is as expected, and the bytes after them up to end are
// still 0x5a.
static int list_bytes(const char *what, const unsigned char *box, const struct rorthox_process_info *expected, int count,
                      size_t end)
{
    for (int i = 0; i < count; i++)
    {
        if (memcmp(box + i * sizeof(*expected), &expected[i], sizeof(*expected)))
        {
            const struct rorthox_process_info *got = (const void *)(box + i * sizeof(*expected));
            printf("%s: entry %d is pid %d parent %d console %d state %d flags %d \"%.32s\", expected pid %d parent %d "
                   "console %d state %d flags %d \"%s\" (and zero bytes after the name)\n",
                   what, i, got->pid, got->parent_pid, got->console, got->state, got->flags, got->name, expected[i].pid,
                   expected[i].parent_pid, expected[i].console, expected[i].state, expected[i].flags, expected[i].name);
            return 1;
        }
    }
    for (size_t i = count * sizeof(*expected); i < end; i++)
    {
        if (box[i] != 0x5a)
        {
            printf("%s: byte %zu after the entries was written\n", what, i);
            return 1;
        }
    }
    return 0;
}

// process_list: the live processes in slot order (a freed slot leaves no gap), each with its pid,
// parent, console (1-4), task state, keyboard and leader flags and its file name cut to 31
// characters; whole entries only, never more than size allows; refusals write nothing.
static int list_case(int unused, int unused2)
{
    start(1);
    enum
    {
        ROOM = 4
    };
    const size_t entry = sizeof(struct rorthox_process_info);
    unsigned char *box = process_malloc(caller, ROOM * entry);
    if (!box)
    {
        return 2;
    }
    uint32_t at = (uint32_t)(unsigned long)box;
    struct process *gone = spawn_child(caller);
    // A second console's shell, with that console's keys
    struct process *leader = spawn_child(caller);
    leader->console = 1;
    leader->console_leader = true;
    process_switch(leader);
    struct process *sleeper = spawn_child(caller);
    sleeper->task->state = TASK_SLEEPING;
    struct process *grandchild = spawn_child(sleeper);
    copy_text(grandchild->filename, "0:/bin/ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.ELF");
    end_with(gone, 0);

    struct rorthox_process_info expected[ROOM];
    list_entry(&expected[0], caller, 1, TASK_RUNNABLE, RORTHOX_PROCESS_KEYBOARD | RORTHOX_PROCESS_LEADER, "shell.elf");
    list_entry(&expected[1], leader, 2, TASK_RUNNABLE, RORTHOX_PROCESS_KEYBOARD | RORTHOX_PROCESS_LEADER, "child");
    list_entry(&expected[2], sleeper, 1, TASK_SLEEPING, 0, "child");
    list_entry(&expected[3], grandchild, 1, TASK_RUNNABLE, 0, "ABCDEFGHIJKLMNOPQRSTUVWXYZ01234");
    if (expected[1].parent_pid != caller->pid || expected[3].parent_pid != sleeper->pid)
    {
        printf("list: the children don't name their parents\n");
        return 1;
    }

    const struct
    {
        const char *what;
        uint32_t at, size;
        int result, entries;
    } calls[] = {
        {"list: room for all", at, ROOM * entry, ROOM, ROOM},
        {"list: room for two and a part", at, 3 * entry - 1, ROOM, 2},
        {"list: room for one", at, entry, ROOM, 1},
        {"list: a size of UINT32_MAX", at, UINT32_MAX, ROOM, ROOM},
        {"list: a size below one entry", at, entry - 1, -EINVARG, 0},
        {"list: a size of 0", at, 0, -EINVARG, 0},
        // Only what the call writes is checked: 4 entries from here run past the allocation
        {"list: a buffer too short for the entries", at + entry, UINT32_MAX, -EFAULT, 0},
        {"list: a buffer the caller doesn't own", 0x100000, ROOM * entry, -EFAULT, -1},
        {"list: a NULL buffer", 0, ROOM * entry, -EFAULT, -1},
    };
    for (unsigned i = 0; i < sizeof(calls) / sizeof(calls[0]); i++)
    {
        memset(box, 0x5a, ROOM * entry);
        int res = list_as_caller(calls[i].at, calls[i].size);
        if (res != calls[i].result)
        {
            printf("%s: process_list returned %d, expected %d\n", calls[i].what, res, calls[i].result);
            return 1;
        }
        if (list_bytes(calls[i].what, box, expected, calls[i].entries < 0 ? 0 : calls[i].entries, ROOM * entry))
        {
            return 1;
        }
    }
    return 0;
}

// ---- kill (process_kill, syscall 42): what it changes for each state of the target's task ----

// Kernel log calls (klog stands in for the kernel's; kalloc.c's is weak), to count what a kill logs
static int klog_calls;
void klog(int level, const char *subsys, const char *fmt, ...)
{
    (void)level, (void)subsys, (void)fmt;
    klog_calls++;
}

// A queue another kind of wait is on: the disk wait or the filesystem lock, not the target's own child_wait
static struct wait_queue other_queue;

// Makes the child's task wait on queue, the way wait_queue_block leaves it
static void park(struct process *child, struct wait_queue *queue)
{
    struct task *task = child->task;
    queue->head = queue->tail = task;
    task->wait_next = 0;
    task->waiting_on = queue;
    task->wait_timed = 0;
    task->wait_result = WAIT_WOKEN;
    task->state = TASK_BLOCKED;
}

// The kill of a target whose task is in <variant>: 0 runnable, 1 sleeping, 2 waiting for a key, 3 blocked on its
// child_wait, 4 blocked on another queue; then, by ending the target first, 5 a process that is exiting (blocked on
// child_wait, so a wrong wake would show) and 6 one with no task.
static int kill_state_case(int variant, int unused)
{
    start(1);
    struct process *child = spawn_child(caller);
    struct task *task = child->task;
    int state = TASK_RUNNABLE;
    int woken = 0, interrupted = 0, pending = 1;
    switch (variant)
    {
    case 1:
        task->state = state = TASK_SLEEPING;
        task->wake_tick = 4000;
        woken = 1;
        break;
    case 2:
        task->state = state = TASK_WAIT_KEY;
        woken = 1;
        break;
    case 3:
        park(child, &child->child_wait);
        state = TASK_BLOCKED;
        woken = interrupted = 1;
        break;
    case 4:
        park(child, &other_queue);
        state = TASK_BLOCKED;
        break;
    case 5:
        park(child, &child->child_wait);
        state = TASK_BLOCKED;
        child->exiting = true;
        pending = 0;
        break;
    case 6:
        child->task = 0;
        pending = 0;
        break;
    }
    struct registers registers = task->registers;
    uint32_t tick = task->wake_tick;
    // The second kill finds the same, whatever the first did: nothing more changes
    for (int round = 0; round < 2; round++)
    {
        int logged = klog_calls;
        int res = process_kill(child, 7 + round);
        if (res != 0)
        {
            printf("kill %d: process_kill returned %d\n", variant, res);
            return 1;
        }
        if (klog_calls - logged != (round == 0 ? pending : 0))
        {
            printf("kill %d round %d: %d log lines\n", variant, round, klog_calls - logged);
            return 1;
        }
        int want_state = woken ? TASK_RUNNABLE : state;
        if (child->kill_pending != pending || (variant == 5 ? !child->exiting : child->exiting) ||
            (variant != 6 && task->state != want_state) || caller->kill_pending || caller->exiting)
        {
            printf("kill %d round %d: kill_pending %d exiting %d state %d, expected pending %d, state %d\n", variant,
                   round, child->kill_pending, child->exiting, task->state, pending, want_state);
            return 1;
        }
    }
    if (variant != 6 && (memcmp(&registers, &task->registers, sizeof(registers)) || task->wake_tick != tick))
    {
        printf("kill %d: the task's saved registers or tick changed\n", variant);
        return 1;
    }
    // The wait: left (still blocked, still on its queue, result as it was) unless it is the child wait
    struct wait_queue *queue = variant == 3 || variant == 5 ? &child->child_wait : &other_queue;
    int on_queue = variant == 3 ? 0 : (variant == 4 || variant == 5);
    int result = interrupted ? WAIT_INTERRUPTED : WAIT_WOKEN;
    if (variant >= 3 && variant != 6 &&
        ((queue->head == task) != on_queue || (task->waiting_on == queue) != on_queue || task->wait_result != result))
    {
        printf("kill %d: queue head %p, waiting on %p, result %d\n", variant, (void *)queue->head,
               (void *)task->waiting_on, task->wait_result);
        return 1;
    }
    if (variant == 6)
    {
        child->task = task;
    }
    return 0;
}

// A kill that meets a process in process_terminate: it is exiting by the time its files are closed (the step that may
// block), so the kill changes nothing, and the process still ends.
static struct process *dying;
static int hook_calls, hook_bad;

static void kill_the_dying(void)
{
    struct task *task = dying->task;
    int state = task->state;
    hook_calls++;
    process_kill(dying, 7);
    hook_bad |= !dying->exiting || dying->kill_pending || task->state != state;
}

static int kill_exiting_case(int unused, int unused2)
{
    struct process *child = setup(1);
    child->task->state = TASK_SLEEPING;
    dying = child;
    host_fclose_hook = kill_the_dying;
    host_prints = 0;
    int res = process_terminate(child);
    host_fclose_hook = 0;
    if (res != 0 || hook_calls < 2 || hook_bad)
    {
        printf("kill exiting: terminate %d, %d file closes met a kill, a kill changed something: %d\n", res, hook_calls,
               hook_bad);
        return 1;
    }
    return ended("kill exiting", NULL);
}

// The syscall: -ESRCH for pids that name nobody, -EPERM for a console's shell, 0 and a pending kill otherwise
static int kill_syscall_case(int unused, int unused2)
{
    start(1);
    struct process *child = spawn_child(caller);
    struct process *leader = spawn_child(caller);
    leader->console_leader = true;
    child->task->state = TASK_SLEEPING;
    int pid = child->pid;
    int res;
    if ((res = HOST_SYSCALL(kill, 0)) != -ESRCH || (res = HOST_SYSCALL(kill, -1)) != -ESRCH ||
        (res = HOST_SYSCALL(kill, pid + 100)) != -ESRCH || (res = HOST_SYSCALL(kill, INT_MIN)) != -ESRCH)
    {
        printf("kill syscall: a pid nobody has gave %d, expected %d\n", res, -ESRCH);
        return 1;
    }
    if ((res = HOST_SYSCALL(kill, leader->pid)) != -EPERM || leader->kill_pending || child->kill_pending)
    {
        printf("kill syscall: a console's shell gave %d (-EPERM), pending %d %d\n", res, leader->kill_pending,
               child->kill_pending);
        return 1;
    }
    if ((res = HOST_SYSCALL(kill, pid)) != 0 || !child->kill_pending || child->task->state != TASK_RUNNABLE)
    {
        printf("kill syscall: a process gave %d, pending %d, state %d\n", res, child->kill_pending, child->task->state);
        return 1;
    }
    // One that is exiting: 0 and nothing changes; the caller itself: 0 and it is the one pending (isr80h_handler ends it)
    struct process *ending = spawn_child(caller);
    ending->exiting = true;
    if ((res = HOST_SYSCALL(kill, ending->pid)) != 0 || ending->kill_pending)
    {
        printf("kill syscall: an exiting process gave %d, pending %d\n", res, ending->kill_pending);
        return 1;
    }
    caller->console_leader = false;
    if ((res = HOST_SYSCALL(kill, caller->pid)) != 0 || !caller->kill_pending)
    {
        printf("kill syscall: the caller itself gave %d, pending %d\n", res, caller->kill_pending);
        return 1;
    }
    return 0;
}

// wait and a kill. variant 0: killed while it blocks (the wait gives -EINTR, which isr80h_handler keeps from ring 3);
// 1: killed while it was awake for another child's end, before it blocks again; 2: killed before it waits at all.
// None of them leaves the caller blocked or on the queue.
static int kill_wait_case(int variant, int unused)
{
    start(1);
    caller->console_leader = false; // a console's shell can't be killed (the keys end its program instead)
    struct process *child = spawn_child(caller);
    struct process *other = spawn_child(caller);
    int pid = child->pid;
    block_ends[0] = other;
    block_statuses[0] = 4;
    block_count = 1;
    if (variant == 2)
    {
        process_kill(caller, 7);
    }
    else
    {
        block_kill = caller;
        block_ends_too = variant == 1;
    }
    int *box = process_malloc(caller, sizeof(int));
    uint32_t at = (uint32_t)(unsigned long)box;
    int res = wait_for(pid, at, 0);
    if (res != -EINTR || !caller->kill_pending || caller->task->state != TASK_RUNNABLE || caller->child_wait.head ||
        caller->task->waiting_on)
    {
        printf("kill wait %d: wait returned %d (-EINTR), pending %d, state %d, queue %p\n", variant, res,
               caller->kill_pending, caller->task->state, (void *)caller->child_wait.head);
        return 1;
    }
    if (blocks != (variant == 2 ? 0 : 1))
    {
        printf("kill wait %d: blocked %d times\n", variant, blocks);
        return 1;
    }
    // The child it waited for is untouched
    return child->kill_pending || child->task->state != TASK_RUNNABLE;
}

// Run fn(a, b) in a child process; want is the exit status of a pass.
static void run(int (*fn)(int, int), int a, int b, int want, const char *name)
{
    fflush(0);
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("fork");
        exit(2);
    }
    if (pid == 0)
    {
        alarm(10); // a case that loops for ever (a wait that never blocks) fails
        int rc = fn(a, b);
        fflush(0);
        _exit(rc);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == NOT_REACHED)
    {
        return;
    }
    cases++;
    reached++;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != want)
    {
        failed++;
        printf("FAIL %s %d %d (status %#x)\n", name, a, b, status);
    }
}

static int refused(int elf, int unused) { return refused_case(elf); }
static int fault(int elf, int unused) { return fault_case(elf); }
static int exit_(int elf, int status) { return exit_case(elf, status); }
static int stop(int elf, int unused) { return stop_case(elf); }

int main(int argc, char **argv)
{
    int fd = argc == 2 ? open(argv[1], O_RDONLY) : -1;
    blank_size = fd < 0 ? -1 : read(fd, blank, sizeof(blank));
    if (blank_size < 52 || blank_size == sizeof(blank))
    {
        printf("usage: process-exit blank.elf\n");
        return 2;
    }
    close(fd);
    for (unsigned i = 0; i < sizeof(raw); i++) raw[i] = (unsigned char)(0x90 + i % 7);

    for (int elf = 0; elf < 2; elf++)
    {
        run(refused, elf, 0, 0, "refused");
        run(fault, elf, 0, 0, "fault");
        run(exit_, elf, 0, 0, "exit");
        run(exit_, elf, 7, 0, "exit");
        run(exit_, elf, -1, 0, "exit");
        run(exit_, elf, INT_MIN, 0, "exit");
        run(stop, elf, 0, 3, "stop");
        run(orphan_case, elf, 0, 3, "orphan");
        run(orphan_case, elf, 1, 3, "orphan");
        reached = 0;
        for (int n = 1; n <= 16; n++) run(revoke_case, elf, n, 0, "revoke");
        if (reached < 4)
        {
            printf("FAIL revoke (%s): only %d revocations failed, expected one for each of the 4 allocations\n", kind(elf), reached);
            failed++;
        }
        reached = 0;
        for (int combo = 0; combo < 4 * 40; combo++) run(discard_case, elf, combo, 0, "discard");
        if (reached < 3)
        {
            printf("FAIL discard (%s): only %d launches had both failures\n", kind(elf), reached);
            failed++;
        }
        printf("%s: %d discard cases with both failures\n", kind(elf), reached);
    }
    run(records_case, 0, 0, 0, "records");
    run(live_case, 0, 0, 0, "live");
    run(woken_case, 0, 0, 0, "woken");
    run(legacy_case, 0, 0, 0, "legacy");
    run(orphan_records_case, 0, 0, 0, "orphan records");
    run(reused_pid_case, 0, 0, 0, "reused pid");
    run(keys_case, 0, 0, 0, "keys");
    run(keys_case, 1, 0, 0, "keys");
    run(consoles_case, 0, 0, 0, "consoles");
    run(consoles_case, 1, 0, 0, "consoles");
    run(list_case, 0, 0, 0, "list");
    for (int variant = 0; variant <= 6; variant++)
        run(kill_state_case, variant, 0, 0, "kill state");
    run(kill_exiting_case, 0, 0, 0, "kill exiting");
    run(kill_syscall_case, 0, 0, 0, "kill syscall");
    for (int variant = 0; variant <= 2; variant++)
        run(kill_wait_case, variant, 0, 0, "kill wait");
    printf("process-exit: kill cases run\n");
    printf("process-exit host check: %d of %d cases failed\n", failed, cases);
    return failed != 0;
}
