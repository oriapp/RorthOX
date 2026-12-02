#include "misc.h"
#include "idt/idt.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "include/kernel/tty.h"
#include "include/kernel/time/pit.h"

void *isr80h_command0_sum(struct interrupt_frame *frame)
{
    uint32_t v1 = 0;
    uint32_t v2 = 0;
    int res = task_get_stack_item(task_current(), 0, &v1);
    if (res == 0)
    {
        res = task_get_stack_item(task_current(), 1, &v2);
    }
    if (res < 0)
    {
        return ERROR(res);
    }

    return (void*)(v1 + v2);
}

void *isr80h_command19_get_ticks(struct interrupt_frame *frame)
{
    return (void*)pit_get_ticks();
}

// The kernel's own debug log lines. A program can't write lines that start like these. (Its
// panic line starts with ESC, which no program line can contain.)
static const char *debug_kernel_prefixes[] = { "# end ", "# fault ", "# debug-exit " };

// Stack item 0: a line of at most 255 printable ASCII characters (0x20..0x7E), without the
// newline. It goes to the debug log whole, with a newline, or not at all.
void *isr80h_command_debug_write(struct interrupt_frame *frame)
{
    uint32_t user_line = 0;
    int res = task_get_stack_item(task_current(), 0, &user_line);
    if (res < 0)
    {
        return ERROR(res);
    }
    struct user_ptr line_address = user_ptr_from_word(user_line);

    // A line that doesn't fit with its NUL is refused, not cut.
    char line[256];
    res = task_copy_path_from_user(task_current(), line_address, line, sizeof(line));
    if (res < 0)
    {
        return ERROR(res);
    }

    for (int i = 0; line[i]; i++)
    {
        unsigned char c = line[i];
        if (c < 0x20 || c > 0x7e)
        {
            return ERROR(-EINVARG);
        }
    }

    for (int i = 0; i < (int)(sizeof(debug_kernel_prefixes) / sizeof(debug_kernel_prefixes[0])); i++)
    {
        if (strncmp(line, debug_kernel_prefixes[i], strlen(debug_kernel_prefixes[i])) == 0)
        {
            return ERROR(-EINVARG);
        }
    }

    dbg_puts(line);
    dbg_puts("\n");
    return 0;
}

// Stack item 0: an exit code, 0..127 (QEMU exits with (code << 1) | 1, and an exit status has
// 8 bits). Logs "# debug-exit <code> <path>" first, so the harness can tell this exit from
// QEMU's own error exit. If it returns at all there is no exit device: -EIO.
void *isr80h_command_debug_exit(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t code = 0;
    int res = task_get_stack_item(task, 0, &code);
    if (res < 0)
    {
        return ERROR(res);
    }
    // Check the whole 32-bit value: 256 must not pass as 0.
    if (code > 127)
    {
        return ERROR(-EINVARG);
    }
    if (!RORTHOX_DEBUG_EXIT_PORT || !task->process)
    {
        return ERROR(-EIO);
    }

    dbg_puts("# debug-exit ");
    dbg_puts(itoa(code));
    dbg_puts(" ");
    dbg_puts_printable(task->process->filename);
    dbg_puts("\n");
    dbg_exit(code);
    return ERROR(-EIO);
}
