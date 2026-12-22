#include <stddef.h>
#include <stdint.h>
#include "arch/arch.h"
#include "include/kernel/panic.h"
#include "include/kernel/console.h"
#include "include/kernel/klog.h"
#include "include/kernel/tty.h"
#include "config.h"
#include "interrupt/interrupt.h"
#include "isr80h/isr80h.h"
#include "isr80h/syscall.h"
#include "task/process.h"
#include "task/task.h"
#include "fs/file.h"
#include "disk/disk.h"
#include "memory/heap/kheap.h"

/*
 * The panic report after PANIC's first line: what the CPU was doing, where it was called from
 * and what the kernel logged last. It goes to the consoles (debugcon in debug and test builds,
 * the serial port in every build); the screen keeps its layout and gets only the exception line.
 * Everything here reads memory it has checked first, so a broken stack or task list shortens
 * the report instead of faulting in it. The registers and the backtrace come from the
 * architecture (arch_panic_registers, arch_backtrace).
 */

#define PANIC_LOG_LINES 10

// The task list (task.c), read for the tasks: line.
extern struct task *task_head;

// Set by panic_set_exception; NULL for a PANIC without an exception.
static const struct interrupt_frame *panic_frame;
static int panic_vector;
static uintptr_t panic_cr2;
static struct panic_line panic_exception_line;

// Intel SDM Vol. 3A, Table 6-1; 28, 29 and 30 are AMD's (APM Vol. 2), "-" is reserved.
// clang-format off
static const char panic_exception_names[32][4] = {
    "#DE", "#DB", "NMI", "#BP", "#OF", "#BR", "#UD", "#NM", "#DF", "CSO", "#TS", "#NP", "#SS", "#GP", "#PF", "-",
    "#MF", "#AC", "#MC", "#XM", "#VE", "#CP", "-", "-", "-", "-", "-", "-", "#HV", "#VC", "#SX", "-",
};
// clang-format on

void panic_line_str(struct panic_line *line, const char *str)
{
    while (*str && line->len < sizeof(line->text) - 2)
    {
        line->text[line->len++] = *str++;
    }
    line->text[line->len] = 0;
}

// Text a program or a broken kernel chose: printable ASCII only, at most max bytes.
static void line_printable(struct panic_line *line, const char *str, size_t max)
{
    char c[2] = {0, 0};
    for (size_t i = 0; i < max && str[i]; i++)
    {
        c[0] = str[i] >= 0x20 && str[i] <= 0x7e ? str[i] : '?';
        panic_line_str(line, c);
    }
}

void panic_line_dec(struct panic_line *line, uint32_t value)
{
    char digits[11];
    int i = sizeof(digits) - 1;
    digits[i] = 0;
    do
    {
        digits[--i] = '0' + value % 10;
        value /= 10;
    } while (value);
    panic_line_str(line, &digits[i]);
}

// "0x" and the lowest digits hex digits of value (at most 16).
static void line_digits(struct panic_line *line, uint64_t value, int digits)
{
    char hex[19] = "0x";
    for (int i = 0; i < digits; i++)
    {
        hex[2 + i] = "0123456789abcdef"[(value >> (4 * (digits - 1 - i))) & 0xf];
    }
    hex[2 + digits] = 0;
    panic_line_str(line, hex);
}

// "0x........"
static void line_word(struct panic_line *line, uint32_t value)
{
    line_digits(line, value, 8);
}

// "0x" and as many digits as a pointer has.
static void line_addr(struct panic_line *line, uintptr_t value)
{
    line_digits(line, value, 2 * sizeof(uintptr_t));
}

// " name=" or " " (no space at the start of a line or after one), before a number.
static void line_name(struct panic_line *line, const char *name)
{
    if (line->len && line->text[line->len - 1] != ' ')
    {
        panic_line_str(line, " ");
    }
    if (name)
    {
        panic_line_str(line, name);
        panic_line_str(line, "=");
    }
}

// " name=0x........" (no space at the start of a line or after one).
void panic_line_hex(struct panic_line *line, const char *name, uint32_t value)
{
    line_name(line, name);
    line_word(line, value);
}

void panic_line_addr(struct panic_line *line, const char *name, uintptr_t value)
{
    line_name(line, name);
    line_addr(line, value);
}

// Writes the line and a newline to the consoles and empties it.
void panic_line_end(struct panic_line *line)
{
    line->text[line->len] = '\n';
    console_write(line->text, line->len + 1);
    line->len = 0;
    line->text[0] = 0;
}

void panic_set_exception(int vector, const struct interrupt_frame *frame, uintptr_t cr2)
{
    panic_frame = frame;
    panic_vector = vector;
    panic_cr2 = cr2;
    struct panic_line *line = &panic_exception_line;
    line->len = 0;
    panic_line_str(line, "exception:");
    panic_line_hex(line, "vector", vector);
    panic_line_hex(line, "error", arch_frame_error(frame));
    if (vector == 14)
    {
        panic_line_addr(line, "cr2", cr2);
    }
    // Written now, before the panic line; the screen gets the same text later.
    console_write(line->text, line->len);
    console_write("\n", 1);
}

void panic_nested_exception(int vector, const struct interrupt_frame *frame)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "exception during the panic report:");
    panic_line_hex(&line, "vector", vector);
    panic_line_hex(&line, "error", arch_frame_error(frame));
    panic_line_addr(&line, "ip", arch_frame_ip(frame));
    panic_line_end(&line);
}

static int panic_heap_object(const void *ptr, size_t size)
{
    return kheap_holds(ptr, size);
}

static const char *panic_task_state(enum task_state state)
{
    switch (state)
    {
    case TASK_RUNNABLE:
        return "runnable";
    case TASK_SLEEPING:
        return "sleeping";
    case TASK_WAIT_KEY:
        return "wait-key";
    case TASK_BLOCKED:
        return "blocked";
    }
    return "state?";
}

static void panic_task(void)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "task:");
    struct task *task = task_current();
    if (!task)
    {
        panic_line_str(&line, " none");
    }
    else if (!panic_heap_object(task, sizeof(*task)) ||
             !task->process || !panic_heap_object(task->process, sizeof(*task->process)))
    {
        // Not a task the kernel allocated, or one without a process: don't follow it.
        panic_line_addr(&line, 0, (uintptr_t)task);
    }
    else
    {
        panic_line_str(&line, " pid=");
        panic_line_dec(&line, task->process->pid);
        panic_line_str(&line, " parent=");
        panic_line_dec(&line, task->process->parent_pid);
        // Consoles are 1 to 4 for people (Alt+F1 to Alt+F4)
        panic_line_str(&line, " console=");
        panic_line_dec(&line, task->process->console + 1);
        panic_line_str(&line, " ");
        panic_line_str(&line, panic_task_state(task->state));
        panic_line_str(&line, " ");
        line_printable(&line, task->process->filename, sizeof(task->process->filename));
    }
    panic_line_end(&line);
}

// One item (" <text>") of a line that lists many. Once an item and a closing " ..." no longer
// both fit, the line ends with " ..." and takes no more items.
static void panic_line_item(struct panic_line *line, int *full, const struct panic_line *item)
{
    if (*full)
    {
        return;
    }
    if (line->len + item->len + sizeof(" ...") - 1 > sizeof(line->text) - 2)
    {
        panic_line_str(line, " ...");
        *full = 1;
        return;
    }
    panic_line_str(line, item->text);
}

// The wait queue a blocked task is on, by name: the filesystem lock's or the disk's.
static const char *panic_queue_name(const struct wait_queue *queue)
{
    if (queue == &fs_lock_waiters)
    {
        return "[fs]";
    }
    if (queue == &ata_queue)
    {
        return "[ata]";
    }
    return queue ? "[?]" : "";
}

// "tasks:", the filesystem lock (fs_lock=free, or fs_lock=<task id>/<depth>, boot for the kernel
// while it boots), then <task id>:<pid>:<state>[queue] for each task in list order. A task the
// kernel didn't allocate ends the list with "?". The lock comes first, so a cut never hides it.
static void panic_tasks(void)
{
    struct panic_line line = {.len = 0};
    int full = 0;
    panic_line_str(&line, "tasks: fs_lock=");
    int depth;
    const struct task *owner = fs_lock_owner(&depth);
    if (!depth)
    {
        panic_line_str(&line, "free");
    }
    else
    {
        if (!owner)
        {
            panic_line_str(&line, "boot");
        }
        else if (panic_heap_object(owner, sizeof(*owner)))
        {
            panic_line_dec(&line, owner->id);
        }
        else
        {
            line_addr(&line, (uintptr_t)owner);
        }
        panic_line_str(&line, "/");
        panic_line_dec(&line, depth);
    }

    // One task per process: a longer list is broken, and the bound stops one that goes round.
    const struct task *task = task_head;
    for (int count = 0; task && count <= RORTHOX_MAX_PROCESSES; count++)
    {
        struct panic_line item = {.len = 0};
        if (count == RORTHOX_MAX_PROCESSES || !panic_heap_object(task, sizeof(*task)) || !task->process ||
            !panic_heap_object(task->process, sizeof(*task->process)))
        {
            panic_line_str(&item, " ?");
            panic_line_item(&line, &full, &item);
            break;
        }
        panic_line_str(&item, " ");
        panic_line_dec(&item, task->id);
        panic_line_str(&item, ":");
        panic_line_dec(&item, task->process->pid);
        panic_line_str(&item, ":");
        panic_line_str(&item, panic_task_state(task->state));
        panic_line_str(&item, panic_queue_name(task->waiting_on));
        panic_line_item(&line, &full, &item);
        task = task->next;
    }
    panic_line_end(&line);
}

static void panic_syscall(void)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "syscall: ");
    int number = current_syscall;
    if (number < 0)
    {
        panic_line_str(&line, "none");
    }
    else
    {
        panic_line_dec(&line, number);
        // Release builds have no name (and no handler) for the test-only rows.
        if ((uint32_t)number < SYSCALL_COUNT && syscall_names[number])
        {
            panic_line_str(&line, " ");
            panic_line_str(&line, syscall_names[number]);
            // The argument words, from the copy of this call only. A pointer is a number here:
            // nothing reads through it.
            if (current_syscall_args.nr == number)
            {
                panic_line_str(&line, "(");
                for (int i = 0; i < syscall_nargs[number] && i < SYSCALL_MAX_ARGS; i++)
                {
                    panic_line_str(&line, i ? ", " : "");
                    line_word(&line, current_syscall_args.arg[i]);
                }
                panic_line_str(&line, ")");
            }
        }
    }
    panic_line_end(&line);
}

// One " <prefix><irq>:<count>" item of the irqs: line (panic_line_item cuts the line).
static void panic_irq_item(struct panic_line *line, int *full, const char *prefix, uint32_t irq, uint32_t count)
{
    struct panic_line item = {.len = 0};
    panic_line_str(&item, " ");
    panic_line_str(&item, prefix);
    panic_line_dec(&item, irq);
    panic_line_str(&item, ":");
    panic_line_dec(&item, count);
    panic_line_item(line, full, &item);
}

// "irqs:" and the lines that have had interrupts, as <irq>:<count>, then the spurious IRQ7 and
// IRQ15 counts as spurious<irq>:<count>; "irqs: none" when every counter is 0.
static void panic_irqs(void)
{
    struct panic_line line = {.len = 0};
    int full = 0;
    panic_line_str(&line, "irqs:");
    for (uint32_t irq = 0; irq < RORTHOX_IRQ_LINES; irq++)
    {
        if (irq_count[irq])
        {
            panic_irq_item(&line, &full, "", irq, irq_count[irq]);
        }
    }
    if (spurious_irq7)
    {
        panic_irq_item(&line, &full, "spurious", 7, spurious_irq7);
    }
    if (spurious_irq15)
    {
        panic_irq_item(&line, &full, "spurious", 15, spurious_irq15);
    }
    if (line.len == sizeof("irqs:") - 1)
    {
        panic_line_str(&line, " none");
    }
    panic_line_end(&line);
}

// The last PANIC_LOG_LINES lines of the kernel log, indented, so they don't read as new log lines.
static void panic_log(void)
{
    struct panic_line line = {.len = 0};
    panic_line_str(&line, "log:");
    panic_line_end(&line);

    char chunk[KLOG_LINE_MAX];
    uint32_t cursor = 0;
    uint32_t lines = 0;
    uint32_t copied;
    while ((copied = klog_copy(&cursor, chunk, sizeof(chunk))) > 0)
    {
        for (uint32_t i = 0; i < copied; i++)
        {
            lines += chunk[i] == '\n';
        }
    }

    uint32_t skip = lines > PANIC_LOG_LINES ? lines - PANIC_LOG_LINES : 0;
    uint32_t seen = 0;
    cursor = 0;
    while ((copied = klog_copy(&cursor, chunk, sizeof(chunk))) > 0)
    {
        uint32_t start = 0;
        for (uint32_t i = 0; i < copied; i++)
        {
            if (chunk[i] != '\n')
            {
                continue;
            }
            seen++;
            if (seen > skip && seen <= skip + PANIC_LOG_LINES)
            {
                console_write("  ", 2);
                console_write(chunk + start, i + 1 - start);
            }
            start = i + 1;
        }
    }
}

void panic_report(uintptr_t panic_ebp)
{
    const struct interrupt_frame *frame = panic_frame;
    struct panic_line line = {.len = 0};

    if (frame)
    {
        // Release builds have no debugcon: the screen shows the vector, error code and CR2 too.
        print(panic_exception_line.text);
        print("\n");

        panic_line_str(&line, "cause: ");
        panic_line_str(&line, panic_exception_names[panic_vector & 31]);
        if (panic_vector == 14)
        {
            // Page-fault error code, Intel SDM Vol. 3A §4.7: P, W/R, U/S, RSVD, I/D.
            uint32_t error = arch_frame_error(frame);
            panic_line_str(&line, error & 1 ? " present" : " not-present");
            panic_line_str(&line, error & 2 ? " write" : " read");
            panic_line_str(&line, error & 4 ? " user" : " kernel");
            if (error & 8)
            {
                panic_line_str(&line, " reserved");
            }
            if (error & 16)
            {
                panic_line_str(&line, " fetch");
            }
        }
        else if (panic_vector >= 10 && panic_vector <= 13 && arch_frame_error(frame))
        {
            // #TS, #NP, #SS and #GP name a selector, Intel SDM Vol. 3A 6.13: EXT (bit 0), the IDT
            // (bit 1) or else the GDT or LDT (TI, bit 2), and the index (bits 15:3).
            uint32_t error = arch_frame_error(frame);
            const char *table = error & 4 ? " ldt[" : " gdt[";
            panic_line_str(&line, error & 2 ? " idt[" : table);
            panic_line_dec(&line, (error & 0xffff) >> 3);
            panic_line_str(&line, "]");
            if (error & 1)
            {
                panic_line_str(&line, " external");
            }
        }
        panic_line_end(&line);
    }
    arch_panic_registers(frame, panic_cr2, panic_ebp);

    panic_task();
    panic_tasks();
    panic_syscall();
    panic_irqs();
    arch_backtrace(frame, panic_ebp, (uintptr_t)__builtin_return_address(0));
    panic_log();
}
