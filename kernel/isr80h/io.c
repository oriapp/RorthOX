// #include "io.h"
#include "syscall.h"
#include "include/kernel/tty.h"
#include "task/task.h"
#include "keyboard/keyboard.h"
#include "kernel.h"
#include "string/string.h"
#include "status.h"

SYSCALL_DEFINE1(print, struct user_ptr, message)
{
    char buf[1024]; // this is also the max
    _Static_assert(sizeof(buf) == SYSCALL_STRMAX_print_message, "print: buffer differs from syscalls.tbl");
    int res = task_copy_string_from_user(task_current(), message, buf, sizeof(buf));
    if (res < 0)
    {
        return res;
    }
    
    print(buf);
    return 0;
}

SYSCALL_DEFINE2(printc, struct user_ptr, message, size_t, color)
{
    // The colour is an integer (argument 2). Only the 16 foreground colours are valid.
    if (color > VGA_COLOR_WHITE)
    {
        return -EINVARG;
    }

    char buf[1024]; // this is also the max
    _Static_assert(sizeof(buf) == SYSCALL_STRMAX_printc_str, "printc: buffer differs from syscalls.tbl");
    int res = task_copy_string_from_user(task_current(), message, buf, sizeof(buf));
    if (res < 0)
    {
        return res;
    }

    printc(buf, color);
    return 0;
}

SYSCALL_DEFINE0(getkey)
{
    // The whole key value: a byte (1-255) or a RORTHOX_KEY_* value, 0 when there is none
    uint16_t key = keyboard_pop();
    return key;
}

// Like getkey, but a task with no key in its queue waits for one: it gives up the CPU in state
// TASK_WAIT_KEY, and keyboard_push makes the next key its result and wakes it. Never returns 0.
// A process that isn't the keyboard owner waits until it owns the keyboard again and a key comes.
SYSCALL_DEFINE0(getkey_wait)
{
    struct task *task = task_current();
    uint16_t key = keyboard_pop_process(task->process);
    if (key)
    {
        return key;
    }

    // The task resumes in task_return with its saved registers, not back through this stack.
    arch_task_set_return(task, 0);
    task->state = TASK_WAIT_KEY;
    task_next();
}

SYSCALL_DEFINE1(putchar, char, c)
{
    terminal_writechar(c, VGA_COLOR_WHITE);
    return 0;
}

SYSCALL_DEFINE1(terminal_move_cursor, int, delta)
{
    // A signed cell count; the move is checked against the screen in the tty
    return terminal_move_cursor(delta);
}
