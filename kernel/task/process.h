#ifndef PROCESS_H
#define PROCESS_H

#include <stdint.h>
#include <stdbool.h>

#include "task.h"
#include "config.h"
#include "fs/policy.h"
#include "fs/pparser.h"
#include "../../include/rorthox/file.h"
#include "../../include/rorthox/process.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PROCESS_FILETYPE_ELF 0
#define PROCESS_FILETYPE_BINARY 1

typedef unsigned char PROCESS_FILETYPE;
struct process_allocation
{
    void *ptr;
    size_t size;
};

struct command_argument
{
    char argument[RORTHOX_COMMAND_ARGUMENT_SIZE];
    // In a program's list (syscall 7) the user address of the next node; in the kernel's copy of
    // the list the kernel pointer to it. Both as wide as a pointer, so the layout is the program's.
    union
    {
        struct command_argument *next;
        user_addr_t user_next;
    };
};
_Static_assert(sizeof(user_addr_t) == sizeof(struct command_argument *), "a user address is as wide as a pointer");

_Static_assert(RORTHOX_MAX_COMMAND_ARGUMENTS > 0 && RORTHOX_MAX_COMMAND_ARGUMENTS < RORTHOX_MAX_PROGRAM_ALLOCATIONS,
    "command arguments must leave an allocation slot for argv");
_Static_assert(RORTHOX_MAX_COMMAND_ARGUMENTS <= (UINT32_MAX - (PAGING_PAGE_SIZE - 1)) / sizeof(struct command_argument),
    "command snapshot and its page rounding must fit the allocation size");

// What syscall 8 writes: argv is the user address of an array of argc user addresses.
struct process_arguments
{
    int argc;
    user_addr_t argv;
};

// A traced program's name with its NUL (syscall 29 and the boot word strace=).
#define PROCESS_TRACE_PROGRAM_SIZE 32

struct process
{
    // The process ID
    uint16_t id;
    
    char filename[RORTHOX_MAX_PATH];
    
    // The main process task
    struct task *task;

    // The memory (malloc) allocations of the process
    struct process_allocation allocations[RORTHOX_MAX_PROGRAM_ALLOCATIONS]; // We will be able to free all allocations for the program

    PROCESS_FILETYPE filetype;

    union
    {
        // The physical pointer to the process memory.
        void *ptr;
        struct elf_file *elf_file;
    };

    // The physical pointer to the stack memory.
    void *stack;

    // The size of the data pointed to by "ptr".
    uint32_t size;

    // Unread keys: RORTHOX_KEYBOARD_BUFFER_SIZE entries, each a byte (1-255) or a RORTHOX_KEY_* value
    struct keyboard_buffer
    {
        uint16_t buffer[RORTHOX_KEYBOARD_BUFFER_SIZE];
        int tail;
        int head;
    } keyboard;

    // The arguments of the process
    struct process_arguments arguments;

    // Local handles 1..16 map to private VFS descriptors; zero means a free slot.
    int files[RORTHOX_FILE_MAX_OPEN];

    // Page-rounded charges for live process allocations, including argv.
    uint32_t heap_used_bytes;

    // The status the process ends with: what it passed to syscall 9, -EFAULT for a CPU fault,
    // -EPERM for a pledge violation (0 until then). process_terminate copies it into the parent's
    // exits ring (a waitable child with a live parent) before it frees the process.
    int exit_status;

    // The syscall tracer (CONFIG_SYSCALL_TRACE, kernel/isr80h/trace.c): traced is decided when the
    // process is loaded and only goes off when trace_lines, the lines logged for it, reach the
    // tracer's budget; trace_program is the name syscall 29 asked for, for the programs this process
    // starts (they inherit it). All stay 0 without the tracer.
    bool traced;
    char trace_program[PROCESS_TRACE_PROGRAM_SIZE];
    uint32_t trace_lines;

    // The categories of syscalls the process may make (RORTHOX_PLEDGE_* bits, kernel/isr80h/pledge.c):
    // set at load from the starter's set (all for the first program), and only narrowed by syscall 30.
    uint32_t promises;

    // The current directory (syscalls 35 and 36): always absolute and normal (path_is_normal),
    // the starter's at load, 0:/ for the first program.
    char cwd[RORTHOX_FS_PATH_MAX];

    // The environment (syscall 37 get_environment): environment_size bytes of NAME=VALUE strings,
    // each with its NUL. Set at load (the starter's for 6/7, the default for the first program) and
    // never changed after, so it always passes environment_validate.
    char environment[RORTHOX_ENVIRONMENT_SIZE];
    uint16_t environment_size;

    // The process id (syscall 38 getpid): unique among live processes and >= 1, given when the
    // process is published (process_alloc_pid). id above is only its slot. parent_pid is the pid of
    // the process that started it, 0 for the first program and once that process has ended.
    int pid;
    int parent_pid;

    // Started by spawn (syscall 39): only such a child leaves an exit record for wait (syscall 40).
    // Children of 6 and 7 name their parent too but leave none.
    bool waitable;
    // The pid of the process that had the keyboard when this one took it (process_switch), 0 for
    // none or once that process has ended: the keyboard goes back there when this one ends.
    int keyboard_from_pid;

    // The exit records of this process's waitable children that ended and that wait hasn't read
    // yet: a ring of exits_count records, the oldest at exits_head. A full ring drops the oldest.
    // Written by process_terminate (IF=0, after the child is unlinked), read by this process's own
    // wait. child_wait is where its wait blocks until a child ends.
    struct child_exit
    {
        int pid;
        int status;
    } exits[RORTHOX_MAX_PROCESSES];
    int exits_head;
    int exits_count;
    bool exits_dropped_logged;
    struct wait_queue child_wait;

    // The console the process writes to and reads keys from (0 to RORTHOX_CONSOLES - 1): its
    // starter's, or the one it leads. A console leader is the shell started on its console at
    // boot: the keyboard goes back to it when nobody else on the console has it.
    uint8_t console;
    bool console_leader;

    // exiting: process_terminate has started (it may still wait for the disk); a kill changes
    // nothing then. kill_pending: a kill (process_kill) asked the process to end with -EINTR; it
    // ends on its own kernel stack slot before it runs its program again (syscall entry and end,
    // task_enter_user). Both only go on, with IF=0.
    bool exiting;
    bool kill_pending;
};

// The ring is indexed modulo its size: exits_head and exits_count stay below it.
_Static_assert(sizeof(((struct process *)0)->exits) / sizeof(struct child_exit) == RORTHOX_MAX_PROCESSES,
               "one exit record per process slot");

// What spawn (syscall 39) asks of a load on top of 6/7's: the program must be an ELF file (raw
// binaries are refused with -EINFORMAT), and it gets exactly this environment, environment_size
// bytes (0 = empty) that the caller has checked with environment_validate, not its starter's.
struct process_spawn_options
{
    const char *environment;
    uint16_t environment_size;
};

int process_switch(struct process *process);
// size bytes of zeroed whole pages the program can read and write, at user address
// process_user_address(the result). Returns the kernel's pointer to them, NULL if refused.
void *process_malloc(struct process *process, size_t size);
// The user address a program uses for ptr, a kernel pointer to memory the kernel gave it
// (process_malloc, its argv): the only place that turns one into the other.
user_addr_t process_user_address(const void *ptr);
// Frees the allocation at user address address, if the process owns one that starts there.
void process_free(struct process *process, user_addr_t address);
// Store the exact remaining owned bytes at address in *available, without page rounding.
int process_user_span(struct process *process, user_addr_t address, int write, uint32_t *available);
// Argument lists passed to the injector and loader must be trusted kernel nodes.
int process_inject_arguments(struct process *process, struct command_argument *root_argument);
void process_get_arguments(struct process *process, int *argc, user_addr_t *argv);
int process_load(const char *filename, struct process **process, uint32_t promises);
// A NULL list means no injected arguments; non-NULL lists contain trusted kernel nodes.
// promises is the new process's set of syscall categories: its starter's, or all for the first program.
// starter is the process that starts it (its current directory and environment are inherited),
// NULL for none (0:/ and the default environment).
// process_load and process_load_for_slot load with no starter.
int process_load_with_arguments(const char *filename, struct process **process, struct command_argument *root_argument, uint32_t promises,
                                const struct process *starter);
// process_load_with_arguments for spawn: the same load with options (never NULL) on top.
int process_load_spawn(const char *filename, struct process **process, struct command_argument *root_argument, uint32_t promises,
                       const struct process *starter, const struct process_spawn_options *options);
int process_load_for_slot(const char *filename, struct process **process, int process_slot, uint32_t promises);
// Loads filename at boot as the leader of console (0-based), before any task has run: the default
// environment plus CONSOLE=<console + 1>, current directory 0:/, and the keys of that console.
int process_load_console(const char *filename, struct process **process, int console, uint32_t promises);
// The keyboard owner of the console on the screen: the process keys go to, NULL for none.
struct process *process_current(void);
// The keyboard owner of console, NULL for none (or a console out of range).
struct process *process_keyboard_owner(int console);
// Puts console on the screen (Alt+F1 to Alt+F4): keys go to its owner from now on. Nothing
// changes when it is already there. IRQ1 callback, IF=0.
void console_show(int console);
// The console of the process whose task runs, -1 when none runs (tty output goes there).
int process_output_console(void);
struct process *process_get(int process_id);
// The live process with this pid, NULL if there is none (also for pid <= 0).
struct process *process_find_pid(int pid);
// Fills list with the live processes in slot order (process_list, syscall 41), the entries after
// them zero, and returns how many there are. IF=0.
int process_list_info(struct rorthox_process_info list[RORTHOX_MAX_PROCESSES]);
// The next pid: counts up from 1, never 0, wraps after INT32_MAX and skips the pids of live
// processes. Called with IF=0 when a process is published.
int process_alloc_pid(void);
int process_terminate(struct process *process);
// process_kill's killer for Ctrl+C (a pid otherwise)
#define KILL_FROM_KEYBOARD 0
// Asks process (never a console leader) to end with status -EINTR, for killer_pid (a pid, or
// KILL_FROM_KEYBOARD). Only sets kill_pending and wakes the waits a kill may end: a key wait or a
// sleep (the task becomes runnable) and its wait for a child (task_interrupt). Disk and fs_lock
// waits go on; the syscall ends first. A process that is exiting or has no task: nothing changes.
// Returns 0. IF=0, never blocks (IRQ1 calls it).
int process_kill(struct process *process, int killer_pid);
// Ends the current task's killed process with status -EINTR and runs the next task, like exit
// (syscall 9). On the task's own kernel stack slot, kernel CR3, IF=0.
void process_kill_exit(void) __attribute__((noreturn));
// The exit record of the child pid in parent's ring, as an index into exits, or -1 if there is none.
int process_find_exit(const struct process *parent, int pid);
// Removes the record at index (from process_find_exit), keeping the others in order.
void process_remove_exit(struct process *parent, int index);
int process_open_file(struct process *process, const char *path, int mode);
int process_open_file_policy(struct process *process, const char *path, int mode, FILE_OPEN_POLICY policy);
int process_file_descriptor(struct process *process, int handle);
int process_close_file(struct process *process, int handle);
void process_close_files(struct process *process);
int process_map_memory(struct process *process);
// Copies a path of at most <size> bytes with its NUL (the syscall row's limit, at most
// RORTHOX_FS_PATH_MAX) from user memory, once, and resolves it against the task's current
// directory into <out> (<size> bytes, path_resolve). 0, -EFAULT or -EINVARG.
int process_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size);
// Makes <path> (absolute and normal) the process's current directory.
void process_set_cwd(struct process *process, const char *path);

#ifdef __cplusplus
}
#endif

#endif // !PROCESS_H
