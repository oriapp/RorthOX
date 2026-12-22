/*
 * Host check of elf_load() in kernel/loader/formats/elfloader.c and of the load path of the real
 * kernel/task/process.c (scripts/tests/elf-unwind.sh).
 *
 * Builds the real elfloader.c and process.c (included here, so that the static process_load_data()
 * can be called) with the host C compiler. The file layer and paging are the stand-ins of
 * scripts/tests/host/process-host.c (one file served from memory, any call can fail); the heap is
 * scripts/tests/host/kalloc.c.
 * Every failing elf_load() must return an error, leave *file_out alone, close the file and leave
 * nothing allocated. A failed open gives back its own error (-ENOENT, -ENOTDIR, -EINVARG,
 * -ENOMEM, -EIO), which process_load_data() passes on. A file that is not an ELF file must be gone from the heap before
 * process_load_data() falls back to loading it as a flat binary (afterwards the flat binary's one
 * allocation is all that is live); an ELF file of another class (here a 64-bit one) is -EINFORMAT
 * and is never loaded as a flat binary (that loader refuses the ELF magic: nothing is left). With
 * spawn's ELF-only flag the file that is not an ELF file is -EINFORMAT, opened once, nothing left. A good ELF file keeps
 * its object, a copy of its headers, the pointer array and one zeroed allocation per loaded segment
 * (and nothing else: the file buffer is freed) until elf_close(). A short fread (0 items, with
 * nothing or all but the last byte copied) is -EIO before any header is read, and is not tried as
 * a flat binary. Each case runs in its own process.
 *
 * Usage: elf-load <blank.elf>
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

#define MAX_FILE PROGRAM_FILE_ROOM

static unsigned char blank[MAX_FILE];
static int blank_size;

#define say printf

static struct elf_file *const untouched = (struct elf_file *)0x1234;

// After a good load exactly these are live: the ELF object, the copy of the headers, the pointer
// array, and for each PT_LOAD with p_memsz > 0 one allocation of its whole pages (from the page of
// p_vaddr) holding p_filesz bytes of the file at p_vaddr % 4096 and zeroes everywhere else.
static int owned_allocations(const char *what, struct elf_file *out)
{
    const struct elf32_ehdr *header = (const struct elf32_ehdr *)blank;
    const struct elf32_phdr *phdrs = (const struct elf32_phdr *)(blank + header->e_phoff);
    int loads = 0;
    char used[64] = {};
    int live = kalloc_live();
    if (live > (int)sizeof(used))
    {
        say("%s: %d allocations live\n", what, live);
        return 1;
    }
    for (int i = 0; i < header->e_phnum; i++)
    {
        const struct elf32_phdr *phdr = &phdrs[i];
        if (phdr->p_type != PT_LOAD || phdr->p_memsz == 0)
        {
            continue;
        }
        loads++;
        uint32_t offset = phdr->p_vaddr % 4096;
        long span = (long)((offset + phdr->p_memsz + 4095) / 4096 * 4096);
        int found = -1;
        for (int j = 0; j < live && found < 0; j++)
        {
            unsigned char *base = kalloc_live_at(j);
            if (used[j] || base == (unsigned char *)out || base == (unsigned char *)out->header ||
                kalloc_size(base) != span)
            {
                continue;
            }
            int same = memcmp(base + offset, blank + phdr->p_offset, phdr->p_filesz) == 0;
            for (long k = 0; same && k < span; k++)
            {
                if ((k < offset || k >= offset + phdr->p_filesz) && base[k] != 0)
                {
                    same = 0;
                }
            }
            if (same)
            {
                found = j;
            }
        }
        if (found < 0)
        {
            say("%s: no live %ld-byte allocation holds program header %d's segment (file bytes, then zeroes)\n",
                what, span, i);
            return 1;
        }
        used[found] = 1;
    }
    if (live != 3 + loads)
    {
        say("%s: %d allocations live, expected %d (ELF object, header copy, pointer array, %d segments)\n", what,
            live, 3 + loads, loads);
        return 1;
    }
    return 0;
}

static void serve(const void *data, int size)
{
    host_file_serve(data, size);
}

static int clean_failure(const char *what, int res, int want, struct elf_file *out)
{
    if (res >= 0 || (want && res != want))
    {
        say("%s: elf_load returned %d, expected %d\n", what, res, want ? want : -1);
        return 1;
    }
    if (out != untouched)
    {
        say("%s: *file_out was changed\n", what);
        return 1;
    }
    if (host_open_files != 0)
    {
        say("%s: the file was left open\n", what);
        return 1;
    }
    if (kalloc_live() != 0)
    {
        say("%s: %d allocations left (ELF object and file buffer must be freed)\n", what, kalloc_live());
        return 1;
    }
    if (kalloc_bad_frees() || kalloc_poison_errors())
    {
        say("%s: bad kfree or write after kfree\n", what);
        return 1;
    }
    return 0;
}

// process_load_data() refused the file for good: nothing left, and no second try as a flat binary
// (that would open the file again).
static int refused_for_good(const char *what, int res, int want)
{
    if (res != want || host_open_calls != 1)
    {
        say("%s: returned %d (expected %d), the file was opened %d times (expected 1)\n", what, res, want,
            host_open_calls);
        return 1;
    }
    return kalloc_live() == 0 && host_open_files == 0 ? 0 : (say("%s: %d allocations left\n", what, kalloc_live()), 1);
}

enum
{
    OBJECT_ALLOC,
    OPEN,
    OPEN_NOMEM,
    OPEN_NOTDIR,
    OPEN_DISK,
    OPEN_MISSING,
    STAT,
    BUFFER_ALLOC,
    READ,
    SHORT_READ,
    SHORT_TAIL,
    NOT_ELF,
    BAD_CLASS,
    GOOD,
    FALLBACK,
    NO_FALLBACK,
    NO_FALLBACK_SHORT,
    NO_FALLBACK_CLASS,
    ELF_ONLY,
    CASE_COUNT
};

static const char *case_name[] = {"ELF object allocation fails", "fopen fails with -EINVARG", "fopen fails with -ENOMEM",
                                  "fopen fails with -ENOTDIR", "fopen fails with -EIO",
                                  "fopen finds no such file", "fstat fails",
                                  "file buffer allocation fails", "fread fails",
                                  "fread reads 0 items and nothing", "fread reads 0 items, all but the last byte",
                                  "not an ELF file",
                                  "64-bit ELF file", "good ELF file", "fallback to a flat binary",
                                  "no fallback after fopen fails", "no fallback after a short fread",
                                  "no fallback for a 64-bit ELF file", "spawn's ELF-only load of a flat binary"};

static int run_case(int which)
{
    struct elf_file *out = untouched;
    const char *what = case_name[which];
    static const char not_elf[] = "This is a flat binary, not an ELF file. It is long enough for a header.....";
    static unsigned char class64[MAX_FILE];
    kalloc_init();
    host_reset();
    serve(blank, blank_size);
    memcpy(class64, blank, blank_size);
    class64[EI_CLASS] = ELFCLASS64;

    switch (which)
    {
    case OBJECT_ALLOC:
        kalloc_fail_at(1);
        return clean_failure(what, elf_load("0:/blank.elf", &out), -ENOMEM, out);
    case OPEN:
        host_fail_open_at = 1;
        host_open_error = -EINVARG;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EINVARG, out);
    case OPEN_NOMEM:
        host_fail_open_at = 1;
        host_open_error = -ENOMEM;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -ENOMEM, out);
    case OPEN_NOTDIR:
        host_fail_open_at = 1;
        host_open_error = -ENOTDIR;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -ENOTDIR, out);
    case OPEN_DISK:
        host_fail_open_at = 1;
        host_open_error = -EIO;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EIO, out);
    case OPEN_MISSING:
        host_fail_open_at = 1;
        host_open_error = -ENOENT;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -ENOENT, out);
    case STAT:
        host_fail_stat_at = 1;
        return clean_failure(what, elf_load("0:/blank.elf", &out), 0, out);
    case BUFFER_ALLOC:
        kalloc_fail_at(2);
        return clean_failure(what, elf_load("0:/blank.elf", &out), -ENOMEM, out);
    case READ:
        host_fail_read_at = 1;
        return clean_failure(what, elf_load("0:/blank.elf", &out), 0, out);
    case SHORT_READ:
        host_short_read_at = 1;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EIO, out);
    case SHORT_TAIL:
        host_short_read_at = 1;
        host_short_read_tail = 1;
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EIO, out);
    case NOT_ELF:
        serve(not_elf, sizeof(not_elf));
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EINFORMAT, out);
    case BAD_CLASS:
        serve(class64, blank_size);
        return clean_failure(what, elf_load("0:/blank.elf", &out), -EINFORMAT, out);
    case GOOD:
    {
        int res = elf_load("0:/blank.elf", &out);
        if (res != 0 || out == untouched || !out)
        {
            say("%s: elf_load returned %d\n", what, res);
            return 1;
        }
        const struct elf32_ehdr *file_header = (const struct elf32_ehdr *)blank;
        if (host_open_files != 0 || !kalloc_is_live(out) || out->elf_memory ||
            memcmp(elf_header(out), blank, sizeof(struct elf32_ehdr)) != 0 ||
            memcmp(elf_program_headers(out), blank + file_header->e_phoff, file_header->e_phnum * 32) != 0)
        {
            say("%s: expected the file closed, the ELF object and its headers kept, the file buffer freed\n", what);
            return 1;
        }
        if (owned_allocations(what, out))
        {
            return 1;
        }
        elf_close(out);
        if (kalloc_live() != 0 || kalloc_bad_frees())
        {
            say("%s: elf_close left %d allocations\n", what, kalloc_live());
            return 1;
        }
        return 0;
    }
    case FALLBACK:
    {
        static struct process process;
        serve(not_elf, sizeof(not_elf));
        int res = process_load_data("0:/blank.elf", &process, 0);
        if (res != 0 || process.filetype != PROCESS_FILETYPE_BINARY || process.size != sizeof(not_elf))
        {
            say("%s: returned %d, file type %d, size %d\n", what, res, (int)process.filetype, (int)process.size);
            return 1;
        }
        // The failed ELF load's object and buffer are gone: the flat binary's data is all that is live.
        if (host_open_files != 0 || kalloc_live() != 1 || !kalloc_is_live(process.ptr) ||
            memcmp(process.ptr, not_elf, sizeof(not_elf)) != 0)
        {
            say("%s: %d allocations live and %d files open after the flat binary load (expected its data only)\n", what,
                kalloc_live(), host_open_files);
            return 1;
        }
        return 0;
    }
    case NO_FALLBACK:
    {
        static struct process process;
        host_fail_open_at = 1;
        host_open_error = -EINVARG;
        int res = process_load_data("0:/blank.elf", &process, 0);
        return refused_for_good(what, res, -EINVARG);
    }
    case NO_FALLBACK_CLASS:
    {
        static struct process process;
        serve(class64, blank_size);
        int res = process_load_data("0:/blank.elf", &process, 0);
        if (res != -EINFORMAT || process.ptr || process.elf_file)
        {
            say("%s: returned %d (expected %d), or a program was loaded\n", what, res, -EINFORMAT);
            return 1;
        }
        return kalloc_live() == 0 && host_open_files == 0 ? 0 : (say("%s: %d allocations left\n", what, kalloc_live()), 1);
    }
    case NO_FALLBACK_SHORT:
    {
        static struct process process;
        host_short_read_at = 1;
        return refused_for_good(what, process_load_data("0:/blank.elf", &process, 0), -EIO);
    }
    case ELF_ONLY:
    {
        // spawn never runs a flat binary: the file that FALLBACK loads is refused, and nothing is left.
        static struct process process;
        serve(not_elf, sizeof(not_elf));
        return refused_for_good(what, process_load_data("0:/blank.elf", &process, 1), -EINFORMAT);
    }
    }
    return 1;
}

int main(int argc, char **argv)
{
    int failures = 0;
    if (argc != 2)
    {
        printf("usage: elf-load <blank.elf>\n");
        return 2;
    }
    int fd = open(argv[1], O_RDONLY);
    blank_size = fd < 0 ? -1 : read(fd, blank, sizeof(blank));
    if (blank_size < (int)sizeof(struct elf32_ehdr) || blank_size == (int)sizeof(blank))
    {
        printf("elf-load: cannot read %s, or it is not 1 to %d bytes\n", argv[1], MAX_FILE - 1);
        return 2;
    }

    for (int which = 0; which < CASE_COUNT; which++)
    {
        fflush(NULL);
        pid_t pid = fork();
        if (pid < 0)
        {
            perror("fork");
            return 2;
        }
        if (pid == 0)
        {
            int rc = run_case(which);
            fflush(NULL);
            _exit(rc);
        }
        int status;
        waitpid(pid, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        {
            continue;
        }
        if (WIFSIGNALED(status))
        {
            printf("%s: crashed (signal %d)\n", case_name[which], WTERMSIG(status));
        }
        failures++;
    }
    printf("elf-load host check: %d of %d cases failed\n", failures, CASE_COUNT);
    return failures ? 1 : 0;
}
