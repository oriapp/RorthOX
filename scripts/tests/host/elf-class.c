/*
 * Host check of the ELF class rule (scripts/tests/elf-class.sh): the loader takes the build's own
 * class and machine (Elf_Ehdr, ELF_CLASS, ELF_MACHINE of <asm/elf.h>) and refuses every other with
 * -EINFORMAT before it allocates the file buffer, whatever its size, and never runs it as a flat
 * binary. A 64-bit address, offset or size that is valid only after cutting it to 32 bits is refused. The script builds this
 * file with the i686 class rule and with the x86-64 <asm/elf.h> forced in front of every source
 * (the loader's only arch-specific input), so each class is tested on both sides. The files are
 * made here from the structs of elf.h. Each case runs in its own process.
 */
#include "host.h"
#include "kalloc.h"
#include "process-host.h"
#include "config.h"
#include "kernel.h"
#include "status.h"
#include "string/string.h"
#include "memory/memory.h"
#include "fs/file.h"
#include "loader/formats/elfloader.h"
#include "task/process.c"

#define DATA 0x100
#define SIZE (DATA + 64)
#define ENTRY (RORTHOX_PROGRAM_VIRTUAL_ADDRESS + DATA)
#define OTHER_CLASS (ELF_CLASS == ELFCLASS32 ? ELFCLASS64 : ELFCLASS32)
#define OTHER_MACHINE (ELF_MACHINE == EM_386 ? EM_X86_64 : EM_386)

static unsigned char file[SIZE];

// The same fields in both classes: a macro fills either struct pair.
#define FILL(h, p, machine)              \
    do                                   \
    {                                    \
        (h)->e_type = ET_EXEC;           \
        (h)->e_machine = (machine);      \
        (h)->e_version = EV_CURRENT;     \
        (h)->e_entry = ENTRY;            \
        (h)->e_phoff = sizeof(*(h));     \
        (h)->e_ehsize = sizeof(*(h));    \
        (h)->e_phentsize = sizeof(*(p)); \
        (h)->e_phnum = 1;                \
        (p)->p_type = PT_LOAD;           \
        (p)->p_flags = PF_R | PF_X;      \
        (p)->p_offset = DATA;            \
        (p)->p_vaddr = ENTRY;            \
        (p)->p_filesz = 64;              \
        (p)->p_memsz = 64;               \
        (p)->p_align = 1;                \
    } while (0)

// One loadable, executable segment at ENTRY, in the class `class` (ELFCLASS32 or ELFCLASS64).
static void make(int class, int machine)
{
    memset(file, 0, sizeof(file));
    memset(file + DATA, 0x90, 64);
    if (class == ELFCLASS64)
    {
        struct elf64_ehdr *h = (struct elf64_ehdr *)file;
        struct elf64_phdr *p = (struct elf64_phdr *)(h + 1);
        FILL(h, p, machine);
    }
    else
    {
        struct elf32_ehdr *h = (struct elf32_ehdr *)file;
        struct elf32_phdr *p = (struct elf32_phdr *)(h + 1);
        FILL(h, p, machine);
    }
    memcpy(file, ELFMAG, SELFMAG);
    file[EI_CLASS] = class;
    file[EI_DATA] = ELFDATA2LSB;
    file[EI_VERSION] = EV_CURRENT;
}

// The file as it is now, loaded: refused with `want` and nothing left behind (including by
// process_load_data, which must not run it as a flat binary). With `buffer_fails` the file
// buffer's allocation (the second) fails: a refusal before it is still `want`, not -ENOMEM.
// fstat reports `size` (the first SIZE bytes are served).
static int refused(const char *what, int want, int buffer_fails, uint32_t size)
{
    static struct process process;
    host_file_serve(file, SIZE);
    host_file_size(size);
    struct elf_file *out = 0;
    if (buffer_fails)
    {
        kalloc_fail_at(kalloc_calls() + 2);
    }
    int res = elf_load("0:/x.elf", &out);
    if (buffer_fails)
    {
        kalloc_fail_at(kalloc_calls() + 2);
    }
    int loaded = process_load_data("0:/x.elf", &process, 0);
    if (res != want || loaded != want || out || process.ptr || process.elf_file || kalloc_live() != 0 ||
        host_open_files != 0)
    {
        printf("%s: elf_load %d, process_load_data %d (want %d), %d allocations left\n", what, res, loaded, want,
               kalloc_live());
        return 1;
    }
    return 0;
}

static int accepted(const char *what)
{
    host_file_serve(file, SIZE);
    struct elf_file *out = 0;
    int res = elf_load("0:/x.elf", &out);
    if (res != 0 || !out || elf_header(out)->e_entry != ENTRY)
    {
        printf("%s: elf_load %d\n", what, res);
        return 1;
    }
    elf_close(out);
    return kalloc_live() == 0 ? 0 : (printf("%s: elf_close left allocations\n", what), 1);
}

enum
{
    OWN,
    OTHER_CLASS_AND_MACHINE,
    OTHER_CLASS_ONLY,
    OTHER_MACHINE_ONLY,
    OTHER_CLASS_OVER_LIMIT,
    ENTRY_ABOVE_32_BITS,
    SEGMENT_ABOVE_32_BITS,
    SEGMENT_HIGH_HALF,
    PHOFF_ABOVE_32_BITS,
    OFFSET_ABOVE_32_BITS,
    FILESZ_ABOVE_32_BITS,
    MEMSZ_ABOVE_32_BITS,
    ALIGN_ABOVE_32_BITS,
    CASE_COUNT
};

static const char *const names[] = {"own class and machine", "other class and machine", "other class, own machine",
                                    "own class, other machine", "other class, over the file limit",
                                    "entry above 32 bits", "segment above 32 bits", "segment in the high half",
                                    "e_phoff above 32 bits", "p_offset above 32 bits", "p_filesz above 32 bits",
                                    "p_memsz above 32 bits", "p_align above 32 bits"};

static int run_case(int which)
{
    const char *what = names[which];
    Elf_Ehdr *h = (Elf_Ehdr *)file;
    Elf_Phdr *p = (Elf_Phdr *)(h + 1);
    kalloc_init();
    host_reset();
    make(ELF_CLASS, ELF_MACHINE);
    switch (which)
    {
    case OWN:
        return accepted(what);
    case OTHER_CLASS_AND_MACHINE:
        make(OTHER_CLASS, OTHER_MACHINE);
        return refused(what, -EINFORMAT, 1, SIZE);
    case OTHER_CLASS_ONLY:
        make(OTHER_CLASS, ELF_MACHINE);
        return refused(what, -EINFORMAT, 1, SIZE);
    case OTHER_MACHINE_ONLY:
        make(ELF_CLASS, OTHER_MACHINE);
        return refused(what, -EINFORMAT, 1, SIZE);
    case OTHER_CLASS_OVER_LIMIT:
        // Above both the ELF file limit and the raw window: the class decides, not the size.
        make(OTHER_CLASS, ELF_MACHINE);
        return refused(what, -EINFORMAT, 1, (uint32_t)ELF_FILE_LIMIT_BYTES + 1);
    }
    // 64-bit fields (ELF64 only): each check sees the whole value, not its low half.
    if (sizeof(h->e_entry) < 8)
    {
        return 0;
    }
    switch (which)
    {
    case ENTRY_ABOVE_32_BITS:
        h->e_entry |= 1ull << 32;
        break;
    case SEGMENT_ABOVE_32_BITS:
        p->p_vaddr |= 1ull << 32;
        break;
    case SEGMENT_HIGH_HALF:
        p->p_vaddr = 0xFFFFFFFF80000000ull + DATA;
        h->e_entry = p->p_vaddr;
        break;
    case PHOFF_ABOVE_32_BITS:
        h->e_phoff |= 1ull << 32;
        break;
    case OFFSET_ABOVE_32_BITS:
        p->p_offset |= 1ull << 32;
        break;
    case FILESZ_ABOVE_32_BITS:
        p->p_filesz |= 1ull << 32;
        break;
    case MEMSZ_ABOVE_32_BITS:
        p->p_memsz |= 1ull << 32;
        break;
    case ALIGN_ABOVE_32_BITS:
        p->p_align |= 1ull << 32;
        break;
    }
    return refused(what, -EINVARG, 0, SIZE);
}

int main(void)
{
    int failures = 0;
    for (int which = 0; which < CASE_COUNT; which++)
    {
        fflush(NULL);
        pid_t pid = fork();
        if (pid == 0)
        {
            int rc = run_case(which);
            fflush(NULL);
            _exit(rc);
        }
        int status;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("%s: failed\n", names[which]);
            failures++;
        }
    }
    printf("elf-class host check: %d of %d cases failed\n", failures, CASE_COUNT);
    return failures ? 1 : 0;
}
