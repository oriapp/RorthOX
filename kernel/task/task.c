#include "task.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "status.h"
#include "process.h"
#include "tss.h"
#include "memory/heap/kheap.h"
#include "memory/memory.h"
#include "string/string.h"
#include "memory/paging/paging.h"
#include "loader/formats/elfloader.h"
#include "idt/idt.h"
#include "include/kernel/sys.h"
#include "include/kernel/assert.h"
#include "isr80h/syscall.h"
#include "fs/file.h"

// The task the running kernel stack works for (task.h), NULL when there is none.
struct task *current_task = 0;

// The task whose x87/SSE state is in the CPU, or NULL when no live task's is (after boot and
// once the owner is destroyed). Kept apart from current_task, which says only whose kernel
// stack runs: NULL after an exit, while the dead task's state may still be in the CPU.
static struct task *fpu_owner = 0;

// Heap blocks start at RORTHOX_HEAP_ADDRESS and are RORTHOX_HEAP_BLOCK_SIZE apart, so each
// task's fpu area is 16-byte aligned.
_Static_assert(RORTHOX_HEAP_ADDRESS % FPU_STATE_ALIGN == 0, "heap blocks must be 16-byte aligned");
_Static_assert(RORTHOX_HEAP_BLOCK_SIZE % FPU_STATE_ALIGN == 0, "heap blocks must be 16-byte aligned");

// Keep count of the tasks, night be useful (?)
static unsigned int tasks = 0;

// Task linked list
struct task *task_tail = 0;
struct task *task_head = 0;

int task_init(struct task *task, struct process *process);

struct task *task_current(void)
{
    return current_task;
}

struct task *task_fpu_owner(void)
{
    return fpu_owner;
}

struct task *task_new(struct process *process)
{
    int burstTime = 1000;
    int res = 0;
    struct task *task = kzalloc(sizeof(struct task));
    if (!task)
    {
        res = -ENOMEM;
        goto out;
    }

    res = task_init(task, process);
    if (res != RORTHOX_ALL_OK)
    {
        goto out;
    }

    task->id = tasks++;
    task->burstTime = burstTime;
    task->remainingTime = burstTime;
    // The slot may have belonged to an ended process: nothing runs on it any more, because a
    // process is created in a syscall of another, live one, on that one's own slot.
    task_kernel_stack_init(task);

out:
    if (res < 0)
    {
        // Initialization failed before the task was linked.
        if (task)
        {
            kfree(task);
        }
        return ERR_PTR(res);
    }

    return task;
}

void task_publish(struct task *task)
{
    // Not current yet: it becomes current when it first runs (task_switch).
    if (task_head == 0)
    {
        task_head = task;
        task_tail = task;
        return;
    }

    task_tail->next = task;
    task->prev = task_tail;
    task_tail = task;
}

// The first runnable task after the current one, wrapping from the tail to the head, so the
// current task itself comes last. NULL if the list is empty or every task sleeps.
struct task *task_get_next(void)
{
    struct task *start = (current_task && current_task->next) ? current_task->next : task_head;
    struct task *task = start;
    while (task)
    {
        if (task->state == TASK_RUNNABLE)
        {
            return task;
        }

        task = task->next ? task->next : task_head;
        if (task == start)
        {
            break;
        }
    }

    return 0;
}

static void task_list_remove(struct task *task)
{
    if (task->prev)
    {
        task->prev->next = task->next;
    }

    if (task->next)
    {
        task->next->prev = task->prev;
    }

    if (task == task_head)
    {
        task_head = task->next;
    }

    if (task == task_tail)
    {
        task_tail = task->prev;
    }

    if (task == current_task)
    {
        // Its kernel stack still runs (the rest of the exit, then task_next), but for nobody.
        current_task = 0;
    }

    task->prev = 0;
    task->next = 0;
}

// A task that is freed or discarded must resume in ring 3, wait on no queue and not hold the
// filesystem lock: one that is blocked still has frames on its kernel stack and may be on a queue.
static void task_check_idle(const struct task *task)
{
    KASSERT(task->kernel_esp == 0 && !task->waiting_on);
    KASSERT(!fs_lock_held_by(task));
}

// The caller must have left this task's CR3 before destroying its owned tables.
void task_discard(struct task *task)
{
    if (!task)
    {
        return;
    }
    task_check_idle(task);

    // Its state isn't needed any more, but the pointer must not outlive the storage: the
    // next task_new can get the same block back.
    if (task == fpu_owner)
    {
        fpu_owner = 0;
    }

    if (task->page_directory)
    {
        paging_free_4gb(task->page_directory);
    }

    // Finally free the task data
    kfree(task);
}

int task_free(struct task *task)
{
    if (!task)
    {
        return 0;
    }

    // Its slot's band is not looked at again: the next process with this id fills it anew.
    task_kernel_stack_check(task);
    task_check_idle(task);
    task_list_remove(task); // remove from the list
    task_discard(task);
    return 0;
}

void task_next(void)
{
    KASSERT(irqs_disabled());
    KASSERT(!current_task || current_task->kernel_esp == 0);
    KASSERT(!fs_lock_held_by(current_task));
    // The next task may resume inside the kernel, where no callback may still be counted: a
    // ring-3 callback that switches counts itself out first (irq_callback_abandon).
    KASSERT(!irq_callback_running());
    task_schedule();
}

void task_schedule(void)
{
    KASSERT(irqs_disabled());
    // Free, or held by a task: a lock held with no task (the boot's owner) could never be
    // given back, and every file call after it would wait for good.
    int fs_depth;
    KASSERT(fs_lock_owner(&fs_depth) || fs_depth == 0);
    if (!task_head)
    {
        PANIC("No more tasks\n", __FILE__, __LINE__);
    }

    struct task *next_task = task_get_next();
    if (!next_task)
    {
        // Every task waits. Halt with interrupts on, on this kernel stack: IRQs from here
        // come back to this loop (interrupt_handler keeps the kernel addressing for ring 0), and
        // a tick or a key wakes tasks. Any return from the halt may be a key nobody waits for,
        // an NMI or a tick with nothing due, so look again each time with IF=0. sti;hlt are back to
        // back in IRQ_ON_AND_PAUSE, so an IRQ that comes after the last look still ends the halt.
        // IRQ callbacks never free a task, so the list stays the same here.
        kernel_page();
        while (!(next_task = task_get_next()))
        {
            IRQ_ON_AND_PAUSE();
        }
    }

    // This stack may be a dead task's slot (after an exit or a fault) or a blocked task's, below
    // its saved context: check its band before leaving it, nobody else will.
    task_kernel_stack_check_running();
    task_resume(next_task);
}

void task_resume(struct task *next)
{
    KASSERT(irqs_disabled());
    KASSERT(next && next->state == TASK_RUNNABLE);
    uint32_t esp = next->kernel_esp;
    if (!esp)
    {
        task_enter_user(next);
    }

    // Saved by task_block_switch on next's own slot, above its band. If this code runs on that
    // slot too (the idle loop after next blocked, or next's own task_yield with nobody else
    // runnable), it runs below the saved context.
    uint32_t top = task_kernel_stack_top(next);
    // task_kernel_resume pops five words (edi, esi, ebx, ebp, the return address).
    KASSERT(esp >= top - TASK_KERNEL_STACK_SIZE + TASK_KERNEL_STACK_BAND && esp <= top - 5 * sizeof(uint32_t));
    task_switch(next);
    next->kernel_esp = 0;
    kernel_page();
    task_kernel_resume(esp);
}

// The current task, if it may block now. wait_queue_block checks before it links the task in.
static struct task *task_blocking(void)
{
    struct task *task = current_task;
    if (!task)
    {
        PANIC("No current task to block\n", __FILE__, __LINE__);
    }
    KASSERT(irqs_disabled());
    // A callback runs on a stack that must unwind to its EOI, and must never wait.
    KASSERT(!irq_callback_running());
    KASSERT(task->state == TASK_RUNNABLE && task->kernel_esp == 0);
    KASSERT(task == task_head || task->prev);
    return task;
}

int task_block(const uint32_t *deadline)
{
    struct task *task = task_blocking();
    task_kernel_stack_check(task);
    // task_resume takes the saved context back only from the task's own slot.
    task_kernel_stack_check_own(task);

    struct syscall_record record;
    syscall_record_save(&record);
    task->wait_timed = deadline != 0;
    if (deadline)
    {
        task->wake_tick = *deadline;
    }
    task->wait_result = WAIT_WOKEN;
    task->state = TASK_BLOCKED;
    task_block_switch(&task->kernel_esp);

    // task_resume brought it back: runnable, current, kernel CR3 and segments, IF=0.
    KASSERT(current_task == task && task->state == TASK_RUNNABLE && task->kernel_esp == 0);
    syscall_record_restore(&record);
    return task->wait_result;
}

// task_block without the wait: the state stays TASK_RUNNABLE, so task_wake_sleepers and the
// queues leave it alone, and task_schedule picks it again after the others.
void task_yield(void)
{
    struct task *task = task_blocking();
    task_kernel_stack_check(task);
    task_kernel_stack_check_own(task);

    struct syscall_record record;
    syscall_record_save(&record);
    task_block_switch(&task->kernel_esp);

    KASSERT(current_task == task && task->state == TASK_RUNNABLE && task->kernel_esp == 0);
    syscall_record_restore(&record);
}

void wait_queue_init(struct wait_queue *queue)
{
    queue->head = 0;
    queue->tail = 0;
}

int wait_queue_block(struct wait_queue *queue, const uint32_t *deadline)
{
    struct task *task = task_blocking();
    KASSERT(queue && !task->waiting_on);
    // A task holding the filesystem lock waits only for the drive, which has a deadline: a wait
    // with none could need another task's file call, and that one waits for this task.
    // (task_yield needs no deadline: the task stays runnable and runs again within one round.)
    KASSERT(!fs_lock_held_by(task) || deadline);
    task->wait_next = 0;
    if (queue->tail)
    {
        queue->tail->wait_next = task;
    }
    else
    {
        queue->head = task;
    }
    queue->tail = task;
    task->waiting_on = queue;

    int res = task_block(deadline);
    KASSERT(!task->waiting_on);
    return res;
}

static void wait_queue_remove(struct wait_queue *queue, struct task *task)
{
    struct task *prev = 0;
    struct task *t = queue->head;
    while (t && t != task)
    {
        prev = t;
        t = t->wait_next;
    }
    KASSERT(t);
    if (prev)
    {
        prev->wait_next = task->wait_next;
    }
    else
    {
        queue->head = task->wait_next;
    }
    if (queue->tail == task)
    {
        queue->tail = prev;
    }
    task->wait_next = 0;
    task->waiting_on = 0;
}

// A blocked task becomes runnable; it resumes in task_block with result.
static void task_unblock(struct task *task, int result)
{
    KASSERT(task->state == TASK_BLOCKED);
    if (task->waiting_on)
    {
        wait_queue_remove(task->waiting_on, task);
    }
    task->wait_timed = 0;
    task->wait_result = result;
    task->state = TASK_RUNNABLE;
}

struct task *wake_up_one(struct wait_queue *queue)
{
    struct task *task = queue->head;
    if (task)
    {
        task_unblock(task, WAIT_WOKEN);
    }
    return task;
}

int wake_up_all(struct wait_queue *queue)
{
    int woken = 0;
    while (wake_up_one(queue))
    {
        woken++;
    }
    return woken;
}

void task_interrupt(struct task *task)
{
    KASSERT(irqs_disabled());
    task_unblock(task, WAIT_INTERRUPTED);
}

void task_sleep_until(uint32_t deadline)
{
    struct task *task = task_current();
    if (!task)
    {
        PANIC("No current task to put to sleep\n", __FILE__, __LINE__);
    }

    task->wake_tick = deadline;
    task->state = TASK_SLEEPING;
    task_next();
}

void task_wake_sleepers(uint32_t now)
{
    for (struct task *task = task_head; task; task = task->next)
    {
        // Due when now is at or past the deadline, also across the 2^32 wrap: delays stay
        // below 2^31 ticks (pit.c), so a deadline still ahead is less than 2^31 away.
        int due = (uint32_t)(now - task->wake_tick) < 0x80000000U;
        if (task->state == TASK_SLEEPING && due)
        {
            task->state = TASK_RUNNABLE;
        }
        else if (task->state == TASK_BLOCKED && task->wait_timed && due)
        {
            task_unblock(task, WAIT_TIMED_OUT);
        }
    }
}

uint32_t task_kernel_stack_top(const struct task *task)
{
    // process_load_for_slot_with_arguments checks the id before task_new.
    KASSERT(task->process->id < RORTHOX_MAX_PROCESSES);
    return RORTHOX_KERNEL_TSS_STACK_TOP - (uint32_t)task->process->id * TASK_KERNEL_STACK_SIZE;
}

// Every way back to ring 3 comes through here (task_page for the same task), with IF=0 and
// the kernel's CR3. FPU state moves only when the owner changes, and only with FXSAVE, FNINIT
// and FXRSTOR, which never raise a pending x87 exception in ring 0.
int task_switch(struct task *task)
{
    // The outgoing task too: an overflow of its slot reaches the top of the next lower slot,
    // and that slot's own task may not run for a long time.
    if (current_task && current_task != task)
    {
        task_kernel_stack_check(current_task);
    }
    task_kernel_stack_check(task);

    if (task != fpu_owner)
    {
        if (fpu_owner)
        {
            fpu_save(fpu_owner->fpu);
        }
        fpu_restore(task->fpu);
        fpu_owner = task;
    }

    current_task = task;
    // An interrupt or syscall from ring 3 loads SS0:ESP0 from the TSS (Intel SDM Vol. 3A 6.12.1),
    // so the task's next entry starts at the top of its own slot. Whatever runs now, on the
    // caller's stack, leaves through iret or returns before that.
    tss.esp0 = task_kernel_stack_top(task);
    paging_switch(task->page_directory);
    return 0;
}

// A task about to run in ring 3: runnable, not stopped inside the kernel, not holding the
// filesystem lock.
static void task_check_user(const struct task *task)
{
    KASSERT(task && task->state == TASK_RUNNABLE && task->kernel_esp == 0);
    KASSERT(!fs_lock_held_by(task));
}

void task_enter_user(struct task *task)
{
    KASSERT(irqs_disabled());
    task_check_user(task);
    if (task->process->kill_pending)
    {
        // Killed (process_kill): it ends as itself, on its own slot. This code may run on any
        // stack (a dead task's slot, the idle loop's, the task's own), and process_terminate may
        // block, which only the own slot allows. Nothing of this task lives on its slot now (it
        // resumes in ring 3), so the move drops only what runs here.
        task_switch(task);
        kernel_page();
        task_call_on_own_stack(task_kernel_stack_top(task), process_kill_exit);
    }
    task_switch(task);
    task_return(&task->registers);
}

static void task_save_state(struct task *task, struct interrupt_frame *frame)
{
    task->registers.ip = frame->ip;
    task->registers.cs = frame->cs;
    task->registers.flags = frame->flags;
    task->registers.esp = frame->esp;
    task->registers.ss = frame->ss;
    task->registers.eax = frame->eax;
    task->registers.ebp = frame->ebp;
    task->registers.ebx = frame->ebx;
    task->registers.ecx = frame->ecx;
    task->registers.edi = frame->edi;
    task->registers.edx = frame->edx;
    task->registers.esi = frame->esi;
}

static int task_user_fragment(struct task *task, uint32_t address, uint32_t remaining,
    int write, void **physical, uint32_t *size)
{
    uint32_t available = 0;
    if (process_user_span(task->process, address, write, &available) < 0 ||
        paging_user_translate(task->page_directory->directory_entry, address, write, physical) < 0)
    {
        return -EFAULT;
    }

    uint32_t page_remaining = PAGING_PAGE_SIZE - (address & (PAGING_PAGE_SIZE - 1));
    *size = remaining;
    if (*size > available)
    {
        *size = available;
    }
    if (*size > page_remaining)
    {
        *size = page_remaining;
    }
    return 0;
}

// Kernel CR3 and IF=0 keep ownership and mappings stable across both passes.
static int task_copy_user(struct task *task, uint32_t address, void *buffer, uint32_t size, int write)
{
    if (!task || !task->process || !task->page_directory || !buffer || !size)
    {
        return -EINVARG;
    }
    if (!address || size - 1 > UINT32_MAX - address)
    {
        return -EFAULT;
    }

    // Preflight every byte before changing either destination.
    for (int copy = 0; copy < 2; copy++)
    {
        uint32_t remaining = size;
        uint32_t current = address;
        char *position = buffer;
        while (remaining)
        {
            void *physical = 0;
            uint32_t fragment = 0;
            int res = task_user_fragment(task, current, remaining, write, &physical, &fragment);
            if (res < 0)
            {
                return res;
            }
            if (copy)
            {
                if (write)
                {
                    memcpy(physical, position, fragment);
                }
                else
                {
                    memcpy(position, physical, fragment);
                }
            }
            remaining -= fragment;
            if (remaining)
            {
                current += fragment;
                position += fragment;
            }
        }
    }

    return 0;
}

// Validate the whole request, looking up ownership once per region.
int task_validate_user_span(struct task *task, struct user_ptr user, uint32_t size, int write)
{
    uint32_t address = user.addr;
    if (!task || !task->process || !task->page_directory || !size)
    {
        return -EINVARG;
    }
    if (!address || size - 1 > UINT32_MAX - address)
    {
        return -EFAULT;
    }

    while (size)
    {
        uint32_t available = 0;
        if (process_user_span(task->process, address, write, &available) < 0)
        {
            return -EFAULT;
        }
        if (available > size)
        {
            available = size;
        }
        while (available)
        {
            void *physical = 0;
            if (paging_user_translate(task->page_directory->directory_entry, address, write, &physical) < 0)
            {
                return -EFAULT;
            }
            uint32_t fragment = PAGING_PAGE_SIZE - (address & (PAGING_PAGE_SIZE - 1));
            if (fragment > available)
            {
                fragment = available;
            }
            available -= fragment;
            size -= fragment;
            if (size)
            {
                address += fragment;
            }
        }
    }
    return 0;
}

// Unlike the print-string helper, a path must fit including its terminating NUL.
int task_copy_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size)
{
    uint32_t address = user.addr;
    if (!task || !task->process || !task->page_directory || !out || !size)
    {
        return -EINVARG;
    }
    char *start = out;
    if (!address)
    {
        *start = 0;
        return -EFAULT;
    }

    while (size)
    {
        void *physical = 0;
        uint32_t fragment = 0;
        int res = task_user_fragment(task, address, size, 0, &physical, &fragment);
        if (res < 0)
        {
            *start = 0;
            return res;
        }
        const char *in = physical;
        for (uint32_t i = 0; i < fragment; i++)
        {
            out[i] = in[i];
            if (!in[i])
            {
                return 0;
            }
        }
        size -= fragment;
        if (fragment > UINT32_MAX - address)
        {
            *start = 0;
            return -EFAULT;
        }
        address += fragment;
        out += fragment;
    }
    *start = 0;
    return -EINVARG;
}

int task_copy_from_user(struct task *task, void *destination, struct user_ptr source, uint32_t size)
{
    return task_copy_user(task, source.addr, destination, size, 0);
}

int task_copy_to_user(struct task *task, struct user_ptr destination, const void *source, uint32_t size)
{
    return task_copy_user(task, destination.addr, (void*)source, size, 1);
}

// Copies a NUL-terminated string from user memory through the same ownership and page checks as
// task_copy_from_user, one fragment at a time, so it may end anywhere inside owned memory.
// A string longer than max - 1 is cut and still terminated.
int task_copy_string_from_user(struct task *task, struct user_ptr user, char *out, int max)
{
    uint32_t address = user.addr;
    if (!task || !task->process || !task->page_directory || !out || max <= 0)
    {
        return -EINVARG;
    }
    char *start = out;
    if (!address)
    {
        *start = 0;
        return -EFAULT;
    }

    uint32_t remaining = (uint32_t)max - 1;
    while (remaining)
    {
        void *physical = 0;
        uint32_t fragment = 0;
        int res = task_user_fragment(task, address, remaining, 0, &physical, &fragment);
        if (res < 0)
        {
            *start = 0;
            return res;
        }

        const char *in = physical;
        for (uint32_t i = 0; i < fragment; i++)
        {
            out[i] = in[i];
            if (!in[i])
            {
                return 0;
            }
        }

        if (fragment > UINT32_MAX - address)
        {
            *start = 0;
            return -EFAULT;
        }
        out += fragment;
        address += fragment;
        remaining -= fragment;
    }

    *out = 0;
    return 0;
}

void task_current_save_state(struct interrupt_frame *frame)
{
    if (!task_current())
    {
        PANIC("No current task to save\n", __FILE__, __LINE__);
    }

    struct task *task = task_current();
    task_save_state(task, frame);
}

/*
    Take us out of the kernel page (page directory)
    and loads us into the task page directory.
*/
int task_page(void)
{
    // Only on a way back to ring 3, so a task is current.
    struct task *task = current_task;
    task_check_user(task);
    user_registers();
    task_switch(task);
    return 0;
}

int task_page_task(struct task *task)
{
    user_registers();
    paging_switch(task->page_directory);
    return 0;
}

/*
    The current system is single-threded
    There is no ability for multiple tasks to be running at once.
    the way have have written this code allows for it to be implemented more easily later on.
    Multitasking is just flipping the register back and forth.
*/
void task_run_first_ever_task(void)
{
    if (!task_head)
    {
        PANIC("task_run_first_ever_task(): No task exists!\n", __FILE__, __LINE__);
    }
    // The boot's loads held the filesystem lock with no current task: it must be free again.
    int depth;
    fs_lock_owner(&depth);
    KASSERT(depth == 0);

    task_enter_user(task_head);
}

int task_init(struct task *task, struct process *process)
{
    // FXSAVE/FXRSTOR on a misaligned area is a #GP in ring 0.
    if ((uintptr_t)task->fpu % FPU_STATE_ALIGN)
    {
        return -EINVARG;
    }

    memset(task, 0, sizeof(struct task));
    // A new task starts with the clean state, never with what the CPU holds now.
    fpu_task_init(task->fpu);
    // Keep kernel storage supervisor-writable, including entry and return stacks: the kernel's
    // tables are shared. Only owned user pages are overlaid, in private copies of the tables they
    // fall in, under kernel CR3 before task CR3 reload.
    task->page_directory = paging_new_directory(kernel_paging_chunk());
    if (!task->page_directory)
    {
        return -EIO;
    }

    task->registers.ip = RORTHOX_PROGRAM_VIRTUAL_ADDRESS;
    if (process->filetype == PROCESS_FILETYPE_ELF)
    {
        task->registers.ip = elf_header(process->elf_file)->e_entry;
    }

    task->registers.ss = USER_DATA_SEGMENT;
    task->registers.cs = USER_CODE_SEGMENT;
    task->registers.esp = RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START;

    task->process = process;
    task->state = TASK_RUNNABLE;
    task->wake_tick = 0;

    return 0;
}

// Unchecked translation: use checked copies for user pointers, not this helper.
void *task_virtual_address_to_physical(struct task *task, void *virtual_address)
{
    return paging_get_physical_address(task->page_directory->directory_entry, virtual_address);
}
