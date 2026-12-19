/*
 * Host check for scripts/tests/ls-format.sh: the real programs/ls/format.c (the line `ls` prints for
 * one directory entry and the colour it gets), built on its own with the host C compiler.
 *
 * Every output buffer ends right before an unmapped page, so a store past the given size stops
 * the check with SIGSEGV; the names end at a page end too, so reading past a name's NUL does as well.
 * The expected lines and colours come from a model written here with the C library's string
 * functions, from the rules in programs/ls/format.h.
 *
 * Parts:
 *   table    fixed names and attributes with their line and colour
 *   sweep    every attribute byte against names of every kind (ending in .elf in any case or not,
 *            hidden-looking, with spaces, the longest a directory entry holds): line, length and colour
 *   hidden   "." and ".." give 0 and nothing is written (every attribute byte)
 *   bounds   every buffer size from 0 to the line's length + 3: -ERANGE below the line and its
 *            NUL, an exact fit works, nothing written on an error
 *   invalid  NULL name, NULL output, NULL colour and an empty name: -EINVARG, nothing written
 *
 * Prints "  <part>: <n> checks, <failed> failed" per part.
 */
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <stdio.h>

#include "format.h"
#include "../../include/rorthox/status.h"

#define PAGE 4096UL
#define MAX_NAME 255

static int checks, failed;

static void expect(int ok, const char *what, const char *name, unsigned int attributes, unsigned int size)
{
    checks++;
    if (!ok && ++failed <= 20)
    {
        printf("  FAIL %s (name \"%.40s\", attributes 0x%02x, size %u)\n", what, name, attributes, size);
    }
}

// A page followed by an unmapped one.
static char *edge_page(void)
{
    char *page = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(page + PAGE, PAGE, PROT_NONE);
    return page;
}

// <text> with its NUL as the last readable bytes.
static const char *name_at_edge(const char *text)
{
    static char *page;
    if (!page)
    {
        page = edge_page();
    }
    size_t length = strlen(text) + 1;
    memcpy(page + PAGE - length, text, length);
    return page + PAGE - length;
}

// An output buffer of <size> bytes ending at the edge; its page is filled with 'Z'.
static char *buffer_at_edge(unsigned int size)
{
    static char *page;
    if (!page)
    {
        page = edge_page();
    }
    memset(page, 'Z', PAGE);
    return page + PAGE - size;
}

static int buffer_untouched(const char *out, unsigned int size)
{
    for (unsigned int i = 0; i < size; i++)
    {
        if (out[i] != 'Z')
        {
            return 0;
        }
    }
    return 1;
}

// The model: the rules of format.h
static int model_colour(const char *name, unsigned int attributes)
{
    size_t length = strlen(name);
    if (attributes & 0x10)
    {
        return 9;
    }
    if (length >= 4 && strcasecmp(name + length - 4, ".elf") == 0)
    {
        return 10;
    }
    if (attributes & 0x01)
    {
        return 7;
    }
    return -1;
}

static void model_line(const char *name, unsigned int attributes, char *line)
{
    snprintf(line, 2 * MAX_NAME, "%s%s\n", name, (attributes & 0x10) ? "/" : "");
}

// One call with an output of exactly the needed size, against the model.
static void call_fits(const char *name, unsigned int attributes)
{
    char want[2 * MAX_NAME];
    model_line(name, attributes, want);
    unsigned int size = strlen(want) + 1;
    char *out = buffer_at_edge(size);
    int colour = 77;
    int result = ls_format_entry(name_at_edge(name), attributes, out, size, &colour);
    expect(result == (int)strlen(want) && strcmp(out, want) == 0 && colour == model_colour(name, attributes),
           "line, length and colour", name, attributes, size);
}

static const char *names[] = {"a", "x.elf", "X.ELF", "Shell.Elf", "a.elf.txt", "elf", ".elf", "a.el", "a.elff", "ro.txt", "FILE.TXT",
                              ".hidden", "...", "name with spaces.elf", "bin", "a.eLF", "a.ELF ", "a.elf."};
#define NAMES (sizeof(names) / sizeof(names[0]))

static void part_table(void)
{
    static const struct
    {
        const char *name;
        unsigned int attributes;
        const char *line;
        int colour;
    } rows[] = {
        {"bin", 0x10, "bin/\n", 9},
        {"x.elf", 0x10, "x.elf/\n", 9},
        {"SHELL.ELF", 0x01, "SHELL.ELF\n", 10},
        {"a.elf", 0x20, "a.elf\n", 10},
        {"elf", 0, "elf\n", -1},
        {"ro.txt", 0x21, "ro.txt\n", 7},
        {"plain.txt", 0x20, "plain.txt\n", -1},
        {"dir.elf", 0x11, "dir.elf/\n", 9},
        {"ro", 0x01, "ro\n", 7},
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
    {
        char out[64];
        int colour = 77;
        int result = ls_format_entry(rows[i].name, rows[i].attributes, out, sizeof(out), &colour);
        expect(result == (int)strlen(rows[i].line) && strcmp(out, rows[i].line) == 0 && colour == rows[i].colour, "table row",
               rows[i].name, rows[i].attributes, sizeof(out));
    }
}

static void part_sweep(void)
{
    char program[MAX_NAME + 1], plain[MAX_NAME + 1];
    memset(program, 'n', MAX_NAME);
    strcpy(program + MAX_NAME - 4, ".elf");
    memset(plain, 'm', MAX_NAME);
    plain[MAX_NAME] = 0;
    for (unsigned attributes = 0; attributes < 256; attributes++)
    {
        for (unsigned i = 0; i < NAMES; i++)
        {
            call_fits(names[i], attributes);
        }
        call_fits(program, attributes);
        call_fits(plain, attributes);
    }
}

static void part_hidden(void)
{
    static const char *hidden[] = {".", ".."};
    for (unsigned attributes = 0; attributes < 256; attributes++)
    {
        for (int i = 0; i < 2; i++)
        {
            char *out = buffer_at_edge(8);
            int colour = 77;
            int result = ls_format_entry(name_at_edge(hidden[i]), attributes, out, 8, &colour);
            expect(result == 0 && colour == 77 && buffer_untouched(out, 8), "hidden entry", hidden[i], attributes, 8);
        }
    }
}

static void part_bounds(void)
{
    for (unsigned i = 0; i < NAMES; i++)
    {
        for (unsigned attributes = 0; attributes <= 0x10; attributes += 0x10)
        {
            char want[2 * MAX_NAME];
            model_line(names[i], attributes, want);
            unsigned int needed = strlen(want) + 1;
            for (unsigned int size = 0; size <= needed + 3; size++)
            {
                char *out = buffer_at_edge(size);
                int colour = 77;
                int result = ls_format_entry(name_at_edge(names[i]), attributes, out, size, &colour);
                if (size < needed)
                {
                    expect(result == -ERANGE && colour == 77 && buffer_untouched(out, size), "too small: -ERANGE, nothing written",
                           names[i], attributes, size);
                }
                else
                {
                    expect(result == (int)needed - 1 && strcmp(out, want) == 0, "fits", names[i], attributes, size);
                }
            }
        }
    }
}

static void part_invalid(void)
{
    char out[16];
    int colour = 77;
    memset(out, 'Z', sizeof(out));
    expect(ls_format_entry(0, 0, out, sizeof(out), &colour) == -EINVARG, "NULL name", "", 0, sizeof(out));
    expect(ls_format_entry("a", 0, 0, sizeof(out), &colour) == -EINVARG, "NULL output", "a", 0, sizeof(out));
    expect(ls_format_entry("a", 0, out, sizeof(out), 0) == -EINVARG, "NULL colour", "a", 0, sizeof(out));
    expect(ls_format_entry("", 0, out, sizeof(out), &colour) == -EINVARG, "empty name", "", 0, sizeof(out));
    expect(ls_format_entry("", 0x10, out, sizeof(out), &colour) == -EINVARG, "empty directory name", "", 0x10, sizeof(out));
    expect(buffer_untouched(out, sizeof(out)) && colour == 77, "nothing written", "a", 0, sizeof(out));
}

int main(void)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } parts[] = {
        {"table", part_table},
        {"sweep", part_sweep},
        {"hidden", part_hidden},
        {"bounds", part_bounds},
        {"invalid", part_invalid},
    };
    int total_failed = 0;
    for (unsigned p = 0; p < sizeof(parts) / sizeof(parts[0]); p++)
    {
        checks = failed = 0;
        parts[p].run();
        printf("  %s: %d checks, %d failed\n", parts[p].name, checks, failed);
        total_failed += failed;
    }
    return total_failed ? 1 : 0;
}
