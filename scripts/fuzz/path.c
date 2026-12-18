/*
 * Fuzz target for the path parsers (scripts/fuzz.sh, docs/development.md). The input, cut at its
 * first NUL byte (and at 1,023 bytes), goes to pathparser_parse() and to pathparser_parse_extended()
 * (with and without the root allowed), the real kernel/fs/pparser.c on the host heap stand-in.
 *
 * Checked on top of what the sanitizers report, from the rules in pparser.h and pparser.c: a refused
 * path allocates nothing; an accepted extended path is "0:/" and parts that are NUL-terminated,
 * 1-255 printable characters without the forbidden ones, not starting or ending
 * in a space, not ending in a dot, at most 128 of them, and joined with "/" they are the input;
 * a legacy path has non-empty parts without a "/", none longer than the input; freeing gives every
 * block back.
 */
#include "host.h"
#include "kalloc.h"
#include "config.h"
#include "status.h"
#include "fs/pparser.h"
#include "memory/memory.h"
#include "string/string.h"
#include "include/kernel/err.h"

void abort(void) __attribute__((noreturn));
void *malloc(unsigned long size);
void free(void *ptr);

#define MAX_INPUT 1023

static void broken(const char *what, const char *path)
{
    printf("fuzz path: %s (path of %d bytes)\n", what, (int)strlen(path));
    fflush(0);
    abort();
}

static int count_parts(const struct path_root *root, const char *path)
{
    int count = 0;
    for (const struct path_part *part = root->first; part; part = part->next)
    {
        if (++count > 4096)
        {
            broken("the part list does not end", path);
        }
    }
    return count;
}

static void check_extended(struct path_root *root, const char *path, int allow_root)
{
    int length = strlen(path);
    int parts = count_parts(root, path);
    if (length < 3 || length >= RORTHOX_FS_PATH_MAX || memcmp((void *)path, "0:/", 3) != 0 || root->drive_no != 0 ||
        parts > RORTHOX_FS_COMPONENTS_MAX || (!parts && (!allow_root || length != 3)) || (parts && length == 3))
    {
        broken("an accepted extended path breaks the rules", path);
    }
    char joined[RORTHOX_FS_PATH_MAX + 1];
    int used = 0;
    for (const struct path_part *part = root->first; part; part = part->next)
    {
        const char *p = part->part;
        int n = strnlen(p, RORTHOX_FS_COMPONENT_MAX + 1);
        if (n < 1 || n > RORTHOX_FS_COMPONENT_MAX || p[0] == ' ' || p[n - 1] == ' ' ||
            p[n - 1] == '.' || used + n + 1 >= (int)sizeof(joined))
        {
            broken("a part is not a valid component", path);
        }
        for (int i = 0; i < n; i++)
        {
            unsigned char c = p[i];
            if (c < 0x20 || c > 0x7E || strchr("\"*:<>?\\|/", c))
            {
                broken("a part holds a forbidden character", path);
            }
        }
        memcpy(joined + used, (void *)p, n);
        used += n;
        joined[used++] = part->next ? '/' : 0;
    }
    if (parts && strncmp(joined, path + 3, sizeof(joined)) != 0)
    {
        broken("the parts are not the input", path);
    }
}

static void check_legacy(struct path_root *root, const char *path)
{
    int length = strlen(path);
    if (root->drive_no < 0 || root->drive_no > 9)
    {
        broken("a drive number that is not a digit", path);
    }
    int total = 0;
    for (const struct path_part *part = root->first; part; part = part->next)
    {
        int n = part->part ? strnlen(part->part, RORTHOX_MAX_PATH + 1) : -1;
        if (n < 1 || n >= RORTHOX_MAX_PATH || strchr(part->part, '/') || (total += n) > length)
        {
            broken("a legacy part is empty, holds a slash or is longer than the input", path);
        }
        if (++total > 4096)
        {
            broken("the part list does not end", path);
        }
    }
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    // A buffer of its own, so that a read past the NUL is a report (the C library heap has a redzone there).
    char *path = malloc(size > MAX_INPUT ? MAX_INPUT + 1 : size + 1);
    if (size > MAX_INPUT)
    {
        size = MAX_INPUT;
    }
    for (unsigned long i = 0; i < size; i++)
    {
        path[i] = data[i];
    }
    path[size] = 0;
    kalloc_init();
    for (int allow_root = 0; allow_root < 2; allow_root++)
    {
        struct path_root *root = pathparser_parse_extended(path, allow_root);
        if (IS_ERR(root))
        {
            if (kalloc_live() != 0)
            {
                broken("a refused extended path left an allocation", path);
            }
            continue;
        }
        check_extended(root, path, allow_root);
        pathparser_free_extended(root);
        if (kalloc_live() != 0)
        {
            broken("freeing an extended path left an allocation", path);
        }
    }
    struct path_root *legacy = pathparser_parse(path, 0);
    if (legacy)
    {
        check_legacy(legacy, path);
        pathparser_free(legacy);
    }
    if (kalloc_live() != 0 || kalloc_bad_frees() || kalloc_poison_errors())
    {
        broken("the legacy parser leaked, freed a bad pointer or wrote to freed memory", path);
    }
    free(path);
    return 0;
}
