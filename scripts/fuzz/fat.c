/*
 * Fuzz target for the FAT16/VFAT driver (scripts/fuzz.sh, docs/development.md). The input is the first
 * bytes (at most 256 KiB) of a disk whose other sectors read as zero, served by the image model of
 * scripts/tests/host/fat-image.c. Per input: a fresh heap, disk 0 resolved as FAT16, then the real
 * file.c / pparser.c / fat16.c / vfat.c look up fixed paths and every name found by listing the
 * directories, open them (legacy and extended policy), stat, seek, read and list them.
 *
 * Checked on top of what the sanitizers report: nothing stays allocated once every file is closed
 * and every path freed (a failed mount leaves nothing either), no free of a bad pointer and no
 * write to freed memory (the kalloc stand-in), a read returns at most what was asked for and a file
 * at most the size fstat gave, a file stat'ed twice gives the same size, no sector of a FAT copy is read
 * and none of the data area outside the volume the BPB describes. Every global (heap, descriptor
 * table, disk state) is reset by fimg_mount(), so an input never depends on the one before it.
 *
 * Limits: the session is read-only (create, write, rename and unlink are not fuzzed), and the model
 * disk has 512 KiB, so a BPB whose areas lie beyond that only exercises the arithmetic.
 */
#include "host.h"
#include "kalloc.h"
#include "config.h"
#include "status.h"
#include "fs/file.h"
#include "fs/pparser.h"
#include "string/string.h"
#include "disk/disk.h"
#include "include/kernel/err.h"
#include "rorthox/file.h"
#include "fat-image.h"

void abort(void) __attribute__((noreturn));

#define MAX_INPUT (256 * 1024)
// The model disk: the input, then zeroes. Reads past it fail like a disk that is smaller than its BPB says.
#define MODEL_BYTES (512 * 1024)
#define MAX_VISITS 24
#define MAX_LISTED 40

static int visits;

static void broken(const char *what)
{
    printf("fuzz fat: %s\n", what);
    fflush(0);
    abort();
}

static void exercise_file(const char *path, FILE_OPEN_POLICY policy)
{
    static char buffer[4096];
    int fd = file_open_policy(path, FILE_MODE_READ, policy);
    if (fd <= 0)
    {
        return;
    }
    struct file_stat st, again;
    if (fstat(fd, &st) < 0)
    {
        fclose(fd);
        return;
    }
    // Reads from the start, then from the middle: each returns at most what was asked for and what is left of the file.
    long position = 0;
    for (int i = 0; i < 4; i++)
    {
        int asked = i == 0 ? 1 : (int)sizeof(buffer);
        int got = file_read(fd, buffer, asked);
        if (got < 0)
        {
            break;
        }
        if (got > asked || (position += got) > (long)st.filesize)
        {
            broken("a read returned more than was asked or than the file has");
        }
        if (i == 1)
        {
            // Seeking gives the new position.
            int moved = file_seek(fd, (int)(st.filesize / 2), SEEK_SET);
            if (moved >= 0)
            {
                position = moved;
            }
        }
        if (got == 0)
        {
            break;
        }
    }
    file_seek(fd, 0, SEEK_END);
    file_read(fd, buffer, sizeof(buffer));
    if (fstat(fd, &again) < 0 || again.filesize != st.filesize)
    {
        broken("the size of an open file changed");
    }
    fclose(fd);
}

// Lists a directory, opens every name it shows by its long and by its short name, and goes one level down.
static void visit(const char *path, int depth)
{
    struct path_root *root = pathparser_parse_extended(path, 1);
    if (IS_ERR(root))
    {
        return;
    }
    static struct rorthox_dirent entries[4][MAX_LISTED];
    struct rorthox_dirent *list = entries[depth];
    int count = 0;
    for (uint32_t cursor = 0; count < MAX_LISTED;)
    {
        int next = file_readdir(root, cursor, &list[count]);
        if (next <= 0)
        {
            break;
        }
        cursor = (uint32_t)next;
        count++;
    }
    pathparser_free_extended(root);
    for (int i = 0; i < count && visits < MAX_VISITS; i++)
    {
        if (strnlen(list[i].name, sizeof(list[i].name)) == sizeof(list[i].name) ||
            strnlen(list[i].short_name, sizeof(list[i].short_name)) == sizeof(list[i].short_name))
        {
            broken("a listed name is not terminated");
        }
        const char *names[2] = {list[i].name, list[i].short_name};
        for (int k = 0; k < 2; k++)
        {
            char child[RORTHOX_FS_PATH_MAX + 16];
            int base = strlen(path);
            if (base + (path[base - 1] != '/') + (int)strlen(names[k]) >= RORTHOX_FS_PATH_MAX - 1)
            {
                continue;
            }
            strncpy(child, path, sizeof(child));
            if (path[base - 1] != '/')
            {
                child[base++] = '/';
            }
            strncpy(child + base, names[k], sizeof(child) - base);
            visits++;
            if (list[i].attributes & 0x10)
            {
                if (depth < 3 && k == 0)
                {
                    visit(child, depth + 1);
                }
            }
            else
            {
                exercise_file(child, FILE_OPEN_EXTENDED);
                exercise_file(child, FILE_OPEN_LEGACY);
            }
        }
    }
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    static const char *const fixed[] = {"0:/shell.elf", "0:/SUB/FILE.TXT", "0:/Long file name.txt", "0:/a/b/c/d", "0:/missing"};
    if (size > MAX_INPUT)
    {
        size = MAX_INPUT;
    }
    fimg_open_bytes(data, (long)size, MODEL_BYTES);
    visits = 0;
    if (fimg_mount() != 0)
    {
        if (kalloc_live() != 0)
        {
            broken("a refused disk left allocations behind");
        }
        return 0;
    }
    int baseline = kalloc_live();
    visit("0:/", 0);
    for (unsigned i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
    {
        exercise_file(fixed[i], FILE_OPEN_EXTENDED);
        exercise_file(fixed[i], FILE_OPEN_LEGACY);
        visit(fixed[i], 3);
    }
    if (kalloc_live() != baseline)
    {
        broken("something allocated while reading is still live");
    }
    if (kalloc_bad_frees() || kalloc_poison_errors())
    {
        broken("a free of a bad pointer or a write to freed memory");
    }
    // The data area of the volume the BPB describes: a sector in it (a file's or a directory's cluster) must lie inside
    // the volume. The reserved area, the FATs and the root directory come straight from the BPB and are not held to it.
    const unsigned char *bpb = fimg_durable();
    long volume = (bpb[19] | bpb[20] << 8) ? (bpb[19] | bpb[20] << 8)
                                           : (long)(bpb[32] | bpb[33] << 8 | bpb[34] << 16 | (unsigned)bpb[35] << 24);
    long data_start = (bpb[14] | bpb[15] << 8) + (long)bpb[16] * (bpb[22] | bpb[23] << 8) + ((bpb[17] | bpb[18] << 8) * 32L + 511) / 512;
    // The driver reads the first FAT only: no sector of the other copies (reserved + sectors per FAT up to the root directory).
    long fat_size = bpb[22] | bpb[23] << 8;
    long copies_start = (bpb[14] | bpb[15] << 8) + fat_size;
    long copies_end = (bpb[14] | bpb[15] << 8) + (long)bpb[16] * fat_size;
    for (int i = 0; i < fimg_ledger_count(); i++)
    {
        const struct fimg_record *record = fimg_ledger(i);
        if (record->kind == FIMG_READ && record->lba >= data_start && record->lba >= volume)
        {
            broken("a sector of the data area outside the volume was read");
        }
        if (record->kind == FIMG_READ && record->lba >= copies_start && record->lba < copies_end)
        {
            broken("a sector of a FAT copy was read");
        }
    }
    return 0;
}
