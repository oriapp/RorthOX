#include "task.h"
#include "process.h"
#include "include/kernel/sys.h"
#include "string/string.h"

/*
 * The canary band at the bottom of each task's kernel stack slot (task.h). Kept apart from
 * task.c because it writes and reads the slots themselves, which only exist in the kernel.
 */

static uint32_t *task_kernel_stack_band(const struct task *task)
{
    return (uint32_t *)(uintptr_t)(task_kernel_stack_top(task) - TASK_KERNEL_STACK_SIZE);
}

void task_kernel_stack_init(const struct task *task)
{
    uint32_t *band = task_kernel_stack_band(task);
    for (unsigned int i = 0; i < TASK_KERNEL_STACK_BAND / sizeof(uint32_t); i++)
    {
        band[i] = TASK_KERNEL_STACK_CANARY;
    }
}

void task_kernel_stack_check(const struct task *task)
{
    const uint32_t *band = task_kernel_stack_band(task);
    for (unsigned int i = 0; i < TASK_KERNEL_STACK_BAND / sizeof(uint32_t); i++)
    {
        if (band[i] != TASK_KERNEL_STACK_CANARY)
        {
            static char message[48];
            snprintf(message, sizeof(message), "Kernel stack overflow in slot %d", task->process->id);
            PANIC(message, __FILE__, __LINE__);
        }
    }
}
