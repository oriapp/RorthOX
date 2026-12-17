/*
 * Host check for scripts/tests/error-table.sh: errname() and errmsg() (kernel/klog/errname.c) against
 * include/rorthox/errors.tbl, which this file reads with a parser of its own (argv[1]).
 *   names    errname(-nr) and errname(nr) give the row's name, for every row
 *   messages errmsg(-nr) and errmsg(nr) give the row's message, for every row
 *   outside  0, one past the table, either sign, large and INT_MIN/INT_MAX values: errname is "E?",
 *            errmsg is a non-empty string (never NULL); no signed overflow (run under UBSan)
 * Prints "  <case>: <n> checks, <failed> failed" per case and exits 1 if any check failed.
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "include/kernel/errname.h"

struct row
{
    int nr;
    char name[32];
    char message[128];
};

static int checks[3], failed[3];

static void expect(int which, int ok, const char *what, int value)
{
    checks[which]++;
    if (!ok)
    {
        failed[which]++;
        printf("  not ok: %s for %d\n", what, value);
    }
}

static int same(const char *a, const char *b)
{
    return a && strcmp(a, b) == 0;
}

int main(int argc, char **argv)
{
    static struct row rows[256];
    int count = 0;
    char line[256];
    FILE *table = argc > 1 ? fopen(argv[1], "r") : NULL;
    if (!table)
    {
        printf("  cannot read the table\n");
        return 1;
    }
    while (fgets(line, sizeof(line), table) && count < 256)
    {
        struct row *row = &rows[count];
        if (sscanf(line, "%d %31s %127[^\n]", &row->nr, row->name, row->message) == 3)
        {
            count++;
        }
    }
    fclose(table);
    if (count == 0)
    {
        printf("  empty table\n");
        return 1;
    }
    for (int i = 0; i < count; i++)
    {
        for (int sign = -1; sign <= 1; sign += 2)
        {
            int err = sign * rows[i].nr;
            expect(0, same(errname(err), rows[i].name), rows[i].name, err);
            expect(1, same(errmsg(err), rows[i].message), rows[i].name, err);
        }
    }
    int last = rows[count - 1].nr;
    int outside[] = { 0, last + 1, -(last + 1), 99, -99, 1000000, -1000000, INT_MAX, INT_MIN, INT_MIN + 1 };
    for (unsigned i = 0; i < sizeof(outside) / sizeof(outside[0]); i++)
    {
        expect(2, same(errname(outside[i]), "E?"), "errname outside the table", outside[i]);
        expect(2, errmsg(outside[i]) && errmsg(outside[i])[0], "errmsg outside the table", outside[i]);
    }
    static const char *const cases[] = { "names", "messages", "outside" };
    int bad = 0;
    for (int i = 0; i < 3; i++)
    {
        printf("  %s: %d checks, %d failed\n", cases[i], checks[i], failed[i]);
        bad += failed[i];
    }
    return bad != 0;
}
