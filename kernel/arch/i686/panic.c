#include <stddef.h>
#include <stdint.h>
#include "include/kernel/panic.h"
#include "include/kernel/console.h"
#include "include/kernel/klog.h"
#include "include/kernel/tty.h"
#include "config.h"
#include "idt/idt.h"
#include "isr80h/isr80h.h"
#include "isr80h/syscall.h"
#include "task/process.h"
#include "task/task.h"
#include "fs/file.h"
#include "disk/disk.h"

/*
 * The panic report after PANIC's first line: what the CPU was doing, where it was called from
 * and what the kernel logged last. It goes to the consoles (debugcon in debug and test builds,
 * the serial port in every build); the screen keeps its layout and gets only the exception line.
 * Everything here reads memory it has checked first, so a broken stack or task list shortens
 * the report instead of faulting in it.
 */

#define PANIC_FRAMES_MAX 16
#define PANIC_LOG_LINES 10

// Linker script: the image ends at __bss_start, the boot stack's lowest byte is above __bss_end.
extern char __bss_start[];
extern char __bss_end[];
// The task list (task.c), read for the tasks: line.
extern struct task *task_head;

// One report line, built before it goes to the consoles in one write. text[len] is always 0.
struct panic_line
{
    char text[128];
    size_t len;
};

// Set by panic_set_exception; NULL for a PANIC without an exception.
static const struct interrupt_frame *panic_frame;
static int panic_vector;
static uint32_t panic_cr2;
static struct panic_line panic_exception_line;

// Intel SDM Vol. 3A, Table 6-1; 28, 29 and 30 are AMD's (APM Vol. 2), "-" is reserved.
static const char panic_exception_names[32][4] = {
    "#DE", "#DB", "NMI", "#BP", "#OF", "#BR", "#UD", "#NM", "#DF", "CSO", "#TS", "#NP", "#SS", "#GP", "#PF", "-",
    "#MF", "#AC", "#MC", "#XM", "#VE", "#CP", "-", "-", "-", "-", "-", "-", "#HV", "#VC", "#SX", "-",
};

static void line_str(struct panic_line *line, const char *str)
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
        line_str(line, c);
    }
}

static void line_dec(struct panic_line *line, uint32_t value)
{
    char digits[11];
    int i = sizeof(digits) - 1;
    digits[i] = 0;
    do
    {
        digits[--i] = '0' + value % 10;
        value /= 10;
    } while (value);
    line_str(line, &digits[i]);
}

// "0x........"
static void line_word(struct panic_line *line, uint32_t value)
{
    char hex[11] = "0x";
    for (int i = 0; i < 8; i++)
    {
        hex[2 + i] = "0123456789abcdef"[(value >> (28 - 4 * i)) & 0xf];
    }
    hex[10] = 0;
    line_str(line, hex);
}

// " name=0x........" (no space at the start of a line or after one).
static void line_hex(struct panic_line *line, const char *name, uint32_t value)
{
    if (line->len && line->text[line->len - 1] != ' ')
    {
        line_str(line, " ");
    }
    if (name)
    {
        line_str(line, name);
        line_str(line, "=");
    }
    line_word(line, value);
}

// Writes the line and a newline to the consoles and empties it.
static void line_end(struct panic_line *line)
{
    line->text[line->len] = '\n';
    console_write(line->text, line->len + 1);
    line->len = 0;
    line->text[0] = 0;
}

static uint32_t read_cr0(void)
{
    uint32_t value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static uint32_t read_cr2(void)
{
    uint32_t value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

static uint32_t read_cr3(void)
{
    uint32_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

// Every CPU this kernel runs on has CR4: fpu_init sets CR4.OSFXSR.
static uint32_t read_cr4(void)
{
    uint32_t value;
    asm volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

// The upper half of a segment register read into a 32-bit register is zero only on P6 and
// later (Intel SDM Vol. 2B, MOV), so keep the selector bits.
static uint32_t read_cs(void)
{
    uint32_t value;
    asm volatile("mov %%cs, %0" : "=r"(value));
    return value & 0xffff;
}

static uint32_t read_ss(void)
{
    uint32_t value;
    asm volatile("mov %%ss, %0" : "=r"(value));
    return value & 0xffff;
}

void panic_set_exception(int vector, const struct interrupt_frame *frame, uint32_t cr2)
{
    panic_frame = frame;
    panic_vector = vector;
    panic_cr2 = cr2;
    struct panic_line *line = &panic_exception_line;
    line->len = 0;
    line_str(line, "exception:");
    line_hex(line, "vector", vector);
    line_hex(line, "error", frame->error_code);
    if (vector == 14)
    {
        line_hex(line, "cr2", cr2);
    }
    // Written now, before the panic line; the screen gets the same text later.
    console_write(line->text, line->len);
    console_write("\n", 1);
}

void panic_nested_exception(int vector, const struct interrupt_frame *frame)
{
    struct panic_line line = {.len = 0};
    line_str(&line, "exception during the panic report:");
    line_hex(&line, "vector", vector);
    line_hex(&line, "error", frame->error_code);
    line_hex(&line, "eip", frame->ip);
    line_end(&line);
}

// 1 for the boot stack, 2 for the task kernel stacks (the TSS stack region), 0 when [addr, addr + len) is in neither.
// Both are identity mapped and present in every page directory, so a checked read can't fault.
static int panic_stack(uint32_t addr, uint32_t len)
{
    if (addr >= (uintptr_t)__bss_end && addr <= RORTHOX_KERNEL_BOOT_STACK_TOP - len)
    {
        return 1;
    }
    if (addr >= RORTHOX_KERNEL_TSS_STACK_TOP - RORTHOX_KERNEL_TSS_STACK_SIZE &&
        addr <= RORTHOX_KERNEL_TSS_STACK_TOP - len)
    {
        return 2;
    }
    return 0;
}

static uint32_t read_code32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// A fault at a function's first instruction comes before its push ebp, so the EBP chain skips
// the caller. The word at the interrupted ESP is then the return address, and the call just
// before it went to the faulting address: a call rel32 (E8 cd) or a call through a register
// (FF /2, mod 11: FF D0+r), whose value is still in the frame (Intel SDM Vol. 2A, CALL).
// Anything else (a fault further into a function) doesn't match, so the word isn't printed.
static int panic_called(uint32_t ret, const struct interrupt_frame *frame)
{
    if (ret < RORTHOX_KERNEL_LOAD_ADDRESS + 6 || ret > (uintptr_t)__bss_start)
    {
        return 0;
    }
    const uint8_t *after = (const uint8_t *)(uintptr_t)ret;
    if (after[-5] == 0xe8 && ret + read_code32(after - 4) == frame->ip)
    {
        return 1;
    }
    if (after[-2] == 0xff && (after[-1] & 0xf8) == 0xd0)
    {
        // ModRM r/m order: eax, ecx, edx, ebx, esp, ebp, esi, edi. A call through esp is
        // never right, so its slot holds 0.
        const uint32_t regs[8] = {frame->eax, frame->ecx, frame->edx, frame->ebx, 0, frame->ebp, frame->esi, frame->edi};
        return regs[after[-1] & 7] == frame->ip;
    }
    return 0;
}

static void panic_frame_line(int index, uint32_t address)
{
    struct panic_line line = {.len = 0};
    line_str(&line, "#");
    line_dec(&line, index);
    line_hex(&line, 0, address);
    line_end(&line);
}

// The first count addresses, then the EBP chain: [ebp] is the caller's EBP, [ebp + 4] the
// return address. Each EBP must be 4-aligned, inside the stack the chain started on, and above
// the one before it, so the walk ends on a broken or user chain and after 16 frames.
static void panic_backtrace(const uint32_t *first, int count, uint32_t ebp)
{
    struct panic_line line = {.len = 0};
    line_str(&line, "backtrace:");
    line_end(&line);
    int index = 0;
    for (; index < count; index++)
    {
        panic_frame_line(index, first[index]);
    }
    int stack = panic_stack(ebp, 8);
    while (index < PANIC_FRAMES_MAX && stack && !(ebp & 3))
    {
        const uint32_t *words = (const uint32_t *)(uintptr_t)ebp;
        panic_frame_line(index++, words[1]);
        uint32_t next = words[0];
        if (next <= ebp || panic_stack(next, 8) != stack)
        {
            break;
        }
        ebp = next;
    }
}

static int panic_heap_object(const void *ptr, size_t size)
{
    uintptr_t address = (uintptr_t)ptr;
    return address >= RORTHOX_HEAP_ADDRESS && address <= RORTHOX_HEAP_ADDRESS + RORTHOX_HEAP_SIZE_BYTES - size;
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
    line_str(&line, "task:");
    struct task *task = task_current();
    if (!task)
    {
        line_str(&line, " none");
    }
    else if (!panic_heap_object(task, sizeof(*task)) ||
             !task->process || !panic_heap_object(task->process, sizeof(*task->process)))
    {
        // Not a task the kernel allocated, or one without a process: don't follow it.
        line_hex(&line, 0, (uintptr_t)task);
    }
    else
    {
        line_str(&line, " pid=");
        line_dec(&line, task->process->pid);
        line_str(&line, " parent=");
        line_dec(&line, task->process->parent_pid);
        // Consoles are 1 to 4 for people (Alt+F1 to Alt+F4)
        line_str(&line, " console=");
        line_dec(&line, task->process->console + 1);
        line_str(&line, " ");
        line_str(&line, panic_task_state(task->state));
        line_str(&line, " ");
        line_printable(&line, task->process->filename, sizeof(task->process->filename));
    }
    line_end(&line);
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
        line_str(line, " ...");
        *full = 1;
        return;
    }
    line_str(line, item->text);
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
    line_str(&line, "tasks: fs_lock=");
    int depth;
    const struct task *owner = fs_lock_owner(&depth);
    if (!depth)
    {
        line_str(&line, "free");
    }
    else
    {
        if (!owner)
        {
            line_str(&line, "boot");
        }
        else if (panic_heap_object(owner, sizeof(*owner)))
        {
            line_dec(&line, owner->id);
        }
        else
        {
            line_word(&line, (uintptr_t)owner);
        }
        line_str(&line, "/");
        line_dec(&line, depth);
    }

    // One task per process: a longer list is broken, and the bound stops one that goes round.
    const struct task *task = task_head;
    for (int count = 0; task && count <= RORTHOX_MAX_PROCESSES; count++)
    {
        struct panic_line item = {.len = 0};
        if (count == RORTHOX_MAX_PROCESSES || !panic_heap_object(task, sizeof(*task)) || !task->process ||
            !panic_heap_object(task->process, sizeof(*task->process)))
        {
            line_str(&item, " ?");
            panic_line_item(&line, &full, &item);
            break;
        }
        line_str(&item, " ");
        line_dec(&item, task->id);
        line_str(&item, ":");
        line_dec(&item, task->process->pid);
        line_str(&item, ":");
        line_str(&item, panic_task_state(task->state));
        line_str(&item, panic_queue_name(task->waiting_on));
        panic_line_item(&line, &full, &item);
        task = task->next;
    }
    line_end(&line);
}

static void panic_syscall(void)
{
    struct panic_line line = {.len = 0};
    line_str(&line, "syscall: ");
    int number = current_syscall;
    if (number < 0)
    {
        line_str(&line, "none");
    }
    else
    {
        line_dec(&line, number);
        // Release builds have no name (and no handler) for the test-only rows.
        if ((uint32_t)number < SYSCALL_COUNT && syscall_names[number])
        {
            line_str(&line, " ");
            line_str(&line, syscall_names[number]);
            // The argument words, from the copy of this call only. A pointer is a number here:
            // nothing reads through it.
            if (current_syscall_args.nr == number)
            {
                line_str(&line, "(");
                for (int i = 0; i < syscall_nargs[number] && i < SYSCALL_MAX_ARGS; i++)
                {
                    line_str(&line, i ? ", " : "");
                    line_word(&line, current_syscall_args.arg[i]);
                }
                line_str(&line, ")");
            }
        }
    }
    line_end(&line);
}

// One " <prefix><irq>:<count>" item of the irqs: line (panic_line_item cuts the line).
static void panic_irq_item(struct panic_line *line, int *full, const char *prefix, uint32_t irq, uint32_t count)
{
    struct panic_line item = {.len = 0};
    line_str(&item, " ");
    line_str(&item, prefix);
    line_dec(&item, irq);
    line_str(&item, ":");
    line_dec(&item, count);
    panic_line_item(line, full, &item);
}

// "irqs:" and the lines that have had interrupts, as <irq>:<count>, then the spurious IRQ7 and
// IRQ15 counts as spurious<irq>:<count>; "irqs: none" when every counter is 0.
static void panic_irqs(void)
{
    struct panic_line line = {.len = 0};
    int full = 0;
    line_str(&line, "irqs:");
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
        line_str(&line, " none");
    }
    line_end(&line);
}

// The last PANIC_LOG_LINES lines of the kernel log, indented, so they don't read as new log lines.
static void panic_log(void)
{
    struct panic_line line = {.len = 0};
    line_str(&line, "log:");
    line_end(&line);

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
    uint32_t first[2];
    int count = 0;
    uint32_t ebp = panic_ebp;

    if (frame)
    {
        // Release builds have no debugcon: the screen shows the vector, error code and CR2 too.
        print(panic_exception_line.text);
        print("\n");

        line_str(&line, "cause: ");
        line_str(&line, panic_exception_names[panic_vector & 31]);
        if (panic_vector == 14)
        {
            // Page-fault error code, Intel SDM Vol. 3A §4.7: P, W/R, U/S, RSVD, I/D.
            uint32_t error = frame->error_code;
            line_str(&line, error & 1 ? " present" : " not-present");
            line_str(&line, error & 2 ? " write" : " read");
            line_str(&line, error & 4 ? " user" : " kernel");
            if (error & 8)
            {
                line_str(&line, " reserved");
            }
            if (error & 16)
            {
                line_str(&line, " fetch");
            }
        }
        line_end(&line);

        // A fault in ring 0 pushes no ESP or SS (Intel SDM Vol. 3A §6.12.1): the interrupted
        // stack starts right above the frame's flags, on the current SS. For a #DF the saved
        // CS:EIP is undefined (SDM Vol. 3A §6.15, Interrupt 8), so the ring, the registers and
        // the backtrace below may be wrong; every read is still checked first.
        int from_user = (frame->cs & 3) == 3;
        uint32_t esp = from_user ? frame->esp : (uintptr_t)&frame->esp;
        uint32_t ss = from_user ? frame->ss & 0xffff : read_ss();
        line_hex(&line, "eax", frame->eax);
        line_hex(&line, "ebx", frame->ebx);
        line_hex(&line, "ecx", frame->ecx);
        line_hex(&line, "edx", frame->edx);
        line_hex(&line, "esi", frame->esi);
        line_hex(&line, "edi", frame->edi);
        line_end(&line);
        line_hex(&line, "ebp", frame->ebp);
        line_hex(&line, "esp", esp);
        line_hex(&line, "eip", frame->ip);
        line_hex(&line, "eflags", frame->flags);
        line_hex(&line, "cs", frame->cs & 0xffff);
        line_hex(&line, "ss", ss);
        line_end(&line);

        first[count++] = frame->ip;
        ebp = 0;
        if (!from_user)
        {
            if (panic_stack(esp, 4) && panic_called(*(const uint32_t *)(uintptr_t)esp, frame))
            {
                first[count++] = *(const uint32_t *)(uintptr_t)esp;
            }
            ebp = frame->ebp;
        }
    }
    else
    {
        // PANIC saves no registers: show where it was called from, with the caller's ESP and
        // EBP as they are after the call returns.
        if (panic_stack(ebp, 8))
        {
            const uint32_t *words = (const uint32_t *)(uintptr_t)ebp;
            line_hex(&line, "eip", words[1]);
            line_hex(&line, "esp", ebp + 8);
            line_hex(&line, "ebp", words[0]);
        }
        line_hex(&line, "cs", read_cs());
        line_hex(&line, "ss", read_ss());
        line_str(&line, " (PANIC's caller; other registers not saved)");
        line_end(&line);
        // #0 is in PANIC, like an exception's #0 is the faulting instruction; from #1 on every
        // frame is a return address.
        first[count++] = (uintptr_t)__builtin_return_address(0);
    }

    line_hex(&line, "cr0", read_cr0());
    line_hex(&line, "cr2", frame ? panic_cr2 : read_cr2());
    line_hex(&line, "cr3", read_cr3());
    line_hex(&line, "cr4", read_cr4());
    line_end(&line);

    panic_task();
    panic_tasks();
    panic_syscall();
    panic_irqs();
    panic_backtrace(first, count, ebp);
    panic_log();
}
