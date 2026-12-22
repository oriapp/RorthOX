/*
 * Stand-ins for the host checks of loading a process. See process-host.h.
 */
#include "host.h"
#include "kalloc.h"
#include "process-host.h"
#include "config.h"
#include "kernel.h"
#include "status.h"
#include "memory/memory.h"
#include "fs/file.h"
#include "memory/paging/paging.h"
#include "task/task.h"
#include "task/process.h"
#include "task/tss.h"

#define FD 3
#define MAX_FILE (3 * 1024 * 1024)
// A process can map one allocation per slot (process-limit.sh fills all of them).
#define MAX_MAPPINGS 2048
#define MAX_BASES 4
#define MAX_DIRECTORIES 64

int host_fail_open_at;
int host_fail_stat_at;
int host_fail_read_at;
int host_fail_map_at;
int host_fail_unmap_at;
int host_open_calls;
int host_stat_calls;
int host_read_calls;
int host_map_calls;
int host_unmap_calls;
int host_failed;
int host_unmap_failed;
int host_open_files;
int host_paging_problems;
char host_paging_problem[160];
int host_switch_count;
struct paging_4gb_chunk *host_switches[64];
int host_task_return_armed;
jmp_buf host_task_return_jump;
struct registers *host_task_return_regs;
int host_prints;
struct host_map_record host_map_log[HOST_MAX_MAP_LOG];
int host_map_log_count;

static unsigned char content[MAX_FILE];
static int content_size;
static uint32_t advertised_size;
static uint32_t file_position;
int host_short_read_at;
int host_short_read_tail;
int host_open_error = -EIO;
int host_read_error;
uint32_t host_read_bytes;

void host_file_size(uint32_t size) { advertised_size = size; }

// One mapping made with host_map() or paging_map_range(): the live allocations it covered at the time.
struct mapping
{
    struct paging_4gb_chunk *directory;
    void *virt;
    void *phys;
    unsigned long size;
    int flags;
    void *bases[MAX_BASES];
    int base_count;
};
static struct mapping mappings[MAX_MAPPINGS];
static int mapping_count;
// Directories made by paging_new_directory() and not freed yet.
static struct paging_4gb_chunk *directories[MAX_DIRECTORIES];
static int directory_count;

void host_file_serve(const void *data, int size)
{
    if (size > MAX_FILE)
    {
        printf("host_file_serve: file too big\n");
        exit(2);
    }
    memcpy(content, (void *)data, size);
    content_size = size;
    advertised_size = size;
}

void host_reset(void)
{
    host_fail_open_at = host_fail_stat_at = host_fail_read_at = host_fail_map_at = host_fail_unmap_at = 0;
    host_open_calls = host_stat_calls = host_read_calls = host_map_calls = host_unmap_calls = 0;
    host_failed = host_unmap_failed = 0;
    host_short_read_at = 0;
    host_short_read_tail = 0;
    host_open_error = -EIO;
    host_read_error = -EIO;
    host_read_bytes = 0;
    host_map_log_count = 0;
    host_switch_count = 0;
    host_task_return_armed = 0;
    host_task_return_regs = 0;
    // Whole pages like the kernel heap: process_map_pages refuses a buffer whose offset in its page
    // differs from the user address's.
    kalloc_set_alignment(PAGING_PAGE_SIZE);
}

static void problem(const char *text)
{
    if (!host_paging_problems++)
    {
        host_snprintf(host_paging_problem, sizeof(host_paging_problem), "%s", text);
    }
}

// The file layer: one file, served from content[].
int fopen_status(const char *filename, const char *mode_str)
{
    if (++host_open_calls == host_fail_open_at)
    {
        host_failed = 1;
        return host_open_error;
    }
    host_open_files++;
    file_position = 0;
    return FD;
}

int file_open_policy(const char *filename, FILE_MODE mode, FILE_OPEN_POLICY policy)
{
    return mode == FILE_MODE_READ ? fopen_status(filename, "r") : -ERDONLY;
}

int fopen(const char *filename, const char *mode_str)
{
    int res = fopen_status(filename, mode_str);
    return res > 0 ? res : 0;
}

int fstat(int fd, struct file_stat *stat)
{
    if (fd != FD || host_open_files <= 0)
    {
        return -EIO;
    }
    if (++host_stat_calls == host_fail_stat_at)
    {
        host_failed = 1;
        return -EIO;
    }
    stat->filesize = advertised_size;
    stat->flags = 0;
    return 0;
}

int fread(void *ptr, uint32_t size, uint32_t nmemb, int fd)
{
    if (fd != FD || host_open_files <= 0)
    {
        return -EIO;
    }
    if (++host_read_calls == host_fail_read_at)
    {
        host_failed = 1;
        return host_read_error;
    }
    if (host_read_calls == host_short_read_at)
    {
        host_failed = 1;
        if (host_short_read_tail && size * nmemb > 1)
        {
            // Everything but the last byte arrives, yet the call says it read nothing.
            uint32_t n = size * nmemb - 1;
            uint32_t left = file_position < (uint32_t)content_size ? (uint32_t)content_size - file_position : 0;
            memcpy(ptr, content + file_position, n < left ? n : left);
        }
        return 0;
    }
    if (!size || nmemb > ((uint32_t)content_size - file_position) / size) return 0;
    memcpy(ptr, content + file_position, size * nmemb);
    file_position += size * nmemb;
    host_read_bytes += size * nmemb;
    return nmemb;
}

int fseek(int fd, int offset, FILE_SEEK_MODE mode)
{
    if (fd != FD || host_open_files <= 0 || mode != SEEK_SET || offset < 0 || offset > content_size)
        return -EINVARG;
    file_position = offset;
    return 0;
}

void (*host_fclose_hook)(void);

int fclose(int fd)
{
    if (host_fclose_hook)
    {
        host_fclose_hook();
    }
    if (fd != FD || host_open_files <= 0)
    {
        return -EIO;
    }
    host_open_files--;
    return 0;
}

static int known_directory(struct paging_4gb_chunk *directory)
{
    for (int i = 0; i < directory_count; i++)
    {
        if (directories[i] == directory)
        {
            return 1;
        }
    }
    return 0;
}

// The paging layer. One allocation per directory (the real one makes 2 and copies tables later).
static struct paging_4gb_chunk host_kernel_chunk;
const struct paging_4gb_chunk *kernel_paging_chunk(void)
{
    return &host_kernel_chunk;
}

struct paging_4gb_chunk *paging_new_directory(const struct paging_4gb_chunk *kernel)
{
    if (kernel != &host_kernel_chunk)
    {
        problem("new directories must share the kernel's tables");
    }
    struct paging_4gb_chunk *chunk = kzalloc(sizeof(struct paging_4gb_chunk));
    if (!chunk)
    {
        return 0;
    }
    if (directory_count == MAX_DIRECTORIES)
    {
        printf("paging_new_directory: too many directories\n");
        exit(2);
    }
    chunk->directory_entry = (void *)chunk;
    directories[directory_count++] = chunk;
    return chunk;
}

void paging_free_4gb(struct paging_4gb_chunk *chunk)
{
    if (!known_directory(chunk))
    {
        problem("paging_free_4gb() of something that is not a live page directory");
        return;
    }
    for (int i = 0; i < mapping_count; i++)
    {
        if (mappings[i].directory != chunk)
        {
            continue;
        }
        for (int j = 0; j < mappings[i].base_count; j++)
        {
            if (!kalloc_is_live(mappings[i].bases[j]))
            {
                problem("a page directory was freed after memory it maps (free the task first)");
            }
        }
        mappings[i] = mappings[--mapping_count];
        i--;
    }
    for (int i = 0; i < directory_count; i++)
    {
        if (directories[i] == chunk)
        {
            directories[i] = directories[--directory_count];
            break;
        }
    }
    kfree(chunk);
}

void paging_switch(struct paging_4gb_chunk *directory)
{
    if (directory && !known_directory(directory))
    {
        problem("paging_switch() to a page directory that is not live");
    }
    if (host_switch_count < 64)
    {
        host_switches[host_switch_count] = directory;
    }
    host_switch_count++;
}

int host_map(struct paging_4gb_chunk *directory, void *virt, void *phys, void *phys_end, int flags)
{
    if (!known_directory(directory))
    {
        problem("paging_map_range() on a page directory that is not live");
        return -EINVARG;
    }
    if (flags == (PAGING_IS_PRESENT | PAGING_IS_WRITEABLE) && virt == phys)
    {
        // Supervisor identity restoration revokes a user mapping (process_free). A failed map
        // changes nothing, so there is never anything to revoke after one.
        if (++host_unmap_calls == host_fail_unmap_at)
        {
            host_unmap_failed = 1;
            return -EINVARG;
        }
        int revoked = 0;
        for (int i = 0; i < mapping_count; i++)
        {
            if (mappings[i].directory == directory && mappings[i].virt == virt)
            {
                mappings[i] = mappings[--mapping_count];
                i--;
                revoked++;
            }
        }
        if (!revoked)
        {
            problem("revoked a range that was never mapped (a failed map leaves nothing to undo)");
        }
        return 0;
    }
    if (++host_map_calls == host_fail_map_at)
    {
        host_failed = 1;
        return -EINVARG;
    }
    if (mapping_count == MAX_MAPPINGS)
    {
        printf("host_map: too many mappings\n");
        exit(2);
    }
    if (host_map_log_count < HOST_MAX_MAP_LOG)
    {
        struct host_map_record *r = &host_map_log[host_map_log_count];
        r->directory = directory;
        r->virt = virt;
        r->phys = phys;
        r->phys_end = phys_end;
        r->flags = flags;
    }
    host_map_log_count++;
    struct mapping *m = &mappings[mapping_count++];
    m->directory = directory;
    m->virt = virt;
    m->phys = phys;
    m->size = (char *)phys_end - (char *)phys;
    m->flags = flags;
    // Remember the live allocations the mapped range touches.
    // phys is a physical address: the allocations are where the kernel sees it.
    m->base_count = kalloc_live_overlapping(phys_to_virt((uintptr_t)phys), phys_to_virt((uintptr_t)phys_end), m->bases, MAX_BASES);
    return 0;
}

// What arch_vm_map_range calls.
int paging_map_range(struct paging_4gb_chunk *directory, void *virt, void *phys, int count, int flags)
{
    return host_map(directory, virt, phys, (char *)phys + (long)count * PAGING_PAGE_SIZE, flags);
}

int paging_map(struct paging_4gb_chunk *directory, void *virt, void *phys, int flags)
{
    return host_map(directory, virt, phys, (char *)phys + PAGING_PAGE_SIZE, flags);
}

// Tables are not modelled: every live directory counts as having its own.
bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end)
{
    return known_directory(chunk);
}

int paging_set(uint32_t *directory, void *virt, uint32_t val) { return 0; }
uint32_t paging_get(uint32_t *directory, void *virt)
{
    return 0;
}

void *paging_align_address(void *ptr)
{
    unsigned long p = (unsigned long)ptr;
    return (void *)((p + PAGING_PAGE_SIZE - 1) & ~(unsigned long)(PAGING_PAGE_SIZE - 1));
}

void *paging_align_to_lower_page(void *addr)
{
    return (void *)((unsigned long)addr & ~(unsigned long)(PAGING_PAGE_SIZE - 1));
}

int host_translate_calls;
int paging_user_translate(uint32_t *directory, user_addr_t address, int write, void **out)
{
    host_translate_calls++;
    int flags = PAGING_IS_PRESENT | PAGING_IS_WRITEABLE;
    void *physical = (void *)(unsigned long)address;
    for (int i = mapping_count - 1; i >= 0; i--)
    {
        struct mapping *m = &mappings[i];
        unsigned long start = (unsigned long)m->virt;
        if (m->directory->directory_entry == directory && address >= start && address - start < m->size)
        {
            flags = m->flags;
            physical = (char *)m->phys + (address - start);
            break;
        }
    }
    int required = PAGING_IS_PRESENT | PAGING_ACCESS_FROM_ALL | (write ? PAGING_IS_WRITEABLE : 0);
    if ((flags & required) != required) return -EINVARG;
    *out = physical;
    return 0;
}

void kernel_page() {}
void user_registers() {}
// No FPU on the host: the FPU calls do nothing here (scripts/tests/host/fpu-owner.c checks them).
void fpu_task_init(void *area) {}
void fpu_save(void *area) {}
void fpu_restore(void *area) {}
// The kernel stack slots and the TSS exist only in the kernel: task_switch writes this copy's
// esp0, and the canary band (kstack.c) is not modelled.
struct tss tss;
void task_kernel_stack_init(const struct task *task)
{
}
void task_kernel_stack_check(const struct task *task)
{
}

// Sleeping is not under test with these stand-ins: task_next's idle loop and syscall 12's clock
// stop the check if they are ever reached.
void IRQ_ON_AND_PAUSE(void)
{
    printf("IRQ_ON_AND_PAUSE() called unexpectedly\n");
    exit(4);
}

uint32_t pit_get_ticks(void)
{
    printf("pit_get_ticks() called unexpectedly\n");
    exit(4);
}

uint32_t pit_ms_to_ticks(uint32_t milliseconds)
{
    printf("pit_ms_to_ticks() called unexpectedly\n");
    exit(4);
}

void task_return(struct registers *regs)
{
    if (host_task_return_armed)
    {
        host_task_return_armed = 0;
        host_task_return_regs = regs;
        longjmp(host_task_return_jump, 1);
    }
    printf("task_return() called unexpectedly\n");
    exit(4);
}

void print(const char *str)
{
    // The wording is not the test's business: only that a message was printed.
    host_prints++;
}

extern struct task *current_task;
extern struct task *task_head;
extern struct task *task_tail;
extern struct process *keyboard_owners[RORTHOX_CONSOLES];

int host_snapshot_take(struct host_snapshot *s, char *message, int size)
{
    memset(s, 0, sizeof(*s));
    s->head = task_head;
    s->tail = task_tail;
    s->current_task = current_task;
    for (int i = 0; i < RORTHOX_CONSOLES; i++)
    {
        s->keyboard_owners[i] = keyboard_owners[i];
    }
    for (int i = 0; i < RORTHOX_MAX_PROCESSES && i < 32; i++)
    {
        s->slots[i] = process_get(i);
    }
    s->live = kalloc_live();
    s->open_files = host_open_files;
    struct task *prev = 0;
    for (struct task *t = task_head; t; t = t->next)
    {
        if (s->task_count == HOST_MAX_TASKS)
        {
            host_snprintf(message, size, "the task list has more than %d tasks (a loop?)", HOST_MAX_TASKS);
            return 0;
        }
        if (t->prev != prev)
        {
            host_snprintf(message, size, "task %d in the list has a wrong prev link", s->task_count);
            return 0;
        }
        s->tasks[s->task_count++] = t;
        prev = t;
    }
    if (prev != task_tail)
    {
        host_snprintf(message, size, "the list tail is not the last task");
        return 0;
    }
    return 1;
}

int host_snapshot_compare(const struct host_snapshot *a, const struct host_snapshot *b, char *message, int size)
{
    if (a->task_count != b->task_count)
    {
        host_snprintf(message, size, "the task list has %d tasks, expected %d", b->task_count, a->task_count);
        return 1;
    }
    for (int i = 0; i < a->task_count; i++)
    {
        if (a->tasks[i] != b->tasks[i])
        {
            host_snprintf(message, size, "task %d in the list changed", i);
            return 1;
        }
    }
    if (a->head != b->head || a->tail != b->tail)
    {
        host_snprintf(message, size, "the list head or tail changed");
        return 1;
    }
    if (a->current_task != b->current_task)
    {
        host_snprintf(message, size, "the current task changed");
        return 1;
    }
    for (int i = 0; i < RORTHOX_CONSOLES; i++)
    {
        if (a->keyboard_owners[i] != b->keyboard_owners[i])
        {
            host_snprintf(message, size, "the keyboard owner of console %d changed", i + 1);
            return 1;
        }
    }
    for (int i = 0; i < RORTHOX_MAX_PROCESSES && i < 32; i++)
    {
        if (a->slots[i] != b->slots[i])
        {
            host_snprintf(message, size, "process slot %d changed", i);
            return 1;
        }
    }
    if (a->open_files != b->open_files)
    {
        host_snprintf(message, size, "%d files open, expected %d", b->open_files, a->open_files);
        return 1;
    }
    if (a->live != b->live)
    {
        host_snprintf(message, size, "%d allocations left over", b->live - a->live);
        return 1;
    }
    return 0;
}

struct process *host_load_caller(void)
{
    struct process *caller = 0;
    int res = process_load_for_slot("0:/shell.elf", &caller, 0, RORTHOX_PLEDGE_ALL);
    if (res < 0 || !caller || process_get(0) != caller || !caller->task)
    {
        printf("could not load the caller process (%d)\n", res);
        exit(2);
    }
    // Like the kernel's shell on console 1: the keyboard comes back to it
    caller->console_leader = true;
    process_switch(caller);
    current_task = caller->task;
    if (task_head != caller->task || task_tail != caller->task)
    {
        printf("the caller's task is not the only task in the list\n");
        exit(2);
    }
    return caller;
}

void PANIC(const char *msg, const char *file, int line)
{
    printf("PANIC: %s", msg);
    exit(3);
}
