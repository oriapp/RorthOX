#include "kernel.h"
#include "include/kernel/err.h"
#include <stdint.h>
#include "syscall.h"
#include "isr80h.h"
#include "task/task.h"
#include "task/process.h"
#include "task/args.h"
#include "task/environment.h"
#include "fs/pparser.h"
#include "fs/file.h"
#include "status.h"
#include "config.h"
#include "../../include/rorthox/process.h"
#include "string/string.h"
#include "memory/heap/kheap.h"
#include "memory/memory.h"
#include "include/kernel/time/pit.h"
#include "include/kernel/sys.h"
#include "include/kernel/assert.h"
#include "include/kernel/tty.h"
#include "include/kernel/klog.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/protocol.h"
#include "trace.h"

static const char *const program_search_paths[] = { RORTHOX_PROGRAM_SEARCH_PATHS };

static int isr80h_load_program(const char *name, struct process **process, struct command_argument *arguments)
{
    char path[RORTHOX_MAX_PATH];
    size_t name_length = strnlen(name, sizeof(path));
    int bare = name_length > 0;
    for (size_t i = 0; i < name_length; i++)
    {
        if (name[i] == '/' || name[i] == ':')
        {
            bare = 0;
            break;
        }
    }

    int count = bare ? ARRAY_SIZE(program_search_paths) : 1;
    for (int i = 0; i < count; i++)
    {
        const char *prefix = bare ? program_search_paths[i] : "0:/";
        size_t prefix_length = strnlen(prefix, sizeof(path));
        if (prefix_length >= sizeof(path) || name_length >= sizeof(path) - prefix_length)
        {
            continue;
        }

        strcpy(path, prefix);
        strncpy(path + prefix_length, name, sizeof(path) - prefix_length);
        // The new program gets the caller's promises (syscall 30): never more than its starter.
        // It starts in the caller's current directory.
        struct process *caller = task_current()->process;
        int res = process_load_with_arguments(path, process, arguments, caller->promises, caller);
        if (res == 0)
        {
            // The caller's trace request (syscall 29) goes to the programs it starts.
            trace_process_start(*process, task_current()->process);
        }
        if (res != -ENOENT)
        {
            return res;
        }
    }

    return -EIO;
}

// Hands the console's keys from caller to child, the program caller has just started (6, 7 and
// spawn), with IF=0 after the load. Only the keyboard owner hands the keys on: a caller in the
// background starts a background child, so it can't take the keys from the program in front. The
// owner is read here, not before the load: the load may block, and the keys may have come back
// meanwhile. A caller with a kill pending (Ctrl+C during the load) keeps them too, so they go
// back to its predecessor when it ends instead of staying with the new program.
static void isr80h_give_keyboard(struct process *caller, struct process *child)
{
    KASSERT(irqs_disabled() && child->console == caller->console);
    if (process_keyboard_owner(caller->console) == caller && !caller->kill_pending)
    {
        process_switch(child);
        return;
    }

    klog_debug("proc", "pid %d starts %d without the keyboard", caller->pid, child->pid);
}

SYSCALL_DEFINE1(process_load_start, struct user_ptr, filename_address)
{
    struct process *caller = task_current()->process;
    char filename[RORTHOX_MAX_PATH];
    int res = task_copy_string_from_user(task_current(), filename_address, filename, sizeof(filename));
    if (res < 0)
    {
        goto out;
    }

    // Room for the 0:/ prefix: the table's limit is the longest name this accepts.
    _Static_assert(SYSCALL_STRMAX_process_load_start_filename == RORTHOX_MAX_PATH - 3,
                   "process_load_start: limit differs from syscalls.tbl");
    if (3 + strnlen(filename, sizeof(filename)) + 1 > RORTHOX_MAX_PATH)
    {
        return -EINVARG;
    }

    struct process *process = 0;
    res = isr80h_load_program(filename, &process, NULL);
    if (res < 0)
    {
        goto out;
    }

    isr80h_give_keyboard(caller, process);
    task_enter_user(process->task); // change all the CPU registers and drop us to lower privilege state

out:
    return 0;
}

static struct command_argument *isr80h_copy_command_arguments(struct task *task, struct user_ptr address)
{
    if (user_ptr_is_null(address))
    {
        return ERR_PTR(-EFAULT);
    }

    struct command_argument *arguments = kzalloc(RORTHOX_MAX_COMMAND_ARGUMENTS * sizeof(struct command_argument));
    if (!arguments)
    {
        return ERR_PTR(-ENOMEM);
    }

    int res = 0;
    int count = 0;
    while (!user_ptr_is_null(address))
    {
        // A non-NULL continuation at the bound rejects cycles without reading another node.
        if (count >= RORTHOX_MAX_COMMAND_ARGUMENTS)
        {
            res = -EINVARG;
            goto out;
        }

        struct command_argument *argument = &arguments[count];
        res = task_copy_from_user(task, argument, address, sizeof(*argument));
        if (res < 0)
        {
            goto out;
        }
        if (strnlen(argument->argument, sizeof(argument->argument)) == sizeof(argument->argument))
        {
            res = -EINVARG;
            goto out;
        }

        address = user_ptr_from_word(argument->user_next);
        argument->next = 0;
        if (count > 0)
        {
            arguments[count - 1].next = argument;
        }
        count++;
    }

    return arguments;

out:
    kfree(arguments);
    return ERR_PTR(res);
}

SYSCALL_DEFINE1(invoke_system_command, struct user_ptr, root)
{
    struct task *task = task_current();
    struct process *caller = task->process;
    struct command_argument *arguments = isr80h_copy_command_arguments(task, root);
    if (IS_ERR(arguments))
    {
        return PTR_ERR(arguments);
    }

    const char *program_name = arguments->argument;
    if (!program_name[0] || 3 + strnlen(program_name, sizeof(arguments->argument)) + 1 > RORTHOX_MAX_PATH)
    {
        kfree(arguments);
        return -EINVARG;
    }

    struct process *process = 0;
    int res = isr80h_load_program(program_name, &process, arguments);
    // task_enter_user does not return through this stack, so release the snapshot first.
    kfree(arguments);
    if (res < 0)
    {
        return res;
    }

    isr80h_give_keyboard(caller, process);
    task_enter_user(process->task);

    return 0;
}

SYSCALL_DEFINE1(get_program_arguments, struct user_ptr, destination)
{
    struct task *task = task_current();
    struct process_arguments arguments;
    // Clears the padding too (after argc when user addresses are 64 bits): it is copied to the program.
    memset(&arguments, 0, sizeof(arguments));
    process_get_arguments(task->process, &arguments.argc, &arguments.argv);
    int res = task_copy_to_user(task, destination, &arguments, sizeof(arguments));
    if (res < 0)
    {
        return res;
    }

    return 0;
}

// All of size is checked, also when the environment needs less or is empty: a buffer the process
// can't write is refused whatever the environment is (-EFAULT); a writable one that is too short
// is -ERANGE. Never writes part of it.
SYSCALL_DEFINE2(get_environment, struct user_ptr, buf, unsigned int, size)
{
    struct task *task = task_current();
    if (size == 0)
    {
        return -EINVARG;
    }
    int res = task_validate_user_span(task, buf, size, 1);
    if (res < 0)
    {
        return res;
    }
    const struct process *process = task->process;
    uint32_t length = process->environment_size;
    if (size < length)
    {
        return -ERANGE;
    }
    if (length > 0)
    {
        res = task_copy_to_user(task, buf, process->environment, length);
        if (res < 0)
        {
            return res;
        }
    }
    return (int)length;
}

SYSCALL_DEFINE0(getpid)
{
    return task_current()->process->pid;
}

// Whole entries only, from one pass over the slots into a kernel array: the bytes checked are the
// bytes written, so a size larger than the buffer is fine and a buffer the process can't write
// gets nothing.
SYSCALL_DEFINE2(process_list, struct user_ptr, out, unsigned int, size)
{
    struct task *task = task_current();
    if (size < sizeof(struct rorthox_process_info))
    {
        return -EINVARG;
    }
    struct rorthox_process_info list[RORTHOX_MAX_PROCESSES];
    int count = process_list_info(list);
    uint32_t entries = size / sizeof(struct rorthox_process_info);
    if (entries > (uint32_t)count)
    {
        entries = (uint32_t)count;
    }
    // The caller itself is alive, so there is always one entry to write.
    int res = task_copy_to_user(task, out, list, entries * sizeof(struct rorthox_process_info));
    if (res < 0)
    {
        return res;
    }
    return count;
}

// Everything the program passes is copied once and checked before anything is loaded, and every
// path frees what this call allocated. The caller is not switched away: the child runs at the next
// tick or when the caller blocks.
SYSCALL_DEFINE6(spawn, struct user_ptr, path_address, struct user_ptr, argv, unsigned int, argv_len, struct user_ptr, env,
                unsigned int, env_len, unsigned int, flags)
{
    struct task *task = task_current();
    // The starter is the caller, named here once: the load may block, and the loader doesn't look it up.
    struct process *caller = task->process;
    char path[RORTHOX_FS_PATH_MAX];
    char environment[RORTHOX_ENVIRONMENT_SIZE];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_spawn_path, "spawn: buffer differs from syscalls.tbl");
    if ((flags & ~(unsigned int)RORTHOX_SPAWN_BACKGROUND) || argv_len == 0 || argv_len > RORTHOX_ARGUMENT_BLOCK_SIZE ||
        env_len > sizeof(environment))
    {
        return -EINVARG;
    }

    int res = process_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    // Programs load by 8.3 paths that fit the process's name, like 6 and 7. The long-name rules
    // refuse what the loader's parser would cut (an empty component, a trailing '/') and
    // non-printable bytes, so the name in the log and the process table is the file loaded.
    if (strnlen(path, sizeof(path)) >= RORTHOX_MAX_PATH)
    {
        return -EINVARG;
    }
    // A directory is no program: the root here, any other directory when the loader opens it.
    if (file_path_is_root(path))
    {
        return -EISDIR;
    }
    struct path_root *root = pathparser_parse_extended(path, 0);
    if (IS_ERR(root))
    {
        return PTR_ERR(root);
    }
    pathparser_free_extended(root);

    if (env_len)
    {
        res = task_copy_from_user(task, environment, env, env_len);
        if (res < 0)
        {
            return res;
        }
        res = environment_validate(environment, env_len);
        if (res < 0)
        {
            return res;
        }
    }

    char *block = kzalloc(argv_len);
    struct command_argument *nodes = kzalloc(RORTHOX_MAX_COMMAND_ARGUMENTS * sizeof(*nodes));
    if (!block || !nodes)
    {
        res = -ENOMEM;
        goto out;
    }
    res = task_copy_from_user(task, block, argv, argv_len);
    if (res < 0)
    {
        goto out;
    }
    res = argument_block_parse(block, argv_len, nodes, RORTHOX_MAX_COMMAND_ARGUMENTS);
    if (res < 0)
    {
        goto out;
    }

    struct process_spawn_options options = {.environment = environment, .environment_size = (uint16_t)env_len};
    struct process *child = 0;
    res = process_load_spawn(path, &child, nodes, caller->promises, caller, &options);
    if (res < 0)
    {
        goto out;
    }
    // As for 7: the caller's trace request goes to the child.
    trace_process_start(child, caller);
    if (!(flags & RORTHOX_SPAWN_BACKGROUND))
    {
        isr80h_give_keyboard(caller, child);
    }
    res = child->pid;

out:
    kfree(nodes);
    kfree(block);
    return res;
}

// The status pointer is checked before anything else, and a record is removed only after its
// status was copied. The caller blocks only on its own child_wait queue (never holding fs_lock);
// a task blocked there is the one kind of blocked task a later kill may wake. Woken by any
// child's end, it looks again.
SYSCALL_DEFINE3(wait, int, pid, struct user_ptr, status, unsigned int, flags)
{
    struct task *task = task_current();
    struct process *caller = task->process;
    if (pid <= 0 || (flags & ~(unsigned int)RORTHOX_WAIT_NOHANG))
    {
        return -EINVARG;
    }
    if (!user_ptr_is_null(status))
    {
        int res = task_validate_user_span(task, status, sizeof(int), 1);
        if (res < 0)
        {
            return res;
        }
    }

    for (;;)
    {
        int index = process_find_exit(caller, pid);
        if (index >= 0)
        {
            int value = caller->exits[index].status;
            if (!user_ptr_is_null(status))
            {
                int res = task_copy_to_user(task, status, &value, sizeof(value));
                if (res < 0)
                {
                    return res;
                }
            }
            process_remove_exit(caller, index);
            klog_debug("proc", "pid %d waited for %d status %d", caller->pid, pid, value);
            return pid;
        }
        // No record: pid must be a live child the caller started with spawn.
        struct process *child = process_find_pid(pid);
        if (!child || !child->waitable || child->parent_pid != caller->pid)
        {
            return -ECHILD;
        }
        if (flags & RORTHOX_WAIT_NOHANG)
        {
            return 0;
        }
        // A kill ends this wait early; the caller never sees the -EINTR (isr80h_handler ends it
        // first). One that came while it was awake for another child ends it before it waits again.
        if (caller->kill_pending || wait_queue_block(&caller->child_wait, NULL) == WAIT_INTERRUPTED)
        {
            return -EINTR;
        }
    }
}

// Syscall 9's end, also for a kill (process_kill_exit): records the status, tells the logs, frees
// the process and runs the next task. On the task's own kernel stack slot.
static void __attribute__((noreturn)) process_exit_current(int status)
{
    // Like the fault path: only end a process that still owns this task and its slot.
    struct task *task = task_current();
    if (!task || !task->process || task->process->task != task ||
        process_get(task->process->id) != task->process)
    {
        PANIC("exit: Invalid exiting task", __FILE__, __LINE__);
    }

    struct process *process = task->process;
    process->exit_status = status;
    klog_info("proc", "pid %d status %d", process->pid, status);
    // The status for the debug log, before process_terminate's "# end <path>"
    protocol_line(PROTOCOL_EXIT, itoa(status), process->filename);
    int res = process_terminate(process);
    if (res < 0)
    {
        PANIC("exit: Cannot terminate process", __FILE__, __LINE__);
    }
    syscall_record_end();
    task_next();
}

void process_kill_exit(void)
{
    process_exit_current(-EINTR);
}

// Argument 1: the exit status, recorded in the process and logged; process_terminate hands it to
// the parent's wait (syscall 40) if the parent started the process with spawn.
SYSCALL_DEFINE1(exit, int, status)
{
    process_exit_current(status);
}

// Only marks the target and wakes it (process_kill); it ends in its own context. A console's shell
// is refused: its console would have no one to give the keys to.
SYSCALL_DEFINE1(kill, int, pid)
{
    struct process *target = process_find_pid(pid);
    if (!target)
    {
        return -ESRCH;
    }
    if (target->console_leader)
    {
        return -EPERM;
    }
    return process_kill(target, task_current()->process->pid);
}

// Argument 1: milliseconds, 0..INT32_MAX. 0 returns 0 at once; a negative value gives
// -EINVARG. Otherwise the caller sleeps for at least that long (pit_ms_to_ticks) while other
// tasks run, and gets 0.
SYSCALL_DEFINE1(sleep, int, milliseconds)
{
    struct task *task = task_current();
    if (milliseconds < 0)
    {
        return -EINVARG;
    }
    if (milliseconds == 0)
    {
        return 0;
    }

    uint32_t deadline = pit_get_ticks() + pit_ms_to_ticks(milliseconds);
    // The task wakes in task_return with its saved registers, not back through this stack,
    // so its result goes there.
    arch_task_set_return(task, 0);
    task_sleep_until(deadline);
}
