#include "syscall.h"
#include "idt/idt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"
#include "include/kernel/protocol.h"

// Argument 1: a line of at most 255 printable ASCII characters (0x20..0x7E), without the
// newline. It goes to the debug log whole, with a newline, or not at all.
SYSCALL_DEFINE1(debug_write, struct user_ptr, line_address)
{
    // A line that doesn't fit with its NUL is refused, not cut.
    char line[256];
    _Static_assert(sizeof(line) == SYSCALL_STRMAX_debug_write_line, "debug_write: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task_current(), line_address, line, sizeof(line));
    if (res < 0)
    {
        return res;
    }

    // Only printable ASCII, and no line the harness could take for one of the kernel's (protocol.c
    // has the rule: it splits words on spaces, as the readers do, so " # end x" is refused too).
    // It checks this same kernel copy that is written below, never user memory again.
    res = protocol_program_line(line);
    if (res < 0)
    {
        return res;
    }

    dbg_puts(line);
    dbg_puts("\n");
    return 0;
}

// Argument 1: an exit code, 0..127 (QEMU exits with (code << 1) | 1, and an exit status has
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

    protocol_line(PROTOCOL_DEBUG_EXIT, itoa(code), task->process->filename);
    dbg_exit(code);
    return -EIO;
}
