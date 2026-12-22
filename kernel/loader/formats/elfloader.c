#include "elfloader.h"
#include "fs/file.h"
#include "status.h"
#include <stdbool.h>
#include "memory/memory.h"
#include "memory/heap/kheap.h"
#include "string/string.h"
#include "memory/paging/paging.h"
#include "kernel.h"
#include "config.h"

static bool elf_valid_signature(const void *buffer)
{
    return memcmp((void *)buffer, ELFMAG, SELFMAG) == 0;
}

// A file this kernel can run: its own class and machine. Anything else is not a program here,
// so elf_load refuses it before it allocates the file buffer.
static bool elf_for_this_arch(const Elf_Ehdr *prefix)
{
    return prefix->e_ident[EI_CLASS] == ELF_CLASS && prefix->e_machine == ELF_MACHINE;
}

// The whole file, only while elf_load runs: freed once the segments are copied.
static void *elf_memory(struct elf_file *file)
{
    return file->elf_memory;
}

Elf_Ehdr *elf_header(struct elf_file *file)
{
    return file->header;
}

Elf_Phdr *elf_program_headers(struct elf_file *file)
{
    return file->phdrs;
}

Elf_Phdr *elf_program_header(struct elf_file *file, int index)
{
    return &file->phdrs[index];
}

// The program header table inside the file buffer, only while it is loaded and after
// elf_validate_loaded has checked that the table lies inside the file.
static Elf_Phdr *elf_file_phdrs(struct elf_file *file)
{
    Elf_Ehdr *header = file->elf_memory;
    return (Elf_Phdr *)((uint8_t *)file->elf_memory + header->e_phoff);
}

void *elf_phdr_segment_address(struct elf_file *file, Elf_Phdr *phdr)
{
    unsigned int index = phdr - elf_program_headers(file);
    return (uint8_t *)file->segment_memory[index] + (phdr->p_vaddr & (PAGING_PAGE_SIZE - 1));
}

void *elf_virtual_base(struct elf_file *file)
{
    return file->virtual_base_address;
}

void *elf_virtual_end(struct elf_file *file)
{
    return file->virtual_end_address;
}

void *elf_phys_base(struct elf_file *file)
{
    return file->physical_base_address;
}

void *elf_phys_end(struct elf_file *file)
{
    return file->physical_end_address;
}

static int elf_validate_loaded(struct elf_file *file)
{
    if (file->in_memory_size < SELFMAG || !elf_valid_signature(file->elf_memory))
    {
        return -EINFORMAT;
    }
    if (file->in_memory_size < sizeof(Elf_Ehdr))
    {
        return -EINVARG;
    }

    Elf_Ehdr *header = file->elf_memory;
    if (header->e_ident[EI_CLASS] != ELF_CLASS || header->e_ident[EI_DATA] != ELFDATA2LSB ||
        header->e_ident[EI_VERSION] != EV_CURRENT || header->e_version != EV_CURRENT ||
        header->e_machine != ELF_MACHINE || header->e_type != ET_EXEC ||
        header->e_ehsize != sizeof(Elf_Ehdr) || header->e_phentsize != sizeof(Elf_Phdr))
    {
        return -EINVARG;
    }
    if (!header->e_phnum || header->e_phoff < sizeof(Elf_Ehdr) ||
        header->e_phoff > file->in_memory_size ||
        header->e_phnum > (file->in_memory_size - header->e_phoff) / sizeof(Elf_Phdr))
    {
        return -EINVARG;
    }

    // Every field is compared in its own width (64 bits for ELF64) and in subtraction form, so no
    // sum can wrap past the file or the program window.
    uint32_t previous_end = RORTHOX_PROGRAM_VIRTUAL_ADDRESS;
    bool entry_found = false;
    Elf_Phdr *phdrs = elf_file_phdrs(file);
    for (int i = 0; i < header->e_phnum; i++)
    {
        Elf_Phdr *phdr = &phdrs[i];
        if (phdr->p_type == PT_INTERP || phdr->p_type == PT_DYNAMIC)
        {
            return -EINVARG;
        }
        if (phdr->p_type != PT_LOAD)
        {
            continue;
        }
        if (phdr->p_offset > file->in_memory_size ||
            phdr->p_filesz > file->in_memory_size - phdr->p_offset || phdr->p_filesz > phdr->p_memsz ||
            (phdr->p_vaddr & (PAGING_PAGE_SIZE - 1)) != (phdr->p_offset & (PAGING_PAGE_SIZE - 1)))
        {
            return -EINVARG;
        }
        if (phdr->p_align > 1 && ((phdr->p_align & (phdr->p_align - 1)) ||
            (phdr->p_vaddr % phdr->p_align) != (phdr->p_offset % phdr->p_align)))
        {
            return -EINVARG;
        }
        if (!phdr->p_memsz)
        {
            continue;
        }
        if (phdr->p_vaddr < RORTHOX_PROGRAM_VIRTUAL_ADDRESS ||
            phdr->p_vaddr >= RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT ||
            phdr->p_memsz > RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT - phdr->p_vaddr)
        {
            return -EINVARG;
        }

        // The segment lies in the program window now, so its addresses fit in 32 bits.
        uint32_t page_start = phdr->p_vaddr & ~(PAGING_PAGE_SIZE - 1);
        uint32_t end = phdr->p_vaddr + phdr->p_memsz;
        uint32_t page_end = (end + PAGING_PAGE_SIZE - 1) & ~(PAGING_PAGE_SIZE - 1);
        if (page_start < previous_end || page_end > RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT)
        {
            return -EINVARG;
        }
        previous_end = page_end;
        if ((phdr->p_flags & PF_X) && header->e_entry >= phdr->p_vaddr && header->e_entry < end)
        {
            entry_found = true;
        }
    }

    return entry_found ? RORTHOX_ALL_OK : -EINVARG;
}

static int elf_process_phdr_pt_load(struct elf_file *elf_file, Elf_Phdr *phdr)
{
    if (!phdr->p_memsz)
    {
        return 0;
    }

    // elf_validate_loaded put the segment in the program window, so these sizes fit in 32 bits.
    unsigned int index = phdr - elf_program_headers(elf_file);
    uint32_t page_offset = phdr->p_vaddr & (PAGING_PAGE_SIZE - 1);
    uint32_t size = (page_offset + phdr->p_memsz + PAGING_PAGE_SIZE - 1) & ~(PAGING_PAGE_SIZE - 1);
    void *memory = kzalloc(size);
    if (!memory)
    {
        return -ENOMEM;
    }
    elf_file->segment_memory[index] = memory;
    if (phdr->p_filesz)
    {
        memcpy((uint8_t *)memory + page_offset, (uint8_t *)elf_memory(elf_file) + phdr->p_offset, phdr->p_filesz);
    }

    if (elf_file->virtual_base_address >= (void *)(uintptr_t)phdr->p_vaddr || elf_file->virtual_base_address == 0x00)
    {
        elf_file->virtual_base_address = (void *)(uintptr_t)phdr->p_vaddr;

        elf_file->physical_base_address = (uint8_t *)memory + page_offset;
    }

    uintptr_t end_virtual_address = phdr->p_vaddr + phdr->p_memsz;
    if (elf_file->virtual_end_address <= (void *)(uintptr_t)end_virtual_address || elf_file->virtual_end_address == 0x00)
    {
        elf_file->virtual_end_address = (void *)(uintptr_t)end_virtual_address;
        elf_file->physical_end_address = (uint8_t *)memory + page_offset + phdr->p_memsz;
    }
    return 0;
}

static int elf_process_pheader(struct elf_file *elf_file, Elf_Phdr *phdr)
{
    int res = 0;
    switch (phdr->p_type)
    {
    case PT_LOAD:
        res = elf_process_phdr_pt_load(elf_file, phdr);
        break;
    default:
        // Other segment types (PT_NOTE, PT_GNU_STACK, ...) need nothing loaded.
        break;
    }

    return res;
}

static int elf_process_pheaders(struct elf_file *elf_file)
{
    int res = 0;
    Elf_Ehdr *header = elf_header(elf_file);
    for (int i = 0; i < header->e_phnum; i++)
    {
        Elf_Phdr *phdr = elf_program_header(elf_file, i);
        res = elf_process_pheader(elf_file, phdr);
        if (res < 0)
        {
            break;
        }
    }

    return res;
}

static int elf_process_loaded(struct elf_file *elf_file)
{
    int res = 0;
    res = elf_validate_loaded(elf_file);
    if (res < 0)
    {
        goto out;
    }

    // Keep the headers, so the file buffer can go once the segments are copied out. e_phnum is
    // bounded by the file size, which the validation checked.
    Elf_Ehdr *file_header = elf_file->elf_memory;
    uint32_t phdrs_size = file_header->e_phnum * sizeof(Elf_Phdr);
    elf_file->header = kmalloc(sizeof(Elf_Ehdr) + phdrs_size);
    if (!elf_file->header)
    {
        res = -ENOMEM;
        goto out;
    }
    memcpy(elf_file->header, file_header, sizeof(Elf_Ehdr));
    elf_file->phdrs = (Elf_Phdr *)(elf_file->header + 1);
    memcpy(elf_file->phdrs, elf_file_phdrs(elf_file), phdrs_size);

    Elf_Ehdr *header = elf_header(elf_file);
    elf_file->segment_memory = kzalloc(header->e_phnum * sizeof(void*));
    if (!elf_file->segment_memory)
    {
        res = -ENOMEM;
        goto out;
    }
    elf_file->segment_count = header->e_phnum;
    res = elf_process_pheaders(elf_file);
    if (res < 0)
    {
        goto out;
    }

    kfree(elf_file->elf_memory);
    elf_file->elf_memory = NULL;

out:
    return res;
}

// Reads exactly size bytes: the read's own error, or -EIO for a short read.
static int elf_read(void *buffer, uint32_t size, int fd)
{
    int res = fread(buffer, size, 1, fd);
    if (res < 0)
    {
        return res;
    }
    return res == 1 ? 0 : -EIO;
}

int elf_load(const char *filename, struct elf_file **file_out)
{
    int fd = 0;
    int res = 0;
    struct elf_file *elf_file = kzalloc(sizeof(struct elf_file));
    if (!elf_file)
    {
        res = -ENOMEM;
        goto out;
    }

    res = fopen_status(filename, "r");
    if (res <= 0)
    {
        // The open's own error: -ENOENT, -ENOTDIR, -EINVARG, -ENOMEM or a disk error. Never -EINFORMAT,
        // which only the checks below return: process_load_data tries a raw binary on that code.
        if (res == 0)
        {
            res = -EIO;
        }
        goto out;
    }

    fd = res;
    struct file_stat stat;
    res = fstat(fd, &stat);
    if (res < 0)
    {
        goto out;
    }

    // Classify before allocating the payload: raw files have their own size bound, and an ELF file
    // of another class or machine is refused here. A file too short to name its class and machine
    // is read whole and refused by elf_validate_loaded.
    Elf_Ehdr prefix;
    if (stat.filesize < SELFMAG)
    {
        res = -EINFORMAT;
        goto out;
    }

    res = elf_read(&prefix, SELFMAG, fd);
    if (res < 0)
    {
        goto out;
    }
    if (!elf_valid_signature(&prefix))
    {
        res = -EINFORMAT;
        goto out;
    }

    uint32_t prefix_size = SELFMAG;
    if (stat.filesize >= ELF_IDENT_PREFIX_SIZE)
    {
        res = elf_read((uint8_t *)&prefix + SELFMAG, ELF_IDENT_PREFIX_SIZE - SELFMAG, fd);
        if (res < 0)
        {
            goto out;
        }
        if (!elf_for_this_arch(&prefix))
        {
            res = -EINFORMAT;
            goto out;
        }
        prefix_size = ELF_IDENT_PREFIX_SIZE;
    }

    if (stat.filesize > ELF_FILE_LIMIT_BYTES)
    {
        res = -ENOMEM;
        goto out;
    }

    elf_file->in_memory_size = stat.filesize;
    elf_file->elf_memory = kzalloc(stat.filesize);
    if (!elf_file->elf_memory)
    {
        res = -ENOMEM;
        goto out;
    }

    memcpy(elf_file->elf_memory, &prefix, prefix_size);
    if (stat.filesize > prefix_size)
    {
        res = elf_read((uint8_t *)elf_file->elf_memory + prefix_size, stat.filesize - prefix_size, fd);
        if (res < 0)
        {
            goto out;
        }
    }

    res = elf_process_loaded(elf_file);
    if (res < 0)
    {
        goto out;
    }

    *file_out = elf_file;

out:
    fclose(fd);
    if (res < 0)
    {
        elf_close(elf_file);
    }
    return res;
}

void elf_close(struct elf_file *file)
{
    if (!file)
    {
        return;
    }

    for (unsigned int i = 0; i < file->segment_count; i++)
    {
        kfree(file->segment_memory[i]);
    }
    kfree(file->segment_memory);
    kfree(file->header);
    kfree(file->elf_memory);
    kfree(file);
}
