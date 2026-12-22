/*
 * Fuzz target for the ELF loader (scripts/fuzz.sh, docs/development.md). The input is the file
 * 0:/fuzz.elf, served by a one-file stand-in of the file layer in the style of
 * scripts/tests/host/process-host.c (that one needs the task and process code to link, which the
 * fuzz binary doesn't); elf_load() and elf_close() are the real kernel/loader/formats/elfloader.c.
 *
 * Checked on top of what the sanitizers report (the kernel heap stand-in poisons everything but the
 * live blocks, so an overflow of a loader buffer is a report): a refused file gives an error, leaves
 * the caller's pointer alone, closes the file and leaves nothing allocated. An accepted file has
 * only segments with p_filesz <= p_memsz inside [RORTHOX_PROGRAM_VIRTUAL_ADDRESS,
 * RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT), in pages of their own in ascending order, each backed by one block of
 * whole pages that holds the file's bytes at the page offset and zeroes everywhere else, and an entry point
 * inside an executable segment; elf_close() leaves nothing allocated and nothing double-freed.
 * In the replay, a file whose name starts with accept- has to be accepted and one with refuse- refused.
 * Built as target elf64 (scripts/fuzz.sh), the same harness takes the x86-64 class rule and ELF64 files.
 */
#include "host.h"
#include "kalloc.h"
#include "config.h"
#include "status.h"
#include "string/string.h"
#include "memory/memory.h"
#include "fs/file.h"
#include "loader/formats/elfloader.h"

void abort(void) __attribute__((noreturn));

#define MAX_INPUT (1024 * 1024)
#define LOW ((uint32_t)RORTHOX_PROGRAM_VIRTUAL_ADDRESS)
#define HIGH ((uint32_t)RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT)
#define FD 3

// The file layer: one file, the input, readable through descriptor 3.
static const unsigned char *served;
static uint32_t served_size, position;
static int open_files;

int fopen_status(const char *filename, const char *mode_str)
{
    if (strncmp(filename, "0:/fuzz.elf", 12) != 0)
    {
        return -ENOENT;
    }
    open_files++;
    position = 0;
    return FD;
}

int fstat(int fd, struct file_stat *stat)
{
    if (fd != FD || open_files <= 0)
    {
        return -EIO;
    }
    stat->filesize = served_size;
    stat->flags = 0;
    return 0;
}

// Like the real one: nmemb items, or 0 when the file has fewer.
int fread(void *ptr, uint32_t size, uint32_t nmemb, int fd)
{
    if (fd != FD || open_files <= 0)
    {
        return -EIO;
    }
    if (!size || nmemb > (served_size - position) / size)
    {
        return 0;
    }
    memcpy(ptr, (void *)(served + position), size * nmemb);
    position += size * nmemb;
    return nmemb;
}

int fclose(int fd)
{
    if (fd != FD || open_files <= 0)
    {
        return -EIO;
    }
    open_files--;
    return 0;
}

static void broken(const char *what)
{
    printf("fuzz elf: %s\n", what);
    fflush(0);
    abort();
}

// Set by scripts/fuzz/replay.c to the path of the file it feeds in; null under libFuzzer. A file
// named accept-* has to be accepted, one named refuse-* has to be refused.
extern const char *fuzz_case_name __attribute__((weak));

// 1 = must be accepted, -1 = must be refused, 0 = either.
static int expected_result(void)
{
    const char *name = &fuzz_case_name ? fuzz_case_name : 0;
    if (!name)
    {
        return 0;
    }
    for (const char *p = name; *p; p++)
    {
        if (*p == '/')
        {
            name = p + 1;
        }
    }
    if (strncmp(name, "accept-", 7) == 0)
    {
        return 1;
    }
    return strncmp(name, "refuse-", 7) == 0 ? -1 : 0;
}

// What the loader promises for an accepted file, from the input bytes: every segment is in the
// window, in pages of its own above the one before, backed by a block of whole pages that holds the
// file's bytes at the page offset and zeroes everywhere else, and the entry point is in an executable one.
static void check_accepted(struct elf_file *file)
{
    Elf_Ehdr *header = elf_header(file);
    int loads = 0, entry_in_code = 0;
    uint32_t previous_end = LOW;
    for (int i = 0; i < header->e_phnum; i++)
    {
        Elf_Phdr *phdr = elf_program_header(file, i);
        if (phdr->p_type != PT_LOAD || !phdr->p_memsz)
        {
            continue;
        }
        if (phdr->p_vaddr < LOW || phdr->p_vaddr >= HIGH || phdr->p_memsz > HIGH - phdr->p_vaddr)
        {
            broken("a segment is outside the program window");
        }
        if (phdr->p_filesz > phdr->p_memsz || phdr->p_offset > served_size || phdr->p_filesz > served_size - phdr->p_offset)
        {
            broken("a segment has more bytes in the file than in memory, or past the end of the file");
        }
        uint32_t page_offset = phdr->p_vaddr % 4096;
        uint32_t page_start = phdr->p_vaddr - page_offset;
        uint32_t block = (page_offset + phdr->p_memsz + 4095) & ~4095u;
        if (page_start < previous_end)
        {
            broken("two segments share a page or are out of order");
        }
        previous_end = page_start + block;
        if ((phdr->p_flags & PF_X) && header->e_entry >= phdr->p_vaddr && header->e_entry - phdr->p_vaddr < phdr->p_memsz)
        {
            entry_in_code = 1;
        }
        const unsigned char *memory = file->segment_memory[i];
        if (!memory || !kalloc_is_live(memory) || kalloc_size(memory) != (long)block)
        {
            broken("a loaded segment has no backing memory of whole pages");
        }
        for (uint32_t k = 0; k < block; k++)
        {
            int in_file = k >= page_offset && k - page_offset < phdr->p_filesz;
            if (memory[k] != (in_file ? served[phdr->p_offset + k - page_offset] : 0))
            {
                broken("a loaded segment differs from the file, or its tail is not zero");
            }
        }
        loads++;
    }
    if (!loads || !entry_in_code)
    {
        broken("an accepted file has no segment, or its entry point is not in an executable one");
    }
    if ((uint32_t)(uintptr_t)elf_virtual_base(file) < LOW || (uint32_t)(uintptr_t)elf_virtual_end(file) > HIGH ||
        elf_virtual_base(file) >= elf_virtual_end(file))
    {
        broken("the loaded range is empty or outside the program window");
    }
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    static struct elf_file *const untouched = (struct elf_file *)0x1234;
    if (size > MAX_INPUT)
    {
        size = MAX_INPUT;
    }
    kalloc_init();
    served = data;
    served_size = (uint32_t)size;
    open_files = 0;
    struct elf_file *file = untouched;
    int res = elf_load("0:/fuzz.elf", &file);
    int expected = expected_result();
    if ((res < 0 && expected > 0) || (res >= 0 && expected < 0))
    {
        broken(expected > 0 ? "a file that has to be accepted was refused" : "a file that has to be refused was accepted");
    }
    if (res < 0)
    {
        if (file != untouched)
        {
            broken("a refused file changed the caller's pointer");
        }
    }
    else
    {
        if (file == untouched || res != 0)
        {
            broken("an accepted file gave no object");
        }
        check_accepted(file);
        elf_close(file);
    }
    if (open_files != 0)
    {
        broken("the file is still open");
    }
    if (kalloc_live() != 0)
    {
        broken("allocations left behind");
    }
    if (kalloc_bad_frees() || kalloc_poison_errors())
    {
        broken("a free of a bad pointer or a write to freed memory");
    }
    return 0;
}
