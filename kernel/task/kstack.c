#include "task.h"
#include "process.h"
#include "include/kernel/sys.h"
#include "string/string.h"

/*
 * The canary band at the bottom of each task's kernel stack slot (task.h). Kept apart from
 * task.c because it writes and reads the slots themselves, which only exist in the kernel.
 */

static uint32_t *task_kernel_stack_band(uint32_t top)
{
    return (uint32_t *)(uintptr_t)(top - TASK_KERNEL_STACK_SIZE);
}

void task_kernel_stack_init(const struct task *task)
{
    uint32_t *band = task_kernel_stack_band(task_kernel_stack_top(task));
    for (unsigned int i = 0; i < TASK_KERNEL_STACK_BAND / sizeof(uint32_t); i++)
    {
        band[i] = TASK_KERNEL_STACK_CANARY;
    }
}

static void task_kernel_stack_check_slot(uint32_t top, int slot)
{
    const uint32_t *band = task_kernel_stack_band(top);
    for (unsigned int i = 0; i < TASK_KERNEL_STACK_BAND / sizeof(uint32_t); i++)
    {
        if (band[i] != TASK_KERNEL_STACK_CANARY)
        {
            static char message[48];
            snprintf(message, sizeof(message), "Kernel stack overflow in slot %d", slot);
            PANIC(message, __FILE__, __LINE__);
        }
    }
}

void task_kernel_stack_check(const struct task *task)
{
    task_kernel_stack_check_slot(task_kernel_stack_top(task), task->process->id);
}

void task_kernel_stack_check_running(void)
{
    uint32_t esp;
    asm volatile("mov %%esp, %0" : "=r"(esp));
    uint32_t bottom = RORTHOX_KERNEL_TSS_STACK_TOP - RORTHOX_MAX_PROCESSES * TASK_KERNEL_STACK_SIZE;
    // The boot stack (before the first task) is in no slot. A slot the CPU runs on had a task,
    // so task_new filled its band.
    if (esp >= bottom && esp < RORTHOX_KERNEL_TSS_STACK_TOP)
    {
        uint32_t slot = (RORTHOX_KERNEL_TSS_STACK_TOP - 1 - esp) / TASK_KERNEL_STACK_SIZE;
        task_kernel_stack_check_slot(RORTHOX_KERNEL_TSS_STACK_TOP - slot * TASK_KERNEL_STACK_SIZE, (int)slot);
    }
}

void task_kernel_stack_check_own(const struct task *task)
{
    uint32_t esp;
    asm volatile("mov %%esp, %0" : "=r"(esp));
    uint32_t top = task_kernel_stack_top(task);
    if (esp < top - TASK_KERNEL_STACK_SIZE + TASK_KERNEL_STACK_BAND || esp >= top)
    {
        PANIC("Task blocks off its own kernel stack", __FILE__, __LINE__);
    }
}
