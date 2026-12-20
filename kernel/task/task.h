#ifndef TASK_H
#define TASK_H

#include <stddef.h>
#include "config.h"
#include "memory/paging/paging.h"
#include "include/kernel/fpu.h"

#ifdef __cplusplus
extern "C" {
#endif

struct interrupt_frame;

// This will hold the CPU registers
// Because if we decide making it multi-tasking we will need to be able to flik between them
struct registers
{
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;

    uint32_t ip; // command that was last executed
    uint32_t cs;
    uint32_t flags;
    uint32_t esp;
    uint32_t ss;
};

// task.asm (task_return, restore_general_purpose_registers) reads these by offset
_Static_assert(offsetof(struct registers, ip) == 28, "task.asm reads ip at 28");
_Static_assert(offsetof(struct registers, cs) == 32, "task.asm reads cs at 32");
_Static_assert(offsetof(struct registers, flags) == 36, "task.asm reads flags at 36");
_Static_assert(offsetof(struct registers, esp) == 40, "task.asm reads esp at 40");
_Static_assert(offsetof(struct registers, ss) == 44, "task.asm reads ss at 44");
_Static_assert(sizeof(struct registers) == 48, "struct registers must stay 48 bytes");

struct process;

enum task_state
{
    TASK_RUNNABLE = 0,
    // Waits for wake_tick (syscall 12). The scheduler skips it until the PIT tick wakes it.
    TASK_SLEEPING,
    // Waits for a key (syscall 33). The scheduler skips it until keyboard_push gives it one.
    TASK_WAIT_KEY,
    // Stopped inside the kernel (task_block), usually on a wait queue. It keeps its kernel stack
    // and resumes in the function that blocked, not in ring 3.
    TASK_BLOCKED,
};
// Tests and gdb read the state by number.
_Static_assert(TASK_RUNNABLE == 0 && TASK_SLEEPING == 1 && TASK_WAIT_KEY == 2 && TASK_BLOCKED == 3,
               "task states keep their numbers");

struct wait_queue;

struct task
{
    /*
    *   Task Identifier
    */
    unsigned int id;

    /*
    *   The page directory of the task
    */
    struct paging_4gb_chunk *page_directory;

    /*
    *   The registers of the task when the task is not running
    */
    struct registers registers;

    /*
    *   The process of the task
    */
    struct process *process;

    /*
    *   [Scheduler] Time required to complete the task
    */
    int burstTime;

    /*
    *   [Scheduler] Remaining time to complete the task
    */
    int remainingTime;

    /*
    *   The next task in the linked list
    */
    struct task *next;

    /*
    *   Previous in the linked list
    */
   struct task *prev;

   /*
    *   Runnable, sleeping, waiting for a key or blocked, and the PIT tick a sleeping task wakes
    *   at (for a blocked task with wait_timed: its deadline)
    */
   enum task_state state;
   uint32_t wake_tick;

   /*
    *   While blocked, or yielded (task_yield), and until it runs again: the ESP task_block_switch
    *   saved on the task's own kernel stack, where it resumes. 0 when the task resumes in ring 3
    *   from registers. A runnable task with kernel_esp != 0 was woken or yielded inside the kernel.
    */
   uint32_t kernel_esp;
   /*
    *   The wait queue the task is on (at most one) and the next task on it, or NULL
    */
   struct wait_queue *waiting_on;
   struct task *wait_next;

   /*
    *   x87/MMX/SSE state (FXSAVE image) while the task doesn't own the FPU. Kernel-only:
    *   the kernel writes it with FXSAVE or the clean image and nothing else. Last, so the
    *   fields above keep their offsets.
    */
   uint8_t fpu[FPU_STATE_SIZE] __attribute__((aligned(FPU_STATE_ALIGN)));

   /*
    *   A blocked task: whether wake_tick is a deadline, and how the wait ended (WAIT_WOKEN,
    *   WAIT_TIMED_OUT or WAIT_INTERRUPTED)
    */
   int wait_timed;
   int wait_result;
};

// gdb and the tests read the fields before fpu by offset (32-bit kernel; host checks are 64-bit).
_Static_assert(sizeof(void *) != 4 || offsetof(struct task, fpu) == 0x60, "fpu stays at 0x60");
_Static_assert(offsetof(struct task, fpu) % FPU_STATE_ALIGN == 0, "FXSAVE needs a 16-byte aligned area");
_Static_assert(sizeof(((struct task *)0)->fpu) == FPU_STATE_SIZE, "the FXSAVE area is 512 bytes");
// task_new takes one kernel heap block per task.
_Static_assert(sizeof(struct task) <= RORTHOX_HEAP_BLOCK_SIZE, "a task must fit one heap block");

// Each process id has its own kernel stack, a fixed slot in the TSS stack region: slot id ends at
// RORTHOX_KERNEL_TSS_STACK_TOP - id * TASK_KERNEL_STACK_SIZE, so slot 0 (the shell) ends at the
// region's top. A task enters the kernel from ring 3 at the top of its own slot (task_switch sets
// TSS esp0). The lowest TASK_KERNEL_STACK_BAND bytes of a slot hold TASK_KERNEL_STACK_CANARY;
// a stack that grew into them panics at the next switch or return to ring 3. A neighbour that
// overflows reaches the top of this slot and is caught by its own band. There is no guard page.
// The build refuses a kernel frame over 3,072 B (-Wframe-larger-than; the largest is fat16_rename,
// 2,480 B), so a frame can't step over the band. Deepest use measured: 5,768 B, plus about 1 KiB
// that runs below a blocked task (task_block, the idle loop, a ring-0 IRQ and its callback): 60 KiB
// above the band.
#define TASK_KERNEL_STACK_SIZE 0x10000
#define TASK_KERNEL_STACK_BAND 0x1000
#define TASK_KERNEL_STACK_CANARY 0x5354414BU
_Static_assert((RORTHOX_MAX_PROCESSES * TASK_KERNEL_STACK_SIZE) <= RORTHOX_KERNEL_TSS_STACK_SIZE,
               "every process's kernel stack fits the TSS stack region");
_Static_assert(RORTHOX_KERNEL_TSS_STACK_TOP % 16 == 0 && TASK_KERNEL_STACK_SIZE % 16 == 0,
               "kernel stack tops are 16-byte aligned");
_Static_assert(TASK_KERNEL_STACK_BAND % 4 == 0 && TASK_KERNEL_STACK_BAND < TASK_KERNEL_STACK_SIZE,
               "the canary band is whole words at the bottom of a slot");
_Static_assert(TASK_KERNEL_STACK_SIZE - TASK_KERNEL_STACK_BAND >= 4 * 0x2000,
               "at least 4x the deepest kernel stack use (about 7 KiB) above the band");

// A FIFO of tasks blocked in the kernel until someone wakes them, linked through
// task->wait_next. A task is on at most one queue (task->waiting_on). Queues change only with
// IF=0 (kernel code, and IRQ callbacks that wake), so each operation is atomic.
struct wait_queue
{
    struct task *head;
    struct task *tail;
};
#define WAIT_QUEUE_INIT \
    {                   \
        0, 0            \
    }
// What wait_queue_block and task_block return.
#define WAIT_WOKEN 0
#define WAIT_TIMED_OUT 1
// Ended early by task_interrupt (a kill, process_kill)
#define WAIT_INTERRUPTED 2

// Construct a detached task; publish it exactly once after setup succeeds.
struct task *task_new(struct process *process);
void task_publish(struct task *task);
// Destroy a detached task whose page directory is inactive.
void task_discard(struct task *task);
// The task the running kernel stack works for. NULL at boot until the first task runs and after
// the current task was freed (an exit or a fault), until the next one runs.
struct task *task_current(void);
// The task whose x87/SSE state is in the CPU, or NULL.
struct task *task_fpu_owner(void);
struct task *task_get_next(void);
// Unlink and destroy a published task.
int task_free(struct task *task);

// The address right above the task's kernel stack slot (its TSS esp0).
uint32_t task_kernel_stack_top(const struct task *task);
// kstack.c: fills the canary band of the task's slot. task_new, before the task is published.
void task_kernel_stack_init(const struct task *task);
// kstack.c: PANICs "Kernel stack overflow" with the slot if its canary band changed.
void task_kernel_stack_check(const struct task *task);
// kstack.c: the same for the slot the CPU's stack is in now (nothing if it is in none, at boot).
void task_kernel_stack_check_running(void);
// kstack.c: PANICs unless the CPU's stack is in the task's own slot, above its band (task_block).
void task_kernel_stack_check_own(const struct task *task);

// Switches to the next runnable task and does not return. If every task waits, halts with
// interrupts on until a PIT tick or a key wakes one. IF=0, kernel CR3, on the kernel stack of
// whichever task called it (the idle loop too).
// No master PIC interrupt may still be in service: a caller coming from an IRQ sends its EOI
// first. The 8259 holds back that IRQ and every lower-priority one while it is in service
// (IRQ0 blocks both the tick and the keyboard), so the idle halt could wait forever.
// It drops the caller's kernel stack, so the current task, if any, must resume in ring 3.
void task_next(void) __attribute__((noreturn));
// Picks the next runnable task (the idle loop above) and resumes it; task_next and
// task_block_switch end here. Not for other callers.
void task_schedule(void) __attribute__((noreturn));
// Runs next: in the kernel where it blocked or yielded (kernel_esp != 0), else in ring 3
// (task_enter_user). IF=0. Does not return.
void task_resume(struct task *next) __attribute__((noreturn));

// Stops the current task inside the kernel until it is woken (wake_up_one/all for a task on a
// queue) or, with a deadline, until the PIT counter reaches *deadline (wrap-safe, less than 2^31
// ticks ahead). Other tasks run meanwhile; the task keeps its kernel stack and its place here.
// Returns WAIT_WOKEN or WAIT_TIMED_OUT, with kernel CR3 and segments, as the current task again.
// IF=0, not in an IRQ callback, not at boot (PANIC). Call it with kernel CR3, on the task's own
// kernel stack. Callers must expect any global state that another task can change to have changed.
int task_block(const uint32_t *deadline);
// For a kernel path that holds the CPU for a long time with IF=0: gives every other runnable
// task a turn, then comes back. The task stays runnable and on no queue, and task_get_next
// starts after it, so it runs again last in the round (at once when no other task can run). It
// keeps its kernel stack and what it holds, the filesystem lock too: it comes back within one
// round, so nobody waits for it for long. Same rules as task_block: IF=0, kernel CR3, on the
// task's own kernel stack, not in an IRQ callback, not at boot (PANIC). Returns with kernel CR3
// and segments, as the current task again.
void task_yield(void);
void wait_queue_init(struct wait_queue *queue);
// Puts the current task at the tail of queue and blocks it (task_block); a deadline that passes
// first takes it off the queue.
int wait_queue_block(struct wait_queue *queue, const uint32_t *deadline);
// Makes the task at the head of queue runnable and returns it (NULL if the queue is empty). Wakes
// only; the caller decides whether to switch. Callable from IRQ callbacks.
struct task *wake_up_one(struct wait_queue *queue);
// Makes every task on queue runnable, in queue order. Returns how many.
int wake_up_all(struct wait_queue *queue);
// Makes a blocked task runnable (taken off its queue): its task_block returns WAIT_INTERRUPTED.
// The caller decides which waits may end so (process_kill). IF=0, callable from IRQ callbacks.
void task_interrupt(struct task *task);
// task.asm: saves ebp, ebx, esi, edi and the ESP at *save, then calls task_schedule.
void task_block_switch(uint32_t *save);
// task.asm: loads esp, pops what task_block_switch pushed and returns from it.
void task_kernel_resume(uint32_t esp) __attribute__((noreturn));
// task.asm: loads ESP with stack_top and calls function there, which must not return. Whatever ran
// on the old stack is dropped. IF=0, kernel CR3 and segments.
void task_call_on_own_stack(uint32_t stack_top, void (*function)(void)) __attribute__((noreturn));
// Marks the current task sleeping until the PIT counter reaches deadline, then task_next().
// Does not return: the caller's kernel stack is dropped. Set the task's result first
// (arch_task_set_return).
void task_sleep_until(uint32_t deadline) __attribute__((noreturn));
// Wakes every sleeping task whose deadline is due at now (wrap-safe), and every blocked task
// with a due deadline (taken off its queue, WAIT_TIMED_OUT). IF=0, from the PIT tick, which comes
// from ring 3, the idle loop or, with no task, a disk wait. A task waiting for a key stays: only its key wakes it.
void task_wake_sleepers(uint32_t now);
int task_switch(struct task *task);
// Every direct return to ring 3 (program start, the first task, task_resume): checks the task,
// switches to it and leaves through task_return. A task whose process was killed never gets
// there: it ends on its own kernel stack slot instead (process_kill_exit). IF=0, kernel CR3.
void task_enter_user(struct task *task) __attribute__((noreturn));
int task_page(void);
int task_page_task(struct task *task);

void task_run_first_ever_task(void);

// Will drop us into user land
void task_return(struct registers *regs) __attribute__((noreturn));

void restore_general_purpose_registers(struct registers *regs);
void user_registers(void);

void task_current_save_state(struct interrupt_frame *frame);

// An address in a program's memory. The kernel never dereferences it: it reaches the bytes only
// through the checked copies below. A struct, so the compiler refuses to mix it up with a count
// or a kernel pointer. It covers top-level syscall arguments; pointer fields inside copied ABI
// structs (command_argument.next, process_arguments.argv) stay raw and are only zeroed, followed
// through the copy functions, or written.
// No arithmetic helper on purpose: a caller that steps through a user structure needs one that
// refuses to wrap.
struct user_ptr
{
    uint32_t addr;
};
_Static_assert(sizeof(struct user_ptr) == 4, "a user pointer is one argument word");
// Takes a uint32_t so that passing a pointer is a compile error; a raw pointer field
// is cast by its caller where it can be seen.
static inline struct user_ptr user_ptr_from_word(uint32_t word)
{
    return (struct user_ptr){ word };
}
static inline int user_ptr_is_null(struct user_ptr p)
{
    return p.addr == 0;
}

// Checked copies require kernel CR3, IF=0 and a kernel-owned buffer. They return 0; -EFAULT for
// memory the process can't use for this access; -EINVARG for a size of 0, a string without its NUL
// within its limit (path copy) or a kernel argument error. On a user memory or length error the
// string copies leave an empty string in out.
int task_copy_from_user(struct task *task, void *destination, struct user_ptr source, uint32_t size);
int task_copy_to_user(struct task *task, struct user_ptr destination, const void *source, uint32_t size);
int task_validate_user_span(struct task *task, struct user_ptr address, uint32_t size, int write);
int task_copy_path_from_user(struct task *task, struct user_ptr address, char *out, uint32_t size);
int task_copy_string_from_user(struct task *task, struct user_ptr address, char *out, int max);
void *task_virtual_address_to_physical(struct task *task, void *virtual_address);

#ifdef __cplusplus
}
#endif

#endif // !TASK_H