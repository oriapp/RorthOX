#include "syscall.h"
#include "idt/idt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"

SYSCALL_DEFINE2(sum, int, a, int, b)
{
    // A 32-bit add that wraps, as it always did
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

SYSCALL_DEFINE0(get_ticks)
{
    return pit_get_ticks();
}

// The kernel's own debug log lines. A program can't write lines that start like these. (Its
// panic line starts with ESC, which no program line can contain.)
static const char *debug_kernel_prefixes[] = { "# end ", "# fault ", "# debug-exit " };

// Stack item 0: a line of at most 255 printable ASCII characters (0x20..0x7E), without the
// newline. It goes to the debug log whole, with a newline, or not at all.
SYSCALL_DEFINE1(debug_write, struct user_ptr, line_address)
{
    // A line that doesn't fit with its NUL is refused, not cut.
    char line[256];
    int res = task_copy_path_from_user(task_current(), line_address, line, sizeof(line));
    if (res < 0)
    {
        return res;
    }

    for (int i = 0; line[i]; i++)
    {
        unsigned char c = line[i];
        if (c < 0x20 || c > 0x7e)
        {
            return -EINVARG;
        }
    }

    for (int i = 0; i < (int)(sizeof(debug_kernel_prefixes) / sizeof(debug_kernel_prefixes[0])); i++)
    {
        if (strncmp(line, debug_kernel_prefixes[i], strlen(debug_kernel_prefixes[i])) == 0)
        {
            return -EINVARG;
        }
    }

    dbg_puts(line);
    dbg_puts("\n");
    return 0;
}

// Stack item 0: an exit code, 0..127 (QEMU exits with (code << 1) | 1, and an exit status has
// 8 bits). Logs "# debug-exit <code> <path>" first, so the harness can tell this exit from
// QEMU's own error exit. If it returns at all there is no exit device: -EIO.
SYSCALL_DEFINE1(debug_exit, int, code)
{
    struct task *task = task_current();
    // Check the whole 32-bit value, unsigned: 256 must not pass as 0, nor -1 as anything.
    if ((uint32_t)code > 127)
    {
        return -EINVARG;
    }
    if (!RORTHOX_DEBUG_EXIT_PORT || !task->process)
    {
        return -EIO;
    }

    dbg_puts("# debug-exit ");
    dbg_puts(itoa(code));
    dbg_puts(" ");
    dbg_puts_printable(task->process->filename);
    dbg_puts("\n");
    dbg_exit(code);
    return -EIO;
}
