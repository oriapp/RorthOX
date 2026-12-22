#include "syscall.h"
#include "interrupt/interrupt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"
#include "include/kernel/protocol.h"
#include "include/kernel/stack_protector.h"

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

// debug_fault's kinds. Only one so far.
#define DEBUG_FAULT_STACK_SMASH 1

// A linear overflow of a local buffer that runs through this frame's canary and stops there, so
// the stack protector's check on return calls __stack_chk_fail (which panics). The canary is the
// word equal to __stack_chk_guard right above the buffer: the first aligned word after it, or the
// one after that, below the saved EBP. -fstack-protector puts arrays right below the canary and
// the saved registers above it, so the write never reaches them. No such word there (a build
// without the protector, or a frame laid out some other way): -EIO, and nothing is written, so
// no other local is overwritten. noipa: its own frame, under its own name.
static __attribute__((noipa)) int debug_fault_stack_smash(void)
{
    volatile char buffer[16];
    uintptr_t start = (uintptr_t)buffer;
    uintptr_t frame = (uintptr_t)__builtin_frame_address(0);
    uintptr_t canary = 0;

    for (uintptr_t at = (start + sizeof(buffer) + 3) & ~(uintptr_t)3;
         at + sizeof(uintptr_t) <= frame && at < start + sizeof(buffer) + 2 * sizeof(uintptr_t);
         at += sizeof(uintptr_t))
    {
        if (*(volatile uintptr_t *)at == __stack_chk_guard)
        {
            canary = at;
            break;
        }
    }
    if (!canary)
    {
        return -EIO;
    }
    // 'A' bytes: the guard's low byte is 0, so the canary can't come out equal to it.
    for (uintptr_t at = start; at < canary + sizeof(uintptr_t); at++)
    {
        *(volatile char *)at = 'A';
    }
    return -EIO; // only if the check on return didn't stop it
}

// Argument 1: the kind of fault. Kind 1 is a stack protector hit in the kernel: the call doesn't
// return. The whole 32-bit value must be 1, so 0x101 and -1 are refused like any other kind.
SYSCALL_DEFINE1(debug_fault, int, kind)
{
    if (kind != DEBUG_FAULT_STACK_SMASH)
    {
        return -EINVARG;
    }
    return debug_fault_stack_smash();
}
