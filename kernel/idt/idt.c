#include "include/kernel/kconfig.h"
#include "idt.h"
#include "config.h"
#include "kernel.h"
#include "memory/memory.h"
#include "task/task.h"
#include "status.h"
#include "task/process.h"
#include "include/kernel/sys.h"
#include "include/kernel/assert.h"
#include "include/kernel/tty.h"
#include "include/kernel/panic.h"
#include "include/kernel/protocol.h"
#include "string/string.h"
#include "isr80h/isr80h.h"
#include "isr80h/syscall.h"

struct idt_desc idt_descriptors[RORTHOX_TOTAL_INTERRUPTS];
struct idtr_desc idtr_descriptor;

_Static_assert(RORTHOX_TOTAL_INTERRUPTS == 256, "x86 has 256 interrupt vectors");

extern void *interrupt_pointer_table[RORTHOX_TOTAL_INTERRUPTS];

static INTERRUPT_CALLBACK_FUNCTION interrupt_callbacks[RORTHOX_TOTAL_INTERRUPTS];
// IRQ callbacks in progress (irq_callback_running).
static int irq_callbacks_in_service;

extern void idt_load(struct idtr_desc *ptr);
extern void isr80h_wrapper(void);

// Set once a fatal exception is being reported. Anything that comes in after that halts (a
// ring 0 NMI only once PANIC has halted).
static volatile int exception_fatal = 0;
// Set by the first exception during that report, which writes one line about itself.
static volatile int exception_nested = 0;

int current_syscall = -1;
struct syscall_snapshot current_syscall_args = { .nr = -1 };

void syscall_record_end(void)
{
    current_syscall = -1;
    current_syscall_args.nr = -1;
}

void syscall_record_save(struct syscall_record *record)
{
    record->nr = current_syscall;
    record->args = current_syscall_args;
}

void syscall_record_restore(const struct syscall_record *record)
{
    current_syscall = record->nr;
    current_syscall_args = record->args;
}

static void __attribute__((noreturn)) exception_fatal_stop(int interrupt, struct interrupt_frame *frame, uint32_t cr2, const char *msg)
{
    exception_fatal = 1;
    // The exception line, and the frame for PANIC's report (registers and backtrace).
    panic_set_exception(interrupt, frame, cr2);
    PANIC(msg, __FILE__, __LINE__);
}

// CPU exceptions (vectors below 0x20). A fault in ring 3 ends the process of the task that
// was running, the same way as an exit. A fault in the kernel and a double fault halt.
// Only a ring 0 NMI returns.
static void idt_handle_exception(int interrupt, struct interrupt_frame *frame, uint32_t cr2)
{
    // The interrupted code may have had user segments loaded. Don't touch CR3 here: the
    // IDT is live before the kernel page directory exists.
    kernel_registers();
    int from_user = (frame->cs & 3) == 3;
    if (from_user)
    {
        // Ring 3 was running, so no syscall is: one that left through task_return is over.
        current_syscall = -1;
        current_syscall_args.nr = -1;
        irq_callbacks_in_service = 0;
    }
    if (exception_fatal)
    {
        // An NMI while the report of a fatal exception is still being written goes back to
        // it (the NMI stub restores the segments), so the report isn't cut short. Once PANIC
        // has halted, and for anything else, halt here.
        if (interrupt == 2 && !from_user && !panic_halted)
        {
            return;
        }
        if (interrupt != 2 && !exception_nested)
        {
            exception_nested = 1;
            panic_nested_exception(interrupt, frame);
        }
        PAUSE();
    }

    if (interrupt == 2)
    {
        // An NMI is not the task's fault. From ring 3, switch tasks as before. From ring 0,
        // go back to the kernel (the stub restores its segments).
        if (from_user)
        {
            kernel_page();
            task_current_save_state(frame);
            task_next();
        }
        return;
    }

    // #MC (18) is not special: CR4.MCE is clear, so a real machine check shuts the CPU down
    // and vector 18 only comes from a software int.
    if (interrupt == 8 || !from_user)
    {
        exception_fatal_stop(interrupt, frame, cr2, "Kernel exception");
    }

    // The task that was running, not process_current() (that is the keyboard owner).
    struct task *task = task_current();
    if (!task || !task->process || task->process->task != task ||
        process_get(task->process->id) != task->process)
    {
        exception_fatal_stop(interrupt, frame, cr2, "Invalid faulting task");
    }

    // Leave the task's page directory before process_terminate frees it
    kernel_page();
    protocol_line(PROTOCOL_FAULT, itoa(interrupt), task->process->filename);
    // The status wait reports for a program a CPU exception ended
    task->process->exit_status = -EFAULT;
    // The line below goes to the program's own console: once the task is freed no task runs
    int console = task->process->console;
    if (process_terminate(task->process) < 0)
    {
        exception_fatal_stop(interrupt, frame, cr2, "Failed to terminate faulting process");
    }
    // A normal exit prints nothing (the parent gets the status); a program the CPU stopped does
    vt_write_to(console, "Process was terminated\n");

    task_next();
}

void interrupt_handler(int interrupt, struct interrupt_frame *frame, uint32_t cr2)
{
    if (interrupt < 0x20)
    {
        idt_handle_exception(interrupt, frame, cr2);
        return;
    }

    // From ring 3 the task's registers are saved and its addressing is put back before the
    // iret, also when no callback is set (iret to ring 3 drops kernel data selectors). From
    // ring 0 it is the idle loop in task_next or, with no task, a disk wait (disk.c): the frame
    // holds no task state and the kernel addressing stays.
    // Interrupt gates clear IF. Checked before kernel_page(), which needs the kernel page directory.
    KASSERT(irqs_disabled());
    // kernel_page() loads the kernel data segments first: ring 3 may have left any selector in
    // DS, even a null one, and the frame is read through DS.
    kernel_page();
    int from_user = (frame->cs & 3) == 3;
    if (from_user)
    {
        // Ring 3 was running, so no syscall is: one that left through task_return is over.
        current_syscall = -1;
        current_syscall_args.nr = -1;
        // Nor is a callback: a timer tick that switched tasks never came back to count itself out.
        irq_callbacks_in_service = 0;
    }
    // Counted before the callback: from ring 3 the IRQ0 callback switches tasks and never comes
    // back here. A spurious IRQ7/IRQ15 gets no callback and no EOI here (pic_irq_enter sent the
    // one it needs), but ring 3 still gets its addressing back.
    if (!pic_irq_enter(interrupt))
    {
        if (from_user)
        {
            task_page();
        }
        return;
    }
    if (interrupt_callbacks[interrupt] != 0)
    {
        if (from_user)
        {
            task_current_save_state(frame);
        }
        irq_callbacks_in_service++;
        interrupt_callbacks[interrupt](frame);
        irq_callbacks_in_service--;
    }

    if (from_user)
    {
        task_page();
    }
    // ack interrupt
    pic_send_eoi(interrupt);
}

static void idt_set(int interrupt_no, void *address)
{
    struct idt_desc *desc = &idt_descriptors[interrupt_no];
    desc->offset_1 = (uint32_t) address & 0x0000ffff;
    desc->selector = KERNEL_CODE_SELECTOR;
    desc->zero = 0x00;
    // 32-bit interrupt gates. Only the syscall and the debugging traps #BP (int3) and #OF (into)
    // are DPL 3 (0xEE); every other gate is DPL 0 (0x8E), so a software "int n" from ring 3
    // gets #GP instead of faking an IRQ or an exception. The interrupts-off asserts in the
    // handlers rely on every gate, 0x80 included, being an interrupt gate (IF cleared on entry).
    int user_gate = interrupt_no == RORTHOX_SYSCALL_VECTOR || interrupt_no == 3 || interrupt_no == 4;
    desc->type_attr = user_gate ? 0xEE : 0x8E;
    desc->offset_2 = (uint32_t) address >> 16;
}

void idt_init(void)
{
    memset(idt_descriptors, 0, sizeof(idt_descriptors));
    idtr_descriptor.limit = sizeof(idt_descriptors) - 1;
    idtr_descriptor.base = (uint32_t) idt_descriptors;

    for(int i = 0; i <RORTHOX_TOTAL_INTERRUPTS; i++)
    {
        idt_set(i, interrupt_pointer_table[i]);
    }

    idt_set(RORTHOX_SYSCALL_VECTOR, isr80h_wrapper);

    // Load the interrupt descriptor table
    idt_load(&idtr_descriptor);
}

int idt_register_interrupt_callback(int interrupt, INTERRUPT_CALLBACK_FUNCTION interrupt_callback)
{
    if (interrupt < 0 || interrupt >= RORTHOX_TOTAL_INTERRUPTS)
    {
        return -EINVARG;
    }

    interrupt_callbacks[interrupt] = interrupt_callback;
    return 0;
}

int irq_callback_running(void)
{
    return irq_callbacks_in_service != 0;
}

void irq_callback_abandon(void)
{
    irq_callbacks_in_service = 0;
}

// The arguments live in this callee's frame, not in isr80h_handler's: a local array there would
// make -fstack-protector-strong read the guard in its prologue, through the user's DS, before
// kernel_page(). noinline keeps it that way at -O2.
static intptr_t __attribute__((noinline)) isr80h_dispatch(int command, const struct interrupt_frame *frame)
{
    struct syscall_args args;
    arch_syscall_args(frame, &args);
    // The wrapper pushed the same eax that pushad saved in the frame.
    KASSERT(args.nr == (uint32_t)command);
    // A copy for the panic report, not a pointer into this frame: a handler that leaves through
    // task_return never comes back to clear it.
    for (int i = 0; i < SYSCALL_MAX_ARGS; i++)
    {
        current_syscall_args.arg[i] = args.arg[i];
    }
    current_syscall_args.nr = current_syscall;
    return syscall_dispatch(&args);
}

void *isr80h_handler(int command, struct interrupt_frame *frame)
{
    // The kernel data segments and directory before any memory access: ring 3 may have left any
    // selector in DS, even a null one. Then the syscall for the panic report, before anything
    // here can panic. eax is the caller's choice: only a number in the table is kept.
    kernel_page();
    current_syscall = (uint32_t)command < SYSCALL_COUNT ? command : -1;
    current_syscall_args.nr = -1;
    irq_callbacks_in_service = 0; // a syscall comes from ring 3, so no IRQ callback is running
    KASSERT(irqs_disabled());
    void *res = 0;
    task_current_save_state(frame); // save the registers from this frame into the task
    struct task *entering = task_current();
    // A killed process (process_kill) starts nothing new: it ends here, on its own slot
    if (entering->process->kill_pending)
    {
        process_kill_exit();
    }
    res = (void*)isr80h_dispatch(command, frame);
    current_syscall = -1;
    current_syscall_args.nr = -1;
    // A handler that returns ends on the task that entered; the ones that switch tasks leave
    // through task_return and never get here.
    KASSERT(task_current() == entering);
    // Killed during the call (a wait it was in, or kill of itself): it ends before the result
    // reaches it, so no syscall ever returns the -EINTR of a kill
    if (entering->process->kill_pending)
    {
        process_kill_exit();
    }
    // The result goes back to the caller through its frame. Store it before task_page(), while the
    // kernel page directory is still loaded. Only a handler that returns gets here, so frame is the caller's.
    arch_syscall_set_return(frame, (intptr_t)res);
    task_page();
    return res;
}
