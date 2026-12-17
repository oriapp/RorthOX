#include "keyboard.h"
#include "status.h"
#include "kernel.h"
#include "task/process.h"
#include "task/task.h"
#include "classic.h"
#include "include/kernel/klog.h"
#include "include/kernel/init.h"

static struct keyboard *keyboard_list_head = 0;
static struct keyboard *keyboard_list_last = 0;
// Set while keys are being dropped, so a full queue is logged once, not once per key.
static int keyboard_full_logged = 0;

// IRQ1 callback; IRQ1 waits in the PIC until IF=1
int keyboard_init(void)
{
    return keyboard_insert(classic_init());
}
device_initcall(keyboard_init);

int keyboard_insert(struct keyboard *keyboard)
{
    int res = 0;
    if (keyboard->init == 0)
    {
        res = -EINVARG;
        goto out;
    }

    if (keyboard_list_last)
    {
        keyboard_list_last->next = keyboard;
        keyboard_list_last = keyboard;
    }
    else
    {
        keyboard_list_head = keyboard;
        keyboard_list_last = keyboard;
    }
    
    res = keyboard->init();

out:
    return res;
}

// The counters count keys. Unsigned, so the index stays inside the buffer even if a counter wraps.
static unsigned int keyboard_buffer_index(int counter)
{
    return (unsigned int)counter % RORTHOX_KEYBOARD_BUFFER_SIZE;
}

static int keyboard_get_tail_index(struct process *process)
{
    return keyboard_buffer_index(process->keyboard.tail);
}

void keyboard_set_capslock(struct keyboard *keyboard, KEYBOARD_CAPS_LOCK_STATE state)
{
    keyboard->capslock_state = state;
}

KEYBOARD_CAPS_LOCK_STATE keyboard_get_capslock(struct keyboard *keyboard)
{
    return keyboard->capslock_state;
}

void keyboard_push(uint16_t c)
{
    struct process *process = process_current();
    if (!process)
    {
        return;
    }

    if (c == 0)
    {
        return;
    }

    // A full queue drops the new key instead of overwriting one the program hasn't read yet.
    if (process->keyboard.tail - process->keyboard.head >= RORTHOX_KEYBOARD_BUFFER_SIZE)
    {
        if (!keyboard_full_logged)
        {
            klog_warn("keyboard", "pid %d key queue full, dropping keys", process->id);
            keyboard_full_logged = 1;
        }
        return;
    }
    keyboard_full_logged = 0;

    int real_index = keyboard_get_tail_index(process);
    process->keyboard.buffer[real_index] = c;
    process->keyboard.tail++;
}

uint16_t keyboard_pop(void)
{
    if (!task_current())
    {
        return 0;
    }

    struct process *process = task_current()->process;
    int real_index = keyboard_buffer_index(process->keyboard.head);
    uint16_t c = process->keyboard.buffer[real_index];
    if (c == 0x00)
    {
        // Nothing to pop return zero.
        return 0;
    }

    process->keyboard.buffer[real_index] = 0;
    process->keyboard.head++;
    return c;
}
