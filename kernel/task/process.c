#include "include/kernel/kconfig.h"
#include "process.h"
#include "config.h"
#include "status.h"
#include "task/task.h"
#include "memory/memory.h"
#include "string/string.h"
#include "fs/file.h"
#include "fs/path.h"
#include "environment.h"
#include "memory/heap/kheap.h"
#include "memory/paging/paging.h"
#include "arch/arch.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "include/kernel/errname.h"
#include "loader/formats/elfloader.h" // abstract it like the vfs
#include "include/kernel/sys.h"
#include "include/kernel/tty.h"
#include "include/kernel/klog.h"
#include "include/kernel/assert.h"
#include "include/kernel/protocol.h"
#include "keyboard/keyboard.h"

// The keyboard owner of each console: the process its keys go to, NULL for none (keys typed on
// that console are dropped). Changed only with IF=0.
struct process *keyboard_owners[RORTHOX_CONSOLES];

static struct process *processes[RORTHOX_MAX_PROCESSES] = {};

// The pid process_alloc_pid tries next.
static int next_pid = 1;

static void process_init(struct process *process)
{
    memset(process, 0, sizeof(struct process));
}

struct process *process_keyboard_owner(int console)
{
    if (console < 0 || console >= RORTHOX_CONSOLES)
    {
        return NULL;
    }
    return keyboard_owners[console];
}

struct process *process_current(void)
{
    return process_keyboard_owner(vt_visible_console());
}

void console_show(int console)
{
    KASSERT(irqs_disabled());
    if (vt_show(console))
    {
        klog_info("tty", "console %d shown", console + 1);
    }
}

int process_output_console(void)
{
    struct task *task = task_current();
    return task && task->process ? task->process->console : -1;
}

struct process *process_get(int process_id)
{
    if (process_id < 0 || process_id >= RORTHOX_MAX_PROCESSES)
    {
        return NULL;
    }

    return processes[process_id];
}

struct process *process_find_pid(int pid)
{
    if (pid <= 0)
    {
        return NULL;
    }
    for (int i = 0; i < RORTHOX_MAX_PROCESSES; i++)
    {
        if (processes[i] && processes[i]->pid == pid)
        {
            return processes[i];
        }
    }
    return NULL;
}

int process_list_info(struct rorthox_process_info list[RORTHOX_MAX_PROCESSES])
{
    // One pass with IF=0: no process starts or ends and no task changes state meanwhile.
    KASSERT(irqs_disabled());
    memset(list, 0, RORTHOX_MAX_PROCESSES * sizeof(*list));
    int count = 0;
    for (int i = 0; i < RORTHOX_MAX_PROCESSES; i++)
    {
        const struct process *process = processes[i];
        if (!process)
        {
            continue;
        }
        struct rorthox_process_info *info = &list[count++];
        info->pid = process->pid;
        info->parent_pid = process->parent_pid;
        info->console = process->console + 1;
        // A published process keeps its task until process_terminate unlinks it, which never blocks
        // in between; 0 (runnable) only if that ever changes.
        info->state = process->task ? (uint8_t)process->task->state : TASK_RUNNABLE;
        if (keyboard_owners[process->console] == process)
        {
            info->flags |= RORTHOX_PROCESS_KEYBOARD;
        }
        if (process->console_leader)
        {
            info->flags |= RORTHOX_PROCESS_LEADER;
        }
        // The file name after the last '/', cut to fit; the rest of name stays zero
        const char *name = process->filename;
        for (int j = 0; j < RORTHOX_MAX_PATH && process->filename[j]; j++)
        {
            if (process->filename[j] == '/')
            {
                name = &process->filename[j + 1];
            }
        }
        for (int j = 0; j < RORTHOX_PROCESS_NAME_SIZE - 1 && name[j]; j++)
        {
            info->name[j] = name[j];
        }
    }
    return count;
}

int process_alloc_pid(void)
{
    // At most RORTHOX_MAX_PROCESSES pids are live, so this ends within that many + 1 tries.
    for (;;)
    {
        int pid = next_pid;
        next_pid = next_pid == INT32_MAX ? 1 : next_pid + 1;
        if (!process_find_pid(pid))
        {
            return pid;
        }
    }
}

// Makes process the keyboard owner of console without recording where the keys came from
// (process NULL: nobody gets that console's keys).
static void process_give_keyboard(int console, struct process *process)
{
    KASSERT(console >= 0 && console < RORTHOX_CONSOLES && (!process || process->console == console));
    keyboard_owners[console] = process;
    // The new keyboard owner may already wait for a key (syscall 33). Keys only queue for the
    // owner, which wakes at once, so its queue should be empty; deliver anyway rather than wait.
    keyboard_wake_waiter(process);
}

int process_switch(struct process *process)
{
    struct process *owner = keyboard_owners[process->console];
    // The keys go back to the owner before it when this one ends (process_unlink).
    if (process != owner)
    {
        process->keyboard_from_pid = owner ? owner->pid : 0;
    }
    process_give_keyboard(process->console, process);
    return 0;
}

static int process_find_free_allocation_index(struct process *process)
{
    int res = -ENOMEM;

    for (int i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        if (process->allocations[i].ptr == 0x00)
        {
            res = i;
            break;
        }
    }

    return res;
}

// Charges are 32 bits, the kernel's width, so the host tests see the same wraparound as the kernel.
static uint32_t process_allocation_charge(size_t size)
{
    if (!size || size > UINT32_MAX - (PAGING_PAGE_SIZE - 1U))
    {
        return 0;
    }

    return ((size + PAGING_PAGE_SIZE - 1U) / PAGING_PAGE_SIZE) * PAGING_PAGE_SIZE;
}

// Every heap allocation a program can write is a whole number of pages, so it has no heap slack
// after its size: the canary of the heap checks never lies in user-writable memory.
static void *process_zalloc_user(size_t size)
{
    uint32_t charge = process_allocation_charge(size);
    return charge ? kzalloc(charge) : NULL;
}

// The same rule for each allocation the mapping paths give to a program (ELF segments come from
// the loader, not from process_zalloc_user). Only the heap checks record the size.
static void process_check_user_memory(void *ptr)
{
    if (IS_ENABLED(CONFIG_HEAP_CHECKS))
    {
        size_t size = kheap_allocation_size(ptr);
        KASSERT(size && size % PAGING_PAGE_SIZE == 0);
    }
}

static void process_uncharge_allocation(struct process *process, size_t size)
{
    uint32_t charge = process_allocation_charge(size);
    if (!charge || charge > process->heap_used_bytes)
    {
        PANIC("Invalid process heap accounting", __FILE__, __LINE__);
    }
    process->heap_used_bytes -= charge;
}

user_addr_t process_user_address(const void *ptr)
{
    user_addr_t address = virt_to_phys(ptr);
    // A kernel address given to a program would let it name kernel memory (x86-64: the direct map).
    KASSERT(arch_is_user_addr(address));
    return address;
}

// Maps the whole pages under the size bytes at kernel pointer ptr at user address address (with
// the same offset in its page). All or nothing, like arch_vm_map_range. A different offset is
// refused: mapping whole pages would then show the program kernel bytes next to ptr.
static int process_map_pages(struct process *process, user_addr_t address, const void *ptr, uint32_t size, int flags)
{
    uintptr_t phys = virt_to_phys(ptr);
    if ((address ^ phys) & (PAGING_PAGE_SIZE - 1))
    {
        return -EINVARG;
    }

    uintptr_t start = phys & ~(uintptr_t)(PAGING_PAGE_SIZE - 1);
    size_t count = (size_t)(((uint64_t)(phys - start) + size + PAGING_PAGE_SIZE - 1) / PAGING_PAGE_SIZE);
    return arch_vm_map_range(process->task->page_directory, address & ~(user_addr_t)(PAGING_PAGE_SIZE - 1), start,
                             count, flags);
}

// User mappings are changed with IF=0, under kernel CR3, while the task directory is inactive.
void *process_malloc(struct process *process, size_t size)
{
    uint32_t charge = process_allocation_charge(size);
    if (!process || !charge)
    {
        return 0;
    }

    int index = process_find_free_allocation_index(process);
    if (index < 0 || process->heap_used_bytes > PROCESS_HEAP_LIMIT_BYTES ||
        charge > PROCESS_HEAP_LIMIT_BYTES - process->heap_used_bytes)
    {
        return 0;
    }

    void *ptr = process_zalloc_user(size);
    if (!ptr)
    {
        goto out_err;
    }

    process_check_user_memory(ptr);
    // The heap never hands out the kernel's fixed area (kheap_init), so a user address equal to the
    // physical one is never in the program window, the user stack or the kernel stacks.
    user_addr_t address = process_user_address(ptr);
    KASSERT(address >= RORTHOX_KERNEL_TSS_STACK_TOP);
    int res = process_map_pages(process, address, ptr, size, VM_USER | VM_WRITE);
    if (res < 0)
    {
        // Range mapping is atomic: no user mapping was published on failure.
        goto out_err;
    }

    process->allocations[index].ptr = ptr;
    process->allocations[index].size = size;
    process->heap_used_bytes += charge;
    return ptr;

out_err:
    if (ptr)
    {
        kfree(ptr);
    }
    return 0;
}

_Static_assert(RORTHOX_KERNEL_TSS_STACK_TOP >= RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT,
               "heap allocations (all above the kernel stacks) must not overlap the program window or user stack");
_Static_assert(RORTHOX_HEAP_BLOCK_SIZE == PAGING_PAGE_SIZE,
    "heap blocks must match pages to keep allocation ownership separate");
_Static_assert(USER_PROGRAM_STACK_SIZE % PAGING_PAGE_SIZE == 0,
    "user stack backing must contain whole pages");

static int process_region_span(user_addr_t address, user_addr_t start, uint32_t size, uint32_t *available)
{
    if (address < start || address - start >= size)
    {
        return -EINVARG;
    }

    *available = size - (uint32_t)(address - start);
    return 0;
}

int process_user_span(struct process *process, user_addr_t address, int write, uint32_t *available)
{
    if (!process || !address || !available)
    {
        return -EINVARG;
    }

    if (process->stack && process_region_span(address, RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_END,
        USER_PROGRAM_STACK_SIZE, available) == 0)
    {
        return 0;
    }

    for (int i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        struct process_allocation *allocation = &process->allocations[i];
        if (allocation->ptr && process_region_span(address, process_user_address(allocation->ptr),
                                                   allocation->size, available) == 0)
        {
            return 0;
        }
    }

    if (process->filetype == PROCESS_FILETYPE_BINARY)
    {
        return process_region_span(address, RORTHOX_PROGRAM_VIRTUAL_ADDRESS, process->size, available);
    }
    if (process->filetype == PROCESS_FILETYPE_ELF && process->elf_file)
    {
        struct elf_file *file = process->elf_file;
        for (unsigned int i = 0; i < file->segment_count; i++)
        {
            Elf_Phdr *phdr = elf_program_header(file, i);
            // Only exact bytes of an owned segment count, not page padding or gaps.
            if (phdr->p_type == PT_LOAD && file->segment_memory[i] && (!write || (phdr->p_flags & PF_W)) &&
                process_region_span(address, phdr->p_vaddr, phdr->p_memsz, available) == 0)
            {
                return 0;
            }
        }
    }

    return -EINVARG;
}

// The allocation whose user address is address, NULL if the process has none there. Matched
// against each allocation's own user address: the user's value is never turned into a pointer.
static struct process_allocation *process_get_allocation_by_addr(struct process *process, user_addr_t address)
{
    for (int i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        struct process_allocation *allocation = &process->allocations[i];
        if (allocation->ptr && process_user_address(allocation->ptr) == address)
        {
            return allocation;
        }
    }

    return 0;
}

void process_free(struct process *process, user_addr_t address)
{
    if (!process || !address)
    {
        return;
    }

    // Revoke user access before removing ownership or reusing the backing blocks.
    struct process_allocation *allocation = process_get_allocation_by_addr(process, address);
    if (!allocation)
    {
        // Oops its not our pointer
        return;
    }

    // The map in process_malloc made every table of the range private, so the revocation needs
    // no allocation and can only fail on a corrupted directory.
    void *ptr = allocation->ptr;
    KASSERT(paging_range_is_private(process->task->page_directory, (void *)address,
                                    (void *)(address + process_allocation_charge(allocation->size))));
    int res = process_map_pages(process, address, ptr, allocation->size, VM_WRITE);
    if (res < 0)
    {
        return;
    }

    process_uncharge_allocation(process, allocation->size);
    allocation->ptr = 0x00;
    allocation->size = 0;

    // We can now free the memory
    kfree(ptr);
}

static int process_terminate_allocation(struct process *process)
{
    int i;
    for (i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        if (process->allocations[i].ptr)
        {
            process_free(process, process_user_address(process->allocations[i].ptr));
        }
    }

    return 0;
}

// The task directory must be destroyed before releasing allocations whose revocation failed.
static void process_release_remaining_allocations(struct process *process)
{
    for (int i = 0; i < RORTHOX_MAX_PROGRAM_ALLOCATIONS; i++)
    {
        if (process->allocations[i].ptr)
        {
            process_uncharge_allocation(process, process->allocations[i].size);
            kfree(process->allocations[i].ptr);
            process->allocations[i].ptr = 0;
            process->allocations[i].size = 0;
        }
    }
}

static int process_free_binary_data(struct process *process)
{
    kfree(process->ptr);
    return 0;
}

static int process_free_elf_data(struct process *process)
{
    elf_close(process->elf_file);
    return 0;
}

static int process_free_program_data(struct process *process)
{
    int res = 0;
    
    switch(process->filetype)
    {
        case PROCESS_FILETYPE_BINARY:
            res = process_free_binary_data(process);
            break;
        case PROCESS_FILETYPE_ELF:
            res = process_free_elf_data(process);
            break;
        default:
            res = -EINVARG;
            break;
    }

    return res;
}

// The leader of console (its boot shell), NULL once it has ended
static struct process *process_console_leader(int console)
{
    for (int i = 0; i < RORTHOX_MAX_PROCESSES; i++)
    {
        if (processes[i] && processes[i]->console_leader && processes[i]->console == console)
        {
            return processes[i];
        }
    }
    return NULL;
}

static void process_unlink(struct process *process)
{
    processes[process->id] = 0x00;

    int console = process->console;
    if (keyboard_owners[console] == process)
    {
        // Back to the process that had the keys before this one took them (its starter: only the
        // owner hands them on), if it is still alive and on this console, else to the console's
        // leader, else to nobody.
        struct process *previous = process_find_pid(process->keyboard_from_pid);
        if (!previous || previous->console != console)
        {
            previous = process_console_leader(console);
        }
        process_give_keyboard(console, previous);
    }
}

int process_find_exit(const struct process *parent, int pid)
{
    for (int i = 0; i < parent->exits_count; i++)
    {
        int index = (parent->exits_head + i) % RORTHOX_MAX_PROCESSES;
        if (parent->exits[index].pid == pid)
        {
            return index;
        }
    }
    return -1;
}

void process_remove_exit(struct process *parent, int index)
{
    int at = (index - parent->exits_head + RORTHOX_MAX_PROCESSES) % RORTHOX_MAX_PROCESSES;
    KASSERT(index >= 0 && index < RORTHOX_MAX_PROCESSES && at < parent->exits_count);
    // The newer records move up one place, so the ring stays in the order the children ended.
    for (int i = at; i + 1 < parent->exits_count; i++)
    {
        parent->exits[(parent->exits_head + i) % RORTHOX_MAX_PROCESSES] =
            parent->exits[(parent->exits_head + i + 1) % RORTHOX_MAX_PROCESSES];
    }
    parent->exits_count--;
}

// Records that the child pid ended with status, for the parent's wait. A full ring drops the oldest.
static void process_push_exit(struct process *parent, int pid, int status)
{
    if (parent->exits_count == RORTHOX_MAX_PROCESSES)
    {
        if (!parent->exits_dropped_logged)
        {
            klog_warn("proc", "pid %d has %d unread child exits, dropping the oldest", parent->pid, RORTHOX_MAX_PROCESSES);
            parent->exits_dropped_logged = true;
        }
        parent->exits_head = (parent->exits_head + 1) % RORTHOX_MAX_PROCESSES;
        parent->exits_count--;
    }
    struct child_exit *record = &parent->exits[(parent->exits_head + parent->exits_count) % RORTHOX_MAX_PROCESSES];
    record->pid = pid;
    record->status = status;
    parent->exits_count++;
}

int process_open_file(struct process *process, const char *path, int mode)
{
    return process_open_file_policy(process, path, mode, FILE_OPEN_LEGACY);
}

int process_open_file_policy(struct process *process, const char *path, int mode, FILE_OPEN_POLICY policy)
{
    if (!process)
    {
        return -EINVARG;
    }
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++)
    {
        if (process->files[i] != 0)
        {
            continue;
        }

        // Reserve before an open that may create or truncate, publish only on success. The open
        // may block on the disk; only this process's own syscalls change its table meanwhile, and
        // it is in this one.
        process->files[i] = -1;
        int fd = file_open_policy(path, mode, policy);
        if (fd < 0)
        {
            process->files[i] = 0;
            return fd;
        }
        process->files[i] = fd;
        return i + 1;
    }
    return -EMFILE;
}

int process_file_descriptor(struct process *process, int handle)
{
    if (!process || handle < 1 || handle > RORTHOX_FILE_MAX_OPEN || process->files[handle - 1] <= 0)
    {
        return -EBADF;
    }
    return process->files[handle - 1];
}

int process_close_file(struct process *process, int handle)
{
    int fd = process_file_descriptor(process, handle);
    if (fd < 0)
    {
        return fd;
    }
    process->files[handle - 1] = 0;
    return fclose(fd);
}

void process_close_files(struct process *process)
{
    if (!process)
    {
        return;
    }
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++)
    {
        int fd = process->files[i];
        process->files[i] = 0;
        if (fd > 0)
        {
            fclose(fd);
        }
    }
}

int process_terminate(struct process *process)
{
    if (!process || (process->filetype != PROCESS_FILETYPE_BINARY &&
        process->filetype != PROCESS_FILETYPE_ELF))
    {
        return -EINVARG;
    }
    // From here on a kill changes nothing: the process is ending anyway.
    process->exiting = true;

    // The only step that may block (on the filesystem lock or the disk): the task is still
    // current and the process still holds its slot. Nothing after task_free blocks, so no new
    // process can take this slot's kernel stack while this code still runs on it.
    process_close_files(process);
    process_terminate_allocation(process);

    // Kernel CR3 is active: destroy user mappings before releasing their backing.
    task_free(process->task);
    process->task = 0;
    process_release_remaining_allocations(process);

    // Validated ELF/raw release is non-failing; destruction must finish once started.
    process_free_program_data(process);

    // Free the process stack memory.
    kfree(process->stack);

    // Unlink the process from the processes array
    process_unlink(process);
    // A spawned child tells its parent, if that is still alive: after the unlink, so a wait that
    // finds no record also finds no live child. Nothing here blocks. A process that ends is not
    // blocked in its own wait, so nobody waits on its queue.
    KASSERT(!process->child_wait.head);
    struct process *parent = process->waitable ? process_find_pid(process->parent_pid) : NULL;
    if (parent)
    {
        process_push_exit(parent, process->pid, process->exit_status);
        wake_up_all(&parent->child_wait);
    }
    // Its pid can come back for a new process (process_alloc_pid wraps): its children have no
    // parent any more, and nobody hands the keyboard back to it.
    for (int i = 0; i < RORTHOX_MAX_PROCESSES; i++)
    {
        struct process *other = processes[i];
        if (!other)
        {
            continue;
        }
        if (other->parent_pid == process->pid)
        {
            other->parent_pid = 0;
        }
        if (other->keyboard_from_pid == process->pid)
        {
            other->keyboard_from_pid = 0;
        }
    }
    klog_info("proc", "pid %d exit %s", process->pid, process->filename);
    // The process is gone: tell the debug log (exit and fault alike)
    protocol_line(PROTOCOL_END, 0, process->filename);
    kfree(process);

    return 0;
}

int process_kill(struct process *process, int killer_pid)
{
    KASSERT(irqs_disabled());
    KASSERT(process && !process->console_leader);
    struct task *task = process->task;
    if (process->exiting || !task)
    {
        return 0;
    }
    // Already marked: one kill wakes and logs once, however often it is asked for
    if (process->kill_pending)
    {
        return 0;
    }

    process->kill_pending = true;
    if (killer_pid == KILL_FROM_KEYBOARD)
    {
        klog_info("proc", "pid %d killed by keyboard", process->pid);
    }
    else
    {
        klog_info("proc", "pid %d killed by %d", process->pid, killer_pid);
    }
    // Its saved registers stay as they are: it never runs its program again.
    if (task->state == TASK_WAIT_KEY || task->state == TASK_SLEEPING)
    {
        task->state = TASK_RUNNABLE;
    }
    else if (task->state == TASK_BLOCKED && task->waiting_on == &process->child_wait)
    {
        task_interrupt(task);
    }
    return 0;
}

void process_get_arguments(struct process *process, int *argc, user_addr_t *argv)
{
    *argc = process->arguments.argc;
    *argv = process->arguments.argv;
}

static int process_count_command_arguments(struct command_argument *root_argument)
{
    struct command_argument *current = root_argument;
    int i = 0;
    while (current)
    {
        if (i >= RORTHOX_MAX_COMMAND_ARGUMENTS ||
            strnlen(current->argument, sizeof(current->argument)) == sizeof(current->argument))
        {
            return -EINVARG;
        }
        i++;
        current = current->next;
    }

    return i;
}

/// @brief Take any given command argument and store it in the process argument for us.
/// @param process 
/// @param root_argument 
/// @return response code
int process_inject_arguments(struct process *process, struct command_argument *root_argument)
{
    int res = 0;

    struct command_argument *current = root_argument;
    int i = 0;
    int argc = process_count_command_arguments(root_argument);
    if (argc < 0)
    {
        res = argc;
        goto out;
    }
    if (argc == 0)
    {
        res = -EIO;
        goto out;
    }

    user_addr_t *argv = process_malloc(process, sizeof(user_addr_t) * argc);
    if (!argv)
    {
        res = -ENOMEM;
        goto out;
    }

    while (current)
    {
        char *argument_str = process_malloc(process, sizeof(current->argument));
        if (!argument_str)
        {
            res = -ENOMEM;
            goto out_free;
        }

        strncpy(argument_str, current->argument, sizeof(current->argument));
        argv[i] = process_user_address(argument_str);
        current = current->next;
        i++;
    }

    process->arguments.argc = argc;
    process->arguments.argv = process_user_address(argv);
    goto out;

out_free:
    while (i > 0)
    {
        process_free(process, argv[--i]);
    }
    process_free(process, process_user_address(argv));
out:
    return res;
}

static int process_load_binary(const char *filename, struct process *process)
{
    int res = 0;
    void *program_data_ptr = 0x00;
    int fd = fopen(filename, "r");
    if (!fd)
    {
        res = -EIO;
        goto out;
    }

    struct file_stat stat;
    res = fstat(fd, &stat);
    if (res != RORTHOX_ALL_OK)
    {
        goto out;
    }

    // A file with the ELF magic is never run as raw code: elf_load refused it (another class or
    // machine), so it stays refused, whatever its size and before anything is allocated.
    char magic[SELFMAG];
    uint32_t magic_size = 0;
    if (stat.filesize >= sizeof(magic))
    {
        if (fread(magic, sizeof(magic), 1, fd) != 1)
        {
            res = -EIO;
            goto out;
        }
        if (memcmp(magic, ELFMAG, sizeof(magic)) == 0)
        {
            res = -EINFORMAT;
            goto out;
        }
        magic_size = sizeof(magic);
    }

    if (!stat.filesize || stat.filesize >
        (uint32_t)(RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT - RORTHOX_PROGRAM_VIRTUAL_ADDRESS))
    {
        res = -EINVARG;
        goto out;
    }

    program_data_ptr = process_zalloc_user(stat.filesize);
    if (!program_data_ptr)
    {
        res = -ENOMEM;
        goto out;
    }

    memcpy(program_data_ptr, magic, magic_size);
    if (stat.filesize > magic_size &&
        fread((uint8_t *)program_data_ptr + magic_size, stat.filesize - magic_size, 1, fd) != 1)
    {
        res = -EIO;
        goto out;
    }

    process->filetype = PROCESS_FILETYPE_BINARY;
    process->ptr = program_data_ptr;
    process->size = stat.filesize;

out:
    if (res < 0)
        if (program_data_ptr)
            kfree(program_data_ptr);
    fclose(fd);
    return res;
}

static int process_load_elf(const char *filename, struct process *process)
{
    int res = 0;
    struct elf_file *elf_file = 0;
    res = elf_load(filename, &elf_file);
    if (res < 0)
    {
        goto out;
    }

    process->filetype = PROCESS_FILETYPE_ELF;
    process->elf_file = elf_file;
out:
    return res;
}

// will check if it is a executable, binary file, elf, and responsible for loadind the data
static int process_load_data(const char *filename, struct process *process, int elf_only)
{
    int res = 0;
    res = process_load_elf(filename, process);
    // -EINFORMAT: not an ELF program for this arch. The raw loader then runs only a file without
    // the ELF magic; a malformed ELF file stays an error.
    if (res == -EINFORMAT && !elf_only)
    {
        res = process_load_binary(filename, process);
    }

    return res;
}

static int process_map_binary(struct process *process)
{
    process_check_user_memory(process->ptr);
    return process_map_pages(process, RORTHOX_PROGRAM_VIRTUAL_ADDRESS, process->ptr, process->size, VM_USER | VM_WRITE | VM_EXEC);
}

static int process_map_elf(struct process *process)
{
    int res = 0;

    struct elf_file *elf_file = process->elf_file;
    Elf_Ehdr *header = elf_header(elf_file);
    Elf_Phdr *phdrs = elf_program_headers(elf_file);
    for (int i = 0; i < header->e_phnum; i++)
    {
        Elf_Phdr *phdr = &phdrs[i];
        if (phdr->p_type != PT_LOAD || !phdr->p_memsz)
        {
            continue;
        }
        void *segment = elf_phdr_segment_address(elf_file, phdr);
        process_check_user_memory(elf_file->segment_memory[i]);
        int flags = VM_USER;
        if (phdr->p_flags & PF_W)
        {
            flags |= VM_WRITE;
        }
        if (phdr->p_flags & PF_X)
        {
            flags |= VM_EXEC;
        }
        res = process_map_pages(process, phdr->p_vaddr, segment, phdr->p_memsz, flags);
        if (res < 0)
        {
            break;
        }
    }

    return res;
}

int process_map_memory(struct process *process)
{
    int res = 0;

    switch (process->filetype)
    {
    case PROCESS_FILETYPE_ELF:
        res = process_map_elf(process);
        break;
    case PROCESS_FILETYPE_BINARY:
        res = process_map_binary(process);
        break;

    default:
        PANIC("process_map_memory: Invalid filetype", __FILE__, __LINE__);
        break;
    }

    if (res < 0)
    {
        goto out;
    }

    // Finally map the stack
    process_check_user_memory(process->stack);
    KASSERT(virt_to_phys(process->stack) >= RORTHOX_KERNEL_TSS_STACK_TOP);
    res = process_map_pages(process, RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_END, process->stack, USER_PROGRAM_STACK_SIZE, VM_USER | VM_WRITE);

out:
    return res;
}

static int process_get_free_slot(void)
{
    for (int i = 0; i < RORTHOX_MAX_PROCESSES; i++)
    {
        if (processes[i] == 0)
            return i;
    }
    
    return -EISTKN;
}

static int process_load_for_slot_with_arguments(const char *filename, struct process **process, int process_slot, struct command_argument *root_argument, uint32_t promises,
                                                const struct process *starter, const struct process_spawn_options *options);

static int process_load_with_options(const char *filename, struct process **process, struct command_argument *root_argument, uint32_t promises,
                                     const struct process *starter, const struct process_spawn_options *options)
{
    int res = 0;
    // The whole load holds the filesystem lock: the slot is taken only when the process is
    // published at the end, so a second load that ran while this one waits for the disk would
    // pick the same free slot.
    fs_lock();
    int process_slot = process_get_free_slot();
    if (process_slot < 0)
    {
        res = -EISTKN;
        goto out;
    }

    res = process_load_for_slot_with_arguments(filename, process, process_slot, root_argument, promises, starter, options);
out:
    fs_unlock();
    return res;
}

int process_load_with_arguments(const char *filename, struct process **process, struct command_argument *root_argument, uint32_t promises,
                                const struct process *starter)
{
    return process_load_with_options(filename, process, root_argument, promises, starter, NULL);
}

int process_load_spawn(const char *filename, struct process **process, struct command_argument *root_argument, uint32_t promises,
                       const struct process *starter, const struct process_spawn_options *options)
{
    if (!options)
    {
        return -EINVARG;
    }
    return process_load_with_options(filename, process, root_argument, promises, starter, options);
}

int process_load(const char *filename, struct process **process, uint32_t promises)
{
    return process_load_with_arguments(filename, process, NULL, promises, NULL);
}

// Discard an unpublished process, including argument allocations that could not be revoked.
// Its directory was never active; destroy even partial user maps before freeing backing.
static void process_discard(struct process *process)
{
    if (!process)
    {
        return;
    }

    process_close_files(process);
    task_discard(process->task);
    process->task = 0;
    process_release_remaining_allocations(process);
    kfree(process->stack);
    if (process->ptr)
    {
        process_free_program_data(process);
    }
    kfree(process);
}

int process_load_for_slot(const char *filename, struct process **process, int process_slot, uint32_t promises)
{
    return process_load_for_slot_with_arguments(filename, process, process_slot, NULL, promises, NULL, NULL);
}

int process_load_console(const char *filename, struct process **process, int console, uint32_t promises)
{
    _Static_assert(RORTHOX_CONSOLES >= 1 && RORTHOX_CONSOLES <= 9, "CONSOLE=<n> is one digit");
    KASSERT(irqs_disabled() && console >= 0 && console < RORTHOX_CONSOLES && !keyboard_owners[console]);
    struct process *leader = NULL;
    int res = process_load(filename, &leader, promises);
    if (res < 0)
    {
        return res;
    }
    KASSERT(leader);
    // Nothing has run yet (no task runs before the first iret, and boot loads don't wait for
    // IRQ 14), so this is still part of the load: the program never sees another environment.
    int size = leader->environment_size;
    const char name[] = "CONSOLE=";
    KASSERT(size + (int)sizeof(name) + 1 <= (int)sizeof(leader->environment));
    memcpy(leader->environment + size, (void *)name, sizeof(name) - 1);
    size += sizeof(name) - 1;
    leader->environment[size++] = (char)('1' + console);
    leader->environment[size++] = 0;
    KASSERT(environment_validate(leader->environment, size) == 0);
    leader->environment_size = (uint16_t)size;
    leader->console = console;
    leader->console_leader = true;
    process_switch(leader);
    klog_info("proc", "pid %d leads console %d", leader->pid, console + 1);
    *process = leader;
    return 0;
}

// The path as the loader read it, for the lines that name the process ("# end <path>", the
// kernel log): pathparser_parse stops at the first empty part, so "0:/blank.elf//x" opened
// 0:/blank.elf, and a trailing '/' ends no part either. Cut there, so a program can't name
// another program in those lines.
static void process_cut_filename(char *filename)
{
    if (strnlen(filename, RORTHOX_MAX_PATH) < 3)
    {
        return;
    }
    for (int i = 2; filename[i]; i++)
    {
        if (filename[i] == '/' && (filename[i + 1] == '/' || filename[i + 1] == 0))
        {
            // Keep the drive's "0:/"
            filename[i > 2 ? i : 3] = 0;
            break;
        }
    }
}

static void process_set_environment(struct process *process, const struct process *starter,
                                    const struct process_spawn_options *options)
{
    if (options)
    {
        KASSERT(options->environment_size <= sizeof(process->environment));
        if (options->environment_size)
        {
            memcpy(process->environment, (void *)options->environment, options->environment_size);
        }
        process->environment_size = options->environment_size;
    }
    else if (starter)
    {
        KASSERT(starter->environment_size <= sizeof(process->environment));
        memcpy(process->environment, (void *)starter->environment, starter->environment_size);
        process->environment_size = starter->environment_size;
    }
    else
    {
        int res = environment_default(process->environment, sizeof(process->environment));
        KASSERT(res >= 0);
        process->environment_size = (uint16_t)res;
    }
    // Validated once on the way in and never edited: a stored environment is always valid.
    KASSERT(environment_validate(process->environment, process->environment_size) == 0);
}

static int process_load_for_slot_with_arguments(const char *filename, struct process **process, int process_slot, struct command_argument *root_argument, uint32_t promises,
                                                const struct process *starter, const struct process_spawn_options *options)
{
    int res = 0;
    struct task *task = 0;
    struct process *_process = NULL;

    if (process_slot < 0 || process_slot >= RORTHOX_MAX_PROCESSES)
    {
        res = -EINVARG;
        goto out;
    }

    if (process_get(process_slot) != 0)
    {
        res = -EISTKN;
        goto out;
    }

    _process = kzalloc(sizeof(struct process));
    if (!_process)
    {
        res = -ENOMEM;
        goto out;
    }

    process_init(_process);
    // The set is fixed before the program runs: it never starts with more than its starter.
    _process->promises = promises;
    process_set_cwd(_process, starter ? starter->cwd : "0:/");
    // Output and keys on the starter's console (console 1 without a starter)
    _process->console = starter ? starter->console : 0;
    process_set_environment(_process, starter, options);
    res = process_load_data(filename, _process, options != NULL);
    if (res < 0)
    {
        // A missing file is not news: bare program names try every search path.
        if (res != -ENOENT)
        {
            klog_warn("proc", "load refused %s (%d): %s", errname(res), res, filename);
        }
        goto out;
    }

    _process->stack = process_zalloc_user(USER_PROGRAM_STACK_SIZE);
    if (!_process->stack)
    {
        res = -ENOMEM;
        goto out;
    }

    strncpy(_process->filename, filename, sizeof(_process->filename));
    _process->filename[sizeof(_process->filename) - 1] = 0;
    process_cut_filename(_process->filename);
    _process->id = process_slot;

    // Create a task
    task = task_new(_process);
    if (IS_ERR(task))
    {
        res = PTR_ERR(task);
        goto out;
    }

    _process->task = task; // Main task of the processor

    res = process_map_memory(_process);
    if (res < 0)
    {
        goto out;
    }

    if (root_argument)
    {
        res = process_inject_arguments(_process, root_argument);
        if (res < 0)
        {
            goto out;
        }
    }

    // Publish only after all fallible setup succeeds (interrupts are disabled).
    _process->pid = process_alloc_pid();
    KASSERT(_process->pid > 0);
    _process->parent_pid = starter ? starter->pid : 0;
    // Only spawn's children leave an exit record for wait.
    _process->waitable = options != NULL;
    processes[process_slot] = _process;
    task_publish(_process->task);
    *process = _process;
    klog_info("proc", "pid %d start %s parent %d", _process->pid, _process->filename, _process->parent_pid);

out:
    if (res < 0)
    {
        process_discard(_process);
    }

    return res;
}

void process_set_cwd(struct process *process, const char *path)
{
    // chdir checks the same form and returns -EINVARG first: no program gets here with another.
    KASSERT(path_is_normal(path) && strnlen(path, sizeof(process->cwd)) < (int)sizeof(process->cwd));
    strncpy(process->cwd, path, sizeof(process->cwd));
}

int process_path_from_user(struct task *task, struct user_ptr user, char *out, uint32_t size)
{
    char path[RORTHOX_FS_PATH_MAX];
    if (!task || !task->process || !out || !size || size > sizeof(path))
    {
        return -EINVARG;
    }
    out[0] = 0;
    // Never more than the row allows, and the program's memory is read only here.
    int res = task_copy_path_from_user(task, user, path, size);
    if (res < 0)
    {
        return res;
    }
    return path_resolve(task->process->cwd, path, out, size);
}
