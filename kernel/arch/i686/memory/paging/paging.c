#include "paging.h"
#include "memory/heap/kheap.h"
#include "memory/memory.h"
#include "include/kernel/assert.h"
#include "status.h"
void paging_load_directory(uint32_t *directory);

static uint32_t *current_directory = 0;
// The kernel chunk's directory: task directories copy its PDEs, so no mapping may change it.
static const uint32_t *kernel_directory = 0;
struct paging_4gb_chunk *paging_new_4gb(uint8_t flags)
{
    uint32_t *directory = kzalloc(sizeof(uint32_t) * PAGING_TOTAL_ENTRIES_PER_TABLE);
    if (!directory)
    {
        return NULL;
    }

    int total_tables = 0;
    uint32_t offset = 0;
    for (int i = 0; i < PAGING_TOTAL_ENTRIES_PER_TABLE; i++)
    {
        uint32_t *entry = kzalloc(sizeof(uint32_t) * PAGING_TOTAL_ENTRIES_PER_TABLE);
        if (!entry)
        {
            goto out;
        }

        for (int b = 0; b < PAGING_TOTAL_ENTRIES_PER_TABLE; b++)
        {
            entry[b] = (offset + ((uint32_t)b * PAGING_PAGE_SIZE)) | flags;
        }
        offset += (PAGING_TOTAL_ENTRIES_PER_TABLE * PAGING_PAGE_SIZE);
        directory[i] = (uint32_t)entry | flags | PAGING_IS_WRITEABLE;
        total_tables++;
    }

    // Page zero is not present in any directory, so a NULL access faults (#PF, CR2 = 0)
    // instead of reading the real-mode interrupt table. The rest of the first 4 MiB stays
    // mapped, so PDE 0 stays present.
    uint32_t *first_table = (uint32_t *)(directory[0] & 0xFFFFF000);
    first_table[0] = 0;

    struct paging_4gb_chunk *chunk_4gb = kzalloc(sizeof(struct paging_4gb_chunk));
    if (!chunk_4gb)
    {
        goto out;
    }

    chunk_4gb->directory_entry = directory;
    kernel_directory = directory;
    return chunk_4gb;

out:
    for (int i = 0; i < total_tables; i++)
    {
        uint32_t *table = (uint32_t *)(directory[i] & 0xfffff000);
        kfree(table);
    }
    kfree(directory);
    return NULL;
}

// A task directory: the kernel's 1024 PDEs, all pointing at the kernel's tables. A kernel PDE
// marked private would make paging_free_4gb free a table every directory shares.
struct paging_4gb_chunk *paging_new_directory(const struct paging_4gb_chunk *kernel)
{
    uint32_t *directory = kmalloc(sizeof(uint32_t) * PAGING_TOTAL_ENTRIES_PER_TABLE);
    if (!directory)
    {
        return NULL;
    }

    // CR3 and a PDE hold bits 31:12 of the address only.
    KASSERT(paging_is_aligned(directory));
    for (int i = 0; i < PAGING_TOTAL_ENTRIES_PER_TABLE; i++)
    {
        KASSERT(!(kernel->directory_entry[i] & PAGING_PRIVATE_TABLE));
        directory[i] = kernel->directory_entry[i];
    }

    struct paging_4gb_chunk *chunk = kzalloc(sizeof(struct paging_4gb_chunk));
    if (!chunk)
    {
        kfree(directory);
        return NULL;
    }

    chunk->directory_entry = directory;
    return chunk;
}

void paging_switch(struct paging_4gb_chunk *directory)
{
    paging_load_directory(directory->directory_entry);
    current_directory = directory->directory_entry;
}

void paging_free_4gb(struct paging_4gb_chunk *chunk)
{
    for (int i = 0; i < PAGING_TOTAL_ENTRIES_PER_TABLE; i++)
    {
        // Shared tables are the kernel's.
        uint32_t entry = chunk->directory_entry[i];
        if (entry & PAGING_PRIVATE_TABLE)
        {
            kfree((uint32_t *)(entry & 0xFFFFF000));
        }
    }

    kfree(chunk->directory_entry);
    kfree(chunk);
}

uint32_t *paging_4gb_chunk_get_directory(struct paging_4gb_chunk *chunk)
{
    return chunk->directory_entry;
}

bool paging_is_aligned(void *addr)
{
    return ((uint32_t)addr % PAGING_PAGE_SIZE) == 0;
}

static int paging_get_indexes(void *virtual_address, uint32_t *directory_index_out, uint32_t *table_index_out)
{
    int res = 0;
    if (!paging_is_aligned(virtual_address))
    {
        res = -EINVARG;
        goto out;
    }

    // Calculate directory index
    *directory_index_out = ((uint32_t)virtual_address / (PAGING_TOTAL_ENTRIES_PER_TABLE * PAGING_PAGE_SIZE));
    *table_index_out = ((uint32_t)virtual_address % (PAGING_TOTAL_ENTRIES_PER_TABLE * PAGING_PAGE_SIZE) / PAGING_PAGE_SIZE);
out:
    return res;
}

void *paging_align_address(void *ptr)
{
    if ((uint32_t)ptr % PAGING_PAGE_SIZE)
    {
        return (void *)((uint32_t)ptr + PAGING_PAGE_SIZE - ((uint32_t)ptr % PAGING_PAGE_SIZE));
    }

    return ptr;
}

void *paging_align_to_lower_page(void *addr)
{
    uint32_t _addr = (uint32_t)addr;
    _addr -= (_addr % PAGING_PAGE_SIZE);
    return (void *)_addr;
}

// A leaf may only be written in an inactive directory, through a present PDE that points to a
// 4 KiB page table (PS clear). Checked before the table address is followed, whatever the new
// PTE value is: a missing or 4 MiB PDE holds no table address to write through. Page zero may
// only be written not present: it stays unmapped (see paging_new_4gb).
static int paging_check_leaf(uint32_t *directory, uint32_t virt, uint32_t val)
{
    if (!directory || directory == current_directory || directory == kernel_directory || (virt % PAGING_PAGE_SIZE))
    {
        return -EINVARG;
    }

    if (virt == 0 && (val & PAGING_IS_PRESENT))
    {
        return -EINVARG;
    }

    uint32_t entry = directory[virt >> 22];
    if (!(entry & PAGING_IS_PRESENT) || (entry & PAGING_PAGE_SIZE_FLAG))
    {
        return -EINVARG;
    }

    return 0;
}

// Gives the directory its own copy of the table under PDE index, unless it has one already. The
// copy holds the same entries, so no translation changes either way.
static int paging_private_table(uint32_t *directory, uint32_t index)
{
    uint32_t entry = directory[index];
    if (entry & PAGING_PRIVATE_TABLE)
    {
        return 0;
    }

    uint32_t *table = kmalloc(PAGING_PAGE_SIZE);
    if (!table)
    {
        return -ENOMEM;
    }

    KASSERT(paging_is_aligned(table));
    memcpy(table, (uint32_t *)(entry & 0xFFFFF000), PAGING_PAGE_SIZE);
    directory[index] = (uint32_t)table | (entry & 0xFFF) | PAGING_PRIVATE_TABLE;
    return 0;
}

bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end)
{
    for (uint32_t v = (uint32_t)virt; v < (uint32_t)end; v += PAGING_PAGE_SIZE)
    {
        if (!(chunk->directory_entry[v >> 22] & PAGING_PRIVATE_TABLE))
        {
            return false;
        }
    }

    return true;
}

// Writes a leaf that paging_check_leaf accepted into a private table; cannot fail.
static void paging_write_leaf(uint32_t *directory, uint32_t virt, uint32_t val)
{
    KASSERT(directory[virt >> 22] & PAGING_PRIVATE_TABLE);
    uint32_t user = PAGING_IS_PRESENT | PAGING_ACCESS_FROM_ALL;
    if ((val & user) == user)
    {
        // Effective user access still requires U in the individual leaf. Never demoted here:
        // other user leaves may share the PDE.
        directory[virt >> 22] |= PAGING_ACCESS_FROM_ALL;
    }

    uint32_t *table = (uint32_t *)(directory[virt >> 22] & 0xFFFFF000);
    table[(virt >> 12) & 0x3FF] = val;
}

int paging_map(struct paging_4gb_chunk *directory, void *virt, void *phys, int flags)
{
    return paging_map_range(directory, virt, phys, 1, flags);
}

// Every leaf and the address arithmetic are checked before the first write, and the tables the
// range needs are made private before any leaf is written, so a failure changes no translation.
// This holds only because nothing else touches the directory between the check and the writes:
// IF=0, one CPU, and the directory is not loaded.
int paging_map_range(struct paging_4gb_chunk *directory, void *virt, void *phys, int count, int flags)
{
    uint32_t v = (uint32_t)virt;
    uint32_t p = (uint32_t)phys;
    if (!directory || !directory->directory_entry || directory->directory_entry == current_directory ||
        directory->directory_entry == kernel_directory)
    {
        return -EINVARG;
    }

    // Flags above bit 11 would land in the frame address.
    if (count < 0 || (v % PAGING_PAGE_SIZE) || (p % PAGING_PAGE_SIZE) || ((uint32_t)flags & 0xFFFFF000))
    {
        return -EINVARG;
    }

    // An empty range maps nothing.
    if (count == 0)
    {
        return 0;
    }

    // The last page must not wrap past 0xFFFFF000 in either address space.
    uint32_t last = (uint32_t)count - 1;
    if (last > ((0xFFFFF000 - v) / PAGING_PAGE_SIZE) || last > ((0xFFFFF000 - p) / PAGING_PAGE_SIZE))
    {
        return -EINVARG;
    }

    uint32_t *entries = directory->directory_entry;
    for (uint32_t i = 0; i <= last; i++)
    {
        int res = paging_check_leaf(entries, v + i * PAGING_PAGE_SIZE, (p + i * PAGING_PAGE_SIZE) | (uint32_t)flags);
        if (res < 0)
        {
            return res;
        }
    }

    for (uint32_t index = v >> 22; index <= (v + last * PAGING_PAGE_SIZE) >> 22; index++)
    {
        int res = paging_private_table(entries, index);
        if (res < 0)
        {
            return res;
        }
    }

    for (uint32_t i = 0; i <= last; i++)
    {
        paging_write_leaf(entries, v + i * PAGING_PAGE_SIZE, (p + i * PAGING_PAGE_SIZE) | (uint32_t)flags);
    }

    return 0;
}

int paging_map_to(struct paging_4gb_chunk *directory, void *virt, void *phys, void *phys_end, int flags)
{
    int res = 0;
    if ((uint32_t)virt % PAGING_PAGE_SIZE)
    {
        res = -EINVARG;
        goto out;
    }

    if ((uint32_t)phys % PAGING_PAGE_SIZE)
    {
        res = -EINVARG;
        goto out;
    }

    if ((uint32_t)phys_end % PAGING_PAGE_SIZE)
    {
        res = -EINVARG;
        goto out;
    }

    if ((uint32_t)phys_end < (uint32_t)phys)
    {
        res = -EINVARG;
        goto out;
    }

    uint32_t total_bytes = (uint32_t)phys_end - (uint32_t)phys;
    int total_pages = total_bytes / PAGING_PAGE_SIZE;
    res = paging_map_range(directory, virt, phys, total_pages, flags);

out:
    return res;
}

int paging_set(uint32_t *directory, void *virt, uint32_t val)
{
    int res = paging_check_leaf(directory, (uint32_t)virt, val);
    if (res < 0)
    {
        return res;
    }

    res = paging_private_table(directory, (uint32_t)virt >> 22);
    if (res < 0)
    {
        return res;
    }

    paging_write_leaf(directory, (uint32_t)virt, val);
    return 0;
}

// Unchecked translation: not a user-pointer validation or copy path.
void *paging_get_physical_address(uint32_t *directory, void *virt)
{
    void *virt_addr_new = (void *)paging_align_to_lower_page(virt);
    void *difference = (void *)((uint32_t)virt - (uint32_t)virt_addr_new);
    return (void *)((paging_get(directory, virt_addr_new) & 0xFFFFF000) + (uint32_t)difference);
}

int paging_user_translate(uint32_t *directory, uint32_t address, int write, void **physical)
{
    if (!directory || !physical)
    {
        return -EINVARG;
    }

    // Both levels must permit user access; only 4 KiB page tables are supported.
    uint32_t required = PAGING_IS_PRESENT | PAGING_ACCESS_FROM_ALL;
    if (write)
    {
        required |= PAGING_IS_WRITEABLE;
    }
    uint32_t entry = directory[address >> 22];
    if ((entry & required) != required || (entry & PAGING_PAGE_SIZE_FLAG))
    {
        return -EINVARG;
    }

    uint32_t *table = (uint32_t *)(entry & 0xFFFFF000);
    entry = table[(address >> 12) & 0x3FF];
    if ((entry & required) != required)
    {
        return -EINVARG;
    }

    *physical = (void *)((entry & 0xFFFFF000) | (address & (PAGING_PAGE_SIZE - 1)));
    return 0;
}

uint32_t paging_get(uint32_t *directory, void *virt)
{
    uint32_t directory_index = 0;
    uint32_t table_index = 0;
    paging_get_indexes(virt, &directory_index, &table_index);

    uint32_t entry = directory[directory_index];
    uint32_t *table = (uint32_t *)(entry & 0xFFFFF000);
    return table[table_index];
}

/*
Resources:
    https://wiki.osdev.org/Paging
    https://wiki.osdev.org/Setting_Up_Paging
    https://wiki.osdev.org/Page_Tables
    https://wiki.osdev.org/Identity_Paging

    https://wiki.osdev.org/Setting_Up_Paging_With_PAE
*/