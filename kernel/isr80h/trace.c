// The syscall tracer (CONFIG_SYSCALL_TRACE). syscall_dispatch calls it for a traced process, which
// gets kernel log lines (info, subsystem "trace") like
//     pid 3 > file_open("0:/HELLO.TXT", 1)
//     pid 3 < file_open = -10 ENOENT
//     pid 3 > file_read(4, 0x00401234, 64)
//     pid 3 < file_read = 5 arg2="hello"
// The arguments are decoded from the syscall table's type facts (rorthox-syscall-types.h): a
// string shows its first TRACE_STRING_BYTES bytes, a buffer or an object its first
// TRACE_DATA_BYTES, quoted and escaped, with "..." when there is more. An out buffer or object
// shows after the call, only when the call wrote it and only the bytes it wrote. A pointer the
// process can't read shows as "0x... <bad>". Pointers inside objects are never followed.
//
// User memory is read only through task_copy_from_user and task_copy_string_from_user, which check
// every byte before copying and never fault, into kernel buffers: tracing changes no result and no
// byte a call moves. Handlers run with IF=0 on one CPU, so nothing changes between the line before
// a call and the call. The lines land in the kernel log, which every program can read (syscall
// 28): that is why only programs the booter or the program's own parent chose are traced.
//
// Each traced process gets at most TRACE_LINE_BUDGET lines, then one line that says so, and is
// not traced any more. A traced program that reads the log (dmesg.elf) gets back its own lines
// and would otherwise never reach the end; a program that polls would flush the whole ring.
#define SYSCALL_TYPES_TABLE
#include "rorthox-syscall-types.h"
#include "syscall.h"
#include "trace.h"
#include "boot/args.h"
#include "task/task.h"
#include "task/process.h"
#include "string/string.h"
#include "status.h"
#include "include/kernel/klog.h"
#include "include/kernel/errname.h"
#include "rorthox/time.h"
#include "rorthox/irq.h"

#define TRACE_STRING_BYTES 48
#define TRACE_DATA_BYTES 32
// Enter and exit lines of one process.
#define TRACE_LINE_BUDGET 512

_Static_assert(SYSCALL_TYPE_MAX_ARGS == SYSCALL_MAX_ARGS, "trace: the type table and the dispatcher differ in arguments");
_Static_assert(BOOT_ARGS_STRACE_SIZE == PROCESS_TRACE_PROGRAM_SIZE, "trace: strace= and syscall 29 take the same names");
// The tracer reads argument i (and a buffer's length argument) from word i, which holds only while
// every argument is one word. Before the first 64-bit argument lands in syscalls.tbl, teach it the
// word offsets (SYSCALL_ARG_WORD_<call>_<i>) and 64-bit values.
_Static_assert(SYSCALL_WIDE_ARGS == 0, "trace: teach the tracer word offsets first");

// One log line, built by appends that know its length. What doesn't fit is dropped; the text is
// then longer than klog keeps, so klog cuts the line with "..." where it ends.
struct trace_line
{
    char text[KLOG_LINE_MAX];
    uint32_t length;
};

static void trace_put(struct trace_line *line, const char *text)
{
    while (*text && line->length < sizeof(line->text) - 1)
    {
        line->text[line->length++] = *text++;
    }
    line->text[line->length] = 0;
}

static void trace_put_int(struct trace_line *line, int value)
{
    char text[12];
    snprintf(text, sizeof(text), "%d", value);
    trace_put(line, text);
}

static void trace_put_uint(struct trace_line *line, uint32_t value)
{
    char text[11];
    snprintf(text, sizeof(text), "%u", (unsigned int)value);
    trace_put(line, text);
}

static void trace_put_hex(struct trace_line *line, uint32_t value)
{
    static const char digits[] = "0123456789abcdef";
    char text[11] = "0x";
    for (int i = 0; i < 8; i++)
    {
        text[2 + i] = digits[(value >> (28 - 4 * i)) & 0xF];
    }
    text[10] = 0;
    trace_put(line, text);
}

static void trace_put_bad(struct trace_line *line, uint32_t address)
{
    trace_put_hex(line, address);
    trace_put(line, " <bad>");
}

// count bytes between quotes. The quote and the backslash are escaped like every byte outside
// 0x20..0x7E, so the bytes can't end the quote early and fake the rest of the line.
static void trace_put_bytes(struct trace_line *line, const char *bytes, uint32_t count, char quote)
{
    static const char digits[] = "0123456789abcdef";
    char text[5] = { quote, 0 };
    trace_put(line, text);
    for (uint32_t i = 0; i < count; i++)
    {
        unsigned char c = (unsigned char)bytes[i];
        text[0] = '\\';
        text[2] = 0;
        if (c == '\n')
        {
            text[1] = 'n';
        }
        else if (c == '\t')
        {
            text[1] = 't';
        }
        else if (c == '\r')
        {
            text[1] = 'r';
        }
        else if (c == (unsigned char)quote || c == '\\')
        {
            text[1] = c;
        }
        else if (c < 0x20 || c > 0x7E)
        {
            text[1] = 'x';
            text[2] = digits[c >> 4];
            text[3] = digits[c & 0xF];
            text[4] = 0;
        }
        else
        {
            text[0] = c;
            text[1] = 0;
        }
        trace_put(line, text);
    }
    text[0] = quote;
    text[1] = 0;
    trace_put(line, text);
}

// The string at address in task's memory, cut at TRACE_STRING_BYTES. The buffer lives here, not
// in the callers' frames.
static __attribute__((noinline)) void trace_put_string(struct trace_line *line, struct task *task, uint32_t address)
{
    // One byte more than shown tells a string that goes on from one that ends there.
    char text[TRACE_STRING_BYTES + 2];
    if (task_copy_string_from_user(task, user_ptr_from_word(address), text, sizeof(text)) < 0)
    {
        trace_put_bad(line, address);
        return;
    }
    uint32_t length = strnlen(text, sizeof(text));
    trace_put_bytes(line, text, length > TRACE_STRING_BYTES ? TRACE_STRING_BYTES : length, '"');
    if (length > TRACE_STRING_BYTES)
    {
        trace_put(line, "...");
    }
}

// The first TRACE_DATA_BYTES of the size bytes at address. Only the bytes shown are read, so a
// short buffer at the end of the process's memory isn't reported as bad.
static __attribute__((noinline)) void trace_put_data(struct trace_line *line, struct task *task, uint32_t address, uint32_t size)
{
    if (size == 0)
    {
        trace_put(line, "\"\"");
        return;
    }
    char data[TRACE_DATA_BYTES];
    uint32_t count = size < sizeof(data) ? size : sizeof(data);
    if (task_copy_from_user(task, data, user_ptr_from_word(address), count) < 0)
    {
        trace_put_bad(line, address);
        return;
    }
    trace_put_bytes(line, data, count, '"');
    if (size > count)
    {
        trace_put(line, "...");
    }
}

// The size of the object an _In_, _Out_ or _Inout_ argument points to (the table gives the kind
// only); 0 shows just the address.
static uint32_t trace_object_size(uint32_t nr)
{
    switch (nr)
    {
    case SYSCALL_INVOKE_SYSTEM_COMMAND:
        return sizeof(struct command_argument);
    case SYSCALL_GET_PROGRAM_ARGUMENTS:
        return sizeof(struct process_arguments);
    case SYSCALL_FILE_STAT:
        return sizeof(struct rorthox_file_stat);
    case SYSCALL_READDIR:
        return sizeof(struct rorthox_dirent);
    case SYSCALL_KLOG_READ:
        return sizeof(uint32_t);
    case SYSCALL_GET_TIME:
        return sizeof(struct rorthox_time);
    default:
        return 0;
    }
}

// The object of syscall nr at address: the klog_read cursor as a number, others as bytes.
static void trace_put_object(struct trace_line *line, struct task *task, uint32_t nr, uint32_t address)
{
    if (nr == SYSCALL_KLOG_READ)
    {
        uint32_t cursor;
        if (task_copy_from_user(task, &cursor, user_ptr_from_word(address), sizeof(cursor)) < 0)
        {
            trace_put_bad(line, address);
            return;
        }
        trace_put(line, "[");
        trace_put_uint(line, cursor);
        trace_put(line, "]");
        return;
    }
    trace_put_data(line, task, address, trace_object_size(nr));
}

// Did the call write its out arguments? Only when it succeeded; readdir writes no entry at the
// end of the directory (0).
static int trace_call_wrote(uint32_t nr, intptr_t result)
{
    if (nr == SYSCALL_READDIR)
    {
        return result > 0;
    }
    return result >= 0;
}

// The type row of nr, or NULL for a number past the table or a slot without a handler.
static const struct syscall_type *trace_type(uint32_t nr)
{
    if (nr >= SYSCALL_COUNT || !syscall_names[nr] || syscall_types[nr].result == SYSCALL_KIND_NONE)
    {
        return 0;
    }
    return &syscall_types[nr];
}

static void trace_put_head(struct trace_line *line, struct task *task, const char *direction, uint32_t nr)
{
    trace_put(line, "pid ");
    trace_put_int(line, task->process->pid);
    trace_put(line, direction);
    if (trace_type(nr))
    {
        trace_put(line, syscall_names[nr]);
    }
    else
    {
        trace_put(line, "syscall_");
        trace_put_uint(line, nr);
    }
}

// The value of buffer argument i's length argument (0 if the row names none).
static uint32_t trace_length(const struct syscall_type *type, const struct syscall_args *args, int i)
{
    int length = type->arg[i].length;
    return length >= 0 && length < type->nargs ? args->arg[length] : 0;
}

// Argument i as the call gets it.
static void trace_put_arg(struct trace_line *line, struct task *task, const struct syscall_type *type,
                          const struct syscall_args *args, int i)
{
    uint32_t word = args->arg[i];
    switch (type->arg[i].kind)
    {
    case SYSCALL_KIND_INT:
        trace_put_int(line, (int)word);
        break;
    case SYSCALL_KIND_UINT:
    case SYSCALL_KIND_SIZE:
        trace_put_uint(line, word);
        break;
    case SYSCALL_KIND_CHAR:
    {
        char c = (char)word;
        trace_put_bytes(line, &c, 1, '\'');
        break;
    }
    case SYSCALL_KIND_STRING:
        trace_put_string(line, task, word);
        break;
    case SYSCALL_KIND_BUF_IN:
        trace_put_data(line, task, word, trace_length(type, args, i));
        break;
    case SYSCALL_KIND_OBJ_IN:
    case SYSCALL_KIND_OBJ_INOUT:
        if (trace_object_size(args->nr))
        {
            trace_put_object(line, task, args->nr, word);
            break;
        }
        trace_put_hex(line, word);
        break;
    default:
        // Out buffers and objects (shown after the call), addresses.
        trace_put_hex(line, word);
        break;
    }
}

// Out argument i after a call that wrote it: only the bytes the call wrote.
static void trace_put_out(struct trace_line *line, struct task *task, const struct syscall_type *type,
                          const struct syscall_args *args, int i, intptr_t result)
{
    uint32_t size;
    switch (type->arg[i].kind)
    {
    case SYSCALL_KIND_BUF_OUT:
        if (args->nr == SYSCALL_IRQ_COUNTS)
        {
            // The result is the number of counters there are; the call wrote the whole
            // counters that fit the length, at most RORTHOX_IRQ_LINES.
            size = trace_length(type, args, i) / sizeof(uint32_t);
            size = (size < RORTHOX_IRQ_LINES ? size : RORTHOX_IRQ_LINES) * sizeof(uint32_t);
            break;
        }
        if (args->nr == SYSCALL_PROCESS_LIST)
        {
            // The result is the number of processes; the call wrote the whole entries that fit
            // the length, at most that many.
            size = trace_length(type, args, i) / sizeof(struct rorthox_process_info);
            size = (size < (uint32_t)result ? size : (uint32_t)result) * sizeof(struct rorthox_process_info);
            break;
        }
        // The result counts the bytes; a NUL after them is written too (getcwd counts its NUL).
        size = (uint32_t)result;
        if ((type->arg[i].flags & SYSCALL_ARG_NUL) && size < UINT32_MAX && args->nr != SYSCALL_GETCWD)
        {
            size++;
        }
        if (size > trace_length(type, args, i))
        {
            size = trace_length(type, args, i);
        }
        break;
    case SYSCALL_KIND_OBJ_OUT:
    case SYSCALL_KIND_OBJ_INOUT:
        size = trace_object_size(args->nr);
        if (!size)
        {
            return;
        }
        break;
    default:
        return;
    }
    trace_put(line, " arg");
    trace_put_int(line, i + 1);
    trace_put(line, "=");
    if (type->arg[i].kind == SYSCALL_KIND_BUF_OUT)
    {
        trace_put_data(line, task, args->arg[i], size);
        return;
    }
    trace_put_object(line, task, args->nr, args->arg[i]);
}

static void trace_put_result(struct trace_line *line, uint8_t kind, intptr_t result)
{
    if (kind == SYSCALL_KIND_PTR)
    {
        trace_put_hex(line, (uint32_t)result);
        return;
    }
    if (kind == SYSCALL_KIND_UINT)
    {
        trace_put_uint(line, (uint32_t)result);
        return;
    }
    trace_put_int(line, (int)result);
    // Length 3 compares the terminator too, so only the exact unknown-code name "E?" matches.
    // NOLINTNEXTLINE(bugprone-not-null-terminated-result)
    if (result < 0 && strncmp(errname((int)result), "E?", 3) != 0)
    {
        trace_put(line, " ");
        trace_put(line, errname((int)result));
    }
}

// Logs line for task's process and counts it; the line that uses up the budget is followed by one
// that says so, and the process isn't traced any more.
static void trace_log(struct task *task, struct trace_line *line)
{
    struct process *process = task->process;
    klog_info("trace", "%s", line->text);
    if (++process->trace_lines < TRACE_LINE_BUDGET)
    {
        return;
    }
    process->traced = false;
    line->length = 0;
    trace_put(line, "pid ");
    trace_put_int(line, process->pid);
    trace_put(line, ": trace limit of ");
    trace_put_uint(line, TRACE_LINE_BUDGET);
    trace_put(line, " lines reached, not traced any more");
    klog_info("trace", "%s", line->text);
}

// Has task's process used up its lines? Then the call isn't logged.
static int trace_spent(struct task *task)
{
    return task->process->trace_lines >= TRACE_LINE_BUDGET;
}

void trace_enter(const struct syscall_args *args)
{
    struct task *task = task_current();
    if (trace_spent(task))
    {
        return;
    }
    const struct syscall_type *type = trace_type(args->nr);
    struct trace_line line = { .length = 0 };
    trace_put_head(&line, task, " > ", args->nr);
    trace_put(&line, "(");
    // An unknown number shows every word the program passed.
    int nargs = type ? type->nargs : SYSCALL_MAX_ARGS;
    for (int i = 0; i < nargs && i < SYSCALL_MAX_ARGS; i++)
    {
        if (i)
        {
            trace_put(&line, ", ");
        }
        if (type)
        {
            trace_put_arg(&line, task, type, args, i);
        }
        else
        {
            trace_put_hex(&line, args->arg[i]);
        }
    }
    trace_put(&line, ")");
    trace_log(task, &line);
}

void trace_exit(const struct syscall_args *args, intptr_t result)
{
    struct task *task = task_current();
    if (trace_spent(task))
    {
        return;
    }
    const struct syscall_type *type = trace_type(args->nr);
    struct trace_line line = { .length = 0 };
    trace_put_head(&line, task, " < ", args->nr);
    trace_put(&line, " = ");
    trace_put_result(&line, type ? type->result : SYSCALL_KIND_INT, result);
    if (type && trace_call_wrote(args->nr, result))
    {
        for (int i = 0; i < type->nargs && i < SYSCALL_MAX_ARGS; i++)
        {
            trace_put_out(&line, task, type, args, i, result);
        }
    }
    trace_log(task, &line);
}

// Is the file name of filename (after its last '/') program, in any case? "" names nothing.
static int trace_names(const char *filename, const char *program)
{
    if (!program[0])
    {
        return 0;
    }
    const char *name = filename;
    for (const char *p = filename; *p; p++)
    {
        if (*p == '/')
        {
            name = p + 1;
        }
    }
    return istrncmp(name, program, PROCESS_TRACE_PROGRAM_SIZE) == 0;
}

void trace_process_start(struct process *process, const struct process *parent)
{
    if (parent)
    {
        strncpy(process->trace_program, parent->trace_program, sizeof(process->trace_program));
    }
    process->traced = trace_names(process->filename, boot_args_strace) ||
                      trace_names(process->filename, process->trace_program);
}

// Argument 1: a program name of at most 31 characters, "" to stop. Only programs this process
// starts from now on (and the ones they start) are traced, never one already running.
SYSCALL_DEFINE1(trace, struct user_ptr, program_address)
{
    struct task *task = task_current();
    char program[PROCESS_TRACE_PROGRAM_SIZE];
    _Static_assert(sizeof(program) == SYSCALL_STRMAX_trace_program, "trace: buffer differs from syscalls.tbl");
    // A name that doesn't fit with its NUL is refused, not cut.
    int res = task_copy_path_from_user(task, program_address, program, sizeof(program));
    if (res < 0)
    {
        return res;
    }

    strncpy(task->process->trace_program, program, sizeof(task->process->trace_program));
    return 0;
}
