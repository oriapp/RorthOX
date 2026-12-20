// The one file with the table of each syscall's category (rorthox-syscall-kernel.h).
#define SYSCALL_CATEGORIES_DEFINE
#include "pledge.h"
#include "syscall.h"
#include "isr80h.h"
#include "kernel.h"
#include "status.h"
#include "task/task.h"
#include "task/process.h"
#include "string/string.h"
#include "include/kernel/sys.h"
#include "include/kernel/klog.h"
#include "include/kernel/tty.h"
#include "include/kernel/protocol.h"

static const char *const pledge_category_names[] = { SYSCALL_CATEGORY_NAMES };
_Static_assert(RORTHOX_PLEDGE_ALL == (1u << ARRAY_SIZE(pledge_category_names)) - 1,
               "one name for every promise bit");

// Argument 1: the new set. A bit that names no category is -EINVARG, a category the process
// doesn't hold any more is -EPERM (checked in that order); either way the set stays as it was.
// The same set again is 0.
SYSCALL_DEFINE1(pledge, uint32_t, promises)
{
    struct process *process = task_current()->process;
    if (promises & ~RORTHOX_PLEDGE_ALL)
    {
        return -EINVARG;
    }
    if (promises & ~process->promises)
    {
        return -EPERM;
    }

    process->promises = promises;
    return 0;
}

// Ends the current process for calling nr without the categories in missing, the way syscall 9
// ends it, with the status -EPERM: no "# exit" line, the "# end" line follows this one's
// "# pledge <nr> <path>". Never returns.
static void pledge_kill(uint32_t nr, uint32_t missing)
{
    // Like syscall 9: only end a process that still owns this task and its slot.
    struct task *task = task_current();
    if (!task || !task->process || task->process->task != task ||
        process_get(task->process->id) != task->process)
    {
        PANIC("pledge: Invalid task", __FILE__, __LINE__);
    }

    struct process *process = task->process;
    const char *category = "?";
    for (size_t bit = 0; bit < ARRAY_SIZE(pledge_category_names); bit++)
    {
        if (missing & (1u << bit))
        {
            category = pledge_category_names[bit];
            break;
        }
    }
    klog_warn("pledge", "pid %d %s: %s needs %s", process->pid, process->filename, syscall_names[nr], category);
    process->exit_status = -EPERM;
    protocol_line(PROTOCOL_PLEDGE, itoa(nr), process->filename);
    // The line below goes to the program's own console: once the task is freed no task runs
    int console = process->console;
    int res = process_terminate(process);
    if (res < 0)
    {
        PANIC("pledge: Cannot terminate process", __FILE__, __LINE__);
    }
    // As for a CPU exception, unlike a normal exit
    vt_write_to(console, "Process was terminated\n");
    syscall_record_end();
    task_next();
}

static void pledge_require(uint32_t nr, uint32_t categories)
{
    uint32_t missing = categories & ~task_current()->process->promises;
    if (missing)
    {
        pledge_kill(nr, missing);
    }
}

void pledge_check(uint32_t nr)
{
    pledge_require(nr, syscall_categories[nr]);
}

void pledge_check_open(uint32_t nr, int mode)
{
    if (mode != RORTHOX_FILE_READ)
    {
        pledge_require(nr, RORTHOX_PLEDGE_WPATH | RORTHOX_PLEDGE_CPATH);
    }
}
