/*
 * Host check for scripts/tests/path-resolve.sh: the real kernel/fs/path.c (path_resolve and
 * path_is_normal, docs/processes.md "Current directory"), built with the host C compiler and the
 * address and undefined-behaviour sanitizers. Every string and every output buffer has exactly its
 * own size on the C heap, so a read past a NUL or a write past out_size is a sanitizer report.
 *
 *   host-path-resolve <records> <seed> <count>
 *
 *  1. table:  fixed cases with their expected results: absolute, "/x", relative, ".", "..", ".."
 *             above the root, a last "." or ".." that keeps a '/', "a//b", a trailing '/', other
 *             drives, "" and bad arguments, results that fit 108 and 260 bytes exactly and one byte
 *             over, a long input with a short result.
 *  2. normal: path_is_normal on fixed paths.
 *  3. random: <count> random (cwd, input, size) calls from <seed>. For each: an error leaves an
 *             empty string; a result starts with "<digit>:/", has no "." or ".." component, resolves
 *             to itself again from another directory, equals the plain join when the input has no
 *             "." or ".." component, and fits exactly in its length + 1 bytes but not in its length.
 * Every call goes to <records> as "<cwd> <input> <size> <result> <out>" (strings in hex, "-" for
 * empty), and scripts/tests/lib/path_resolve_model.py checks each one against its own model.
 *
 * Prints "  <part>: <n> checks, <failed> failed" per part.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fs/path.h"
#include "status.h"

static FILE *records;
static int checks;
static int failed;
static unsigned int rng;

static void record(const char *cwd, const char *in, size_t size, int res, const char *out)
{
    const char *strings[] = {cwd, in};
    for (int s = 0; s < 2; s++)
    {
        if (!strings[s][0])
        {
            fputs("-", records);
        }
        for (const unsigned char *p = (const unsigned char *)strings[s]; *p; p++)
        {
            fprintf(records, "%02x", *p);
        }
        fputc(' ', records);
    }
    fprintf(records, "%zu %d ", size, res);
    if (!out || !out[0])
    {
        fputs("-", records);
    }
    for (const unsigned char *p = (const unsigned char *)out; p && *p; p++)
    {
        fprintf(records, "%02x", *p);
    }
    fputc('\n', records);
}

static void expect(int ok, const char *what, const char *cwd, const char *in)
{
    checks++;
    if (!ok && ++failed <= 20)
    {
        printf("  FAIL %s (cwd \"%s\", input of %zu bytes \"%.60s\")\n", what, cwd, strlen(in), in);
    }
}

// Calls path_resolve with every string and the output in heap blocks of exactly their size.
// Returns the result; *out gets a copy of what was written (NULL for out_size 0).
static int resolve(const char *cwd, const char *in, size_t out_size, char **out)
{
    char *c = strdup(cwd);
    char *i = strdup(in);
    char *o = malloc(out_size ? out_size : 1);
    memset(o, 0x5A, out_size ? out_size : 1);
    int res = path_resolve(c, i, o, out_size);
    if (out_size == 0)
    {
        expect((unsigned char)o[0] == 0x5A, "size 0 writes nothing", cwd, in);
        free(o);
        o = NULL;
    }
    else
    {
        expect(res == 0 || o[0] == 0, "an error leaves an empty string", cwd, in);
        expect(memchr(o, 0, out_size) != NULL, "the output is terminated inside its size", cwd, in);
    }
    record(cwd, in, out_size, res, o);
    free(c);
    free(i);
    *out = o;
    return res;
}

struct table_case
{
    const char *cwd;
    const char *in;
    size_t size;
    int res;
    const char *out;
};

static char long_108[106], long_109[107], long_260[258], long_261[259], long_dots[400];

static void table(void)
{
    // "0:/" + 104 bytes + NUL = 108; one more byte is over
    memset(long_108, 'x', 104);
    memset(long_109, 'x', 105);
    memset(long_260, 'y', 256);
    memset(long_261, 'y', 257);
    // 300 bytes, then "/..": the input is long, the result short
    memset(long_dots, 'z', 300);
    strcpy(long_dots + 300, "/../q");
    const struct table_case cases[] = {
        {"0:/", "0:/a/b", 260, 0, "0:/a/b"},
        {"0:/a", "/x", 260, 0, "0:/x"},
        {"0:/a", "b", 260, 0, "0:/a/b"},
        {"0:/", "b", 260, 0, "0:/b"},
        {"0:/a/b", ".", 260, 0, "0:/a/b/"},
        {"0:/a/b", "..", 260, 0, "0:/a/"},
        {"0:/a", "../..", 260, 0, "0:/"},
        {"0:/", "..", 260, 0, "0:/"},
        {"0:/", ".", 260, 0, "0:/"},
        {"0:/", "../../x", 260, 0, "0:/x"},
        {"0:/a", "./b/./c/..", 260, 0, "0:/a/b/"},
        {"0:/a", "b/./c", 260, 0, "0:/a/b/c"},
        {"0:/", "0:/F.TXT/.", 260, 0, "0:/F.TXT/"},
        {"0:/a/b", "../c/../../d", 260, 0, "0:/d"},
        {"0:/a", "b//c", 260, 0, "0:/a/b//c"},
        {"0:/a", "b/", 260, 0, "0:/a/b/"},
        {"0:/a", "//b", 260, 0, "0://b"},
        {"0:/a", "/", 260, 0, "0:/"},
        {"0:/", "0:/a//../b", 260, 0, "0:/a/b"},
        {"0:/", "0:/b?d/../x", 260, 0, "0:/x"},
        {"0:/", "0:/a//..", 260, 0, "0:/a/"},
        {"0:/a", "3:/q/..", 260, 0, "3:/"},
        {"0:/a", "...", 260, 0, "0:/a/..."},
        {"0:/A", "Sub.Dir", 260, 0, "0:/A/Sub.Dir"},
        {"0:/a", "0:", 260, 0, "0:/a/0:"},
        {"0:/a", "", 260, -EINVARG, ""},
        {"a", "b", 260, -EINVARG, ""},
        {"0:/", long_108, 108, 0, NULL},
        {"0:/", long_109, 108, -EINVARG, ""},
        {"0:/", long_260, 260, 0, NULL},
        {"0:/", long_261, 260, -EINVARG, ""},
        {"0:/", long_dots, 260, 0, "0:/q"},
        {"0:/", "a", 0, -EINVARG, NULL},
        {"0:/", "/", 3, -EINVARG, ""},
        {"0:/", "/", 4, 0, "0:/"},
        {"0:/a", "b", 6, -EINVARG, ""},
        {"0:/a", "b", 7, 0, "0:/a/b"},
        {"0:/a", ".", 5, -EINVARG, ""},
        {"0:/a", ".", 6, 0, "0:/a/"},
    };
    for (size_t n = 0; n < sizeof(cases) / sizeof(cases[0]); n++)
    {
        const struct table_case *t = &cases[n];
        char *out;
        int res = resolve(t->cwd, t->in, t->size, &out);
        char want[300] = "";
        if (t->out)
        {
            strcpy(want, t->out);
        }
        else if (t->res == 0)
        {
            // the long inputs: "0:/" and the input
            snprintf(want, sizeof(want), "0:/%s", t->in);
        }
        expect(res == t->res, "table: result", t->cwd, t->in);
        expect(!out || strcmp(out, want) == 0, "table: path", t->cwd, t->in);
        free(out);
    }
    // NULL arguments
    char out[8];
    expect(path_resolve(NULL, "a", out, sizeof(out)) == -EINVARG && out[0] == 0, "NULL cwd", "-", "a");
    expect(path_resolve("0:/", NULL, out, sizeof(out)) == -EINVARG && out[0] == 0, "NULL input", "0:/", "-");
    expect(path_resolve("0:/", "a", NULL, 8) == -EINVARG, "NULL output", "0:/", "a");
}

static void normal(void)
{
    const struct
    {
        const char *path;
        int normal;
    } cases[] = {
        {"0:/", 1},
        {"0:/a", 1},
        {"0:/a/b c/D.ELF", 1},
        {"9:/x", 1},
        {"0:/...", 1},
        {"0:/a/.b", 1},
        {"0:/a/", 0},
        {"0:/a//b", 0},
        {"0://", 0},
        {"0:/.", 0},
        {"0:/a/..", 0},
        {"0:/../a", 0},
        {"a", 0},
        {"0:", 0},
        {"", 0},
        {"/a", 0},
        {"x:/a", 0},
    };
    for (size_t n = 0; n < sizeof(cases) / sizeof(cases[0]); n++)
    {
        expect(path_is_normal(cases[n].path) == cases[n].normal, "path_is_normal", cases[n].path, "");
    }
    expect(path_is_normal(NULL) == 0, "path_is_normal(NULL)", "-", "");
}

static unsigned int rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static const char *const words[] = {".", ".", "..", "..", "", "a", "B", "sub", "x.elf", "...", ".x", "x.", " ", "~", "0:", "a b"};

// A random component: a word, or 1-40 random bytes other than NUL and '/'.
static void add_component(char *s, size_t *n, size_t max)
{
    char part[48];
    size_t len = 0;
    if (rnd() % 4)
    {
        const char *w = words[rnd() % (sizeof(words) / sizeof(words[0]))];
        len = strlen(w);
        memcpy(part, w, len);
    }
    else
    {
        len = 1 + rnd() % 40;
        for (size_t i = 0; i < len; i++)
        {
            do
            {
                part[i] = (char)(1 + rnd() % 255);
            } while (part[i] == '/');
        }
    }
    if (*n + len + 1 < max)
    {
        memcpy(s + *n, part, len);
        *n += len;
    }
}

// A random normal current directory: the root or 1-6 components with no "." or "..".
static void random_cwd(char *s, size_t max)
{
    size_t n = 3;
    strcpy(s, "0:/");
    int parts = rnd() % 7;
    for (int p = 0; p < parts; p++)
    {
        size_t before = n;
        if (p)
        {
            s[n++] = '/';
        }
        size_t start = n;
        add_component(s, &n, max - 8);
        s[n] = 0;
        size_t len = n - start;
        if (len == 0 || (len == 1 && s[start] == '.') || (len == 2 && s[start] == '.' && s[start + 1] == '.'))
        {
            n = before;
            s[n] = 0;
        }
    }
    s[n] = 0;
}

// A random input: a drive, a '/' or nothing first, then up to 30 components, up to ~600 bytes.
static void random_input(char *s, size_t max)
{
    size_t n = 0;
    switch (rnd() % 6)
    {
    case 0:
        strcpy(s, "0:/");
        n = 3;
        break;
    case 1:
        s[0] = (char)('0' + rnd() % 10);
        strcpy(s + 1, ":/");
        n = 3;
        break;
    case 2:
        s[n++] = '/';
        break;
    default:
        break;
    }
    int parts = rnd() % 31;
    for (int p = 0; p < parts; p++)
    {
        if (p)
        {
            s[n++] = '/';
        }
        add_component(s, &n, max - 2);
    }
    if (rnd() % 8 == 0)
    {
        s[n++] = '/';
    }
    s[n] = 0;
}

static int has_dot_component(const char *s)
{
    for (const char *p = s; *p;)
    {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if ((len == 1 && p[0] == '.') || (len == 2 && p[0] == '.' && p[1] == '.'))
        {
            return 1;
        }
        if (!end)
        {
            break;
        }
        p = end + 1;
    }
    return 0;
}

static int absolute(const char *s)
{
    return s[0] >= '0' && s[0] <= '9' && s[1] == ':' && s[2] == '/';
}

static void random_calls(int count)
{
    char cwd[300], other[300], in[700], join[1100];
    for (int n = 0; n < count; n++)
    {
        random_cwd(cwd, sizeof(cwd));
        random_input(in, sizeof(in));
        size_t sizes[] = {1024, 4, 108, 260, 1 + rnd() % 300};
        size_t size = sizes[rnd() % 5];
        char *out;
        int res = resolve(cwd, in, size, &out);
        char *full;
        int full_res = resolve(cwd, in, 1024, &full);
        expect(full_res == (in[0] ? 0 : -EINVARG), "every non-empty input resolves in 1024 bytes", cwd, in);
        if (full_res == 0)
        {
            size_t len = strlen(full);
            expect(res == (len < size ? 0 : -EINVARG), "a result fits exactly when it and its NUL fit", cwd, in);
            expect(res != 0 || strcmp(out, full) == 0, "every size that fits gives the same path", cwd, in);
            expect(absolute(full), "a result starts with <digit>:/", cwd, in);
            expect(!has_dot_component(full + 3), "a result has no . or .. component", cwd, in);
            // Exact fit and one byte short
            char *exact;
            expect(resolve(cwd, in, len + 1, &exact) == 0 && strcmp(exact, full) == 0, "length + 1 bytes fit", cwd, in);
            free(exact);
            char *short_out;
            expect(resolve(cwd, in, len, &short_out) == -EINVARG, "length bytes don't fit", cwd, in);
            free(short_out);
            // Resolving the result again, from any directory, gives the same bytes
            random_cwd(other, sizeof(other));
            char *again;
            expect(resolve(other, full, 1024, &again) == 0 && strcmp(again, full) == 0, "a result resolves to itself", cwd, in);
            free(again);
            // Without . and .. the result is the plain join
            if (!has_dot_component(absolute(in) ? in + 3 : in))
            {
                if (absolute(in))
                {
                    snprintf(join, sizeof(join), "%s", in);
                }
                else if (in[0] == '/')
                {
                    snprintf(join, sizeof(join), "%c:%s", cwd[0], in);
                }
                else
                {
                    snprintf(join, sizeof(join), "%s%s%s", cwd, cwd[3] ? "/" : "", in);
                }
                expect(strcmp(full, join) == 0, "without . and .. the result is the plain join", cwd, in);
            }
        }
        free(out);
        free(full);
    }
}

int main(int argc, char **argv)
{
    if (argc != 4 || !(records = fopen(argv[1], "w")))
    {
        printf("usage: host-path-resolve <records> <seed> <count>\n");
        return 2;
    }
    rng = (unsigned int)strtoul(argv[2], NULL, 10);
    if (!rng)
    {
        rng = 1;
    }
    int total_failed = 0;
    const char *names[] = {"table", "normal", "random"};
    for (int p = 0; p < 3; p++)
    {
        checks = failed = 0;
        if (p == 0)
        {
            table();
        }
        else if (p == 1)
        {
            normal();
        }
        else
        {
            random_calls(atoi(argv[3]));
        }
        printf("  %s: %d checks, %d failed\n", names[p], checks, failed);
        total_failed += failed;
    }
    fclose(records);
    return total_failed ? 1 : 0;
}
