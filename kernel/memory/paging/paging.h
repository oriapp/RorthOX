#ifndef PAGING_H
#define PAGING_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAGING_PAGE_SIZE_FLAG 0b10000000  // PS - Large page in a directory entry
#define PAGING_CACHE_DISABLED 0b00010000  // C - Cache Disables
#define PAGING_WRITE_THROUGH 0b00001000   // W - Write Through
#define PAGING_ACCESS_FROM_ALL 0b00000100 // U - User/Supervisor
#define PAGING_IS_WRITEABLE 0b00000010    // R/W - Read/Write
#define PAGING_IS_PRESENT 0b00000001      // P - Present
// AVL bit 9 of a directory entry (ignored by the MMU): the page table belongs to this directory.
#define PAGING_PRIVATE_TABLE 0x200

#define PAGING_TOTAL_ENTRIES_PER_TABLE 1024
#define PAGING_PAGE_SIZE 4096

// paging_new_4gb builds the kernel chunk once at boot: a directory and 1024 page tables that map
// all 4 GiB to themselves except page zero (not present; its PDE stays present for the rest of
// the first 4 MiB). The kernel chunk lives for the whole boot. Software never writes its directory
// or tables after that (paging_set and paging_map_range refuse it); only the MMU sets the accessed
// and dirty bits (5, 6), from any CR3, so compare entries with those masked.
// paging_new_directory gives a task a directory of its own whose PDEs are a copy of the kernel's
// and point at its tables (shared, read only). The copy is a snapshot: a kernel PDE changed once
// the first task directory exists would not reach it. Before the first leaf write under a PDE,
// the task gets a private copy of that one table, marked with PAGING_PRIVATE_TABLE;
// paging_free_4gb frees only those. Free only after leaving its CR3.
struct paging_4gb_chunk
{
    uint32_t *directory_entry;
};

struct paging_4gb_chunk *paging_new_4gb(uint8_t flags);
struct paging_4gb_chunk *paging_new_directory(const struct paging_4gb_chunk *kernel);
void paging_switch(struct paging_4gb_chunk *directory);
void enable_paging(void);

// Mutate inactive task directories only, with IF=0 and kernel CR3 loaded.
// Reloading task CR3 invalidates translations before return; no global pages,
// CR4.PGE stays 0. paging_set refuses the currently loaded directory.
// paging_set and paging_map_range refuse (-EINVARG, nothing written) a NULL,
// loaded or kernel directory, an unaligned address, a present value at virtual 0, and a
// leaf under a not-present or 4 MiB PDE, whatever the new PTE value. A present
// user leaf sets U in its PDE; no call clears it. paging_map_range checks the
// whole range (every PDE it touches, negative counts, wrap of virt or phys)
// before its first leaf write, so a failure changes no translation; count 0 with valid
// arguments writes nothing and returns 0. Both may need a private table copy:
// if that allocation fails they return -ENOMEM and no translation has changed
// (tables already copied hold the same entries). That holds only while nothing
// else changes the directory meanwhile: IF=0, one CPU, directory not loaded.
int paging_set(uint32_t *directory, void *virt, uint32_t val);
// True when every PDE under [virt, end) already holds a private table, so a
// mapping there allocates nothing.
bool paging_range_is_private(struct paging_4gb_chunk *chunk, void *virt, void *end);
bool paging_is_aligned(void *addr);

uint32_t *paging_4gb_chunk_get_directory(struct paging_4gb_chunk *chunk);
void paging_free_4gb(struct paging_4gb_chunk *chunk);

int paging_map_to(struct paging_4gb_chunk *directory, void *virt, void *phys, void *phys_end, int flags);
int paging_map_range(struct paging_4gb_chunk *directory, void *virt, void *phys, int count, int flags);
int paging_map(struct paging_4gb_chunk *direcotry, void *virt, void *phys, int flags);
void *paging_align_to_lower_page(void *addr);
void *paging_align_address(void *ptr);
void *paging_get_physical_address(uint32_t *directory, void *virt);
int paging_user_translate(uint32_t *directory, uint32_t address, int write, void **physical);
uint32_t paging_get(uint32_t *direcotry, void *virt);

#ifdef __cplusplus
}
#endif

#endif // !PAGING_H