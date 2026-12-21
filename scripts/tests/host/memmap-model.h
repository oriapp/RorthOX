/*
 * An independent model of kernel/memory/memmap.c for the memmap host check and fuzz target. It
 * decodes E820 and Multiboot 1 maps on its own (byte copies into packed structs, 64-bit offsets) and
 * rebuilds the sanitized map by brute force: every base and end is an edge, the edges are sorted,
 * each piece between two edges gets the highest type of the entries over it, then touching pieces
 * of one type merge, the list is cut to MEMMAP_MAX and usable pieces are cut inward to pages.
 * model_check also checks what must hold whatever the input: sorted, disjoint, merged, usable
 * regions in whole pages, covered by usable input and clear of every other input. model_compare
 * runs the kernel's code and the model side by side.
 */
#include <stdint.h>
#include "memory/memmap.h"
#include "status.h"

#define MODEL_MAX 4096

// No memcpy: the fuzz build renames the kernel's (scripts/fuzz/rename.h).
static void model_copy(void *dst, const uint8_t *src, unsigned long n)
{
    for (unsigned long i = 0; i < n; i++)
        ((uint8_t *)dst)[i] = src[i];
}

struct model_entry
{
    uint64_t base, end; // [base, end)
    uint32_t type;
};

struct model
{
    int n;
    struct model_entry e[MODEL_MAX];
};

static void model_add(struct model *m, uint64_t base, uint64_t length, uint32_t type)
{
    uint64_t end = length > UINT64_MAX - base ? UINT64_MAX : base + length;
    if (end == base || m->n == MODEL_MAX)
        return;
    m->e[m->n].base = base;
    m->e[m->n].end = end;
    m->e[m->n++].type = type >= 1 && type <= 5 ? type : MEMMAP_RESERVED;
}

struct __attribute__((packed)) model_e820
{
    uint64_t base, length;
    uint32_t type, attr;
};

// Returns how many entries attribute bit 0 left out (none when it is clear on every entry).
static uint32_t model_from_e820(struct model *m, const uint8_t *raw, uint32_t count)
{
    struct model_e820 x;
    uint32_t skipped = 0;
    int all_clear = 1;
    for (uint32_t i = 0; i < count; i++)
    {
        model_copy(&x, raw + (unsigned long)i * sizeof(x), sizeof(x));
        all_clear &= !(x.attr & 1);
    }
    for (uint32_t i = 0; i < count; i++)
    {
        model_copy(&x, raw + (unsigned long)i * sizeof(x), sizeof(x));
        if (all_clear || (x.attr & 1))
            model_add(m, x.base, x.length, x.type);
        else
            skipped++;
    }
    return skipped;
}

// Returns what memmap_from_multiboot1 must: 0 for a whole, well-formed map, else -EINVARG.
static int model_from_multiboot1(struct model *m, const uint8_t *raw, uint64_t length)
{
    struct __attribute__((packed))
    {
        uint32_t size;
        uint64_t base, length;
        uint32_t type;
    } x;
    int bad = length > MEMMAP_MULTIBOOT1_MAX_LENGTH;
    uint64_t off = 0;
    if (bad)
        length = MEMMAP_MULTIBOOT1_MAX_LENGTH;
    while (off + sizeof(x) <= length)
    {
        model_copy(&x, raw + off, sizeof(x));
        if (x.size < 20 || off + 4 + x.size > length)
            return -EINVARG;
        model_add(m, x.base, x.length, x.type);
        off += 4 + (uint64_t)x.size;
    }
    return bad || off != length ? -EINVARG : 0;
}

// The sanitized map the kernel must make of m (m->n <= MEMMAP_MAX); returns how many pieces it drops.
static int model_sanitize(const struct model *m, struct memmap *out)
{
    static uint64_t edge[2 * MODEL_MAX];
    static struct memmap_region piece[2 * MODEL_MAX];
    int edges = 0, pieces = 0, dropped = 0;
    for (int i = 0; i < m->n; i++)
    {
        edge[edges++] = m->e[i].base;
        edge[edges++] = m->e[i].end;
    }
    for (int i = 1; i < edges; i++) // insertion sort
        for (int j = i; j > 0 && edge[j - 1] > edge[j]; j--)
        {
            uint64_t t = edge[j];
            edge[j] = edge[j - 1];
            edge[j - 1] = t;
        }
    for (int k = 0; k + 1 < edges; k++)
    {
        uint32_t type = 0;
        if (edge[k] == edge[k + 1])
            continue;
        for (int i = 0; i < m->n; i++)
            if (m->e[i].base <= edge[k] && edge[k] < m->e[i].end && m->e[i].type > type)
                type = m->e[i].type;
        if (!type)
            continue;
        if (pieces && piece[pieces - 1].type == type && piece[pieces - 1].base + piece[pieces - 1].length == edge[k])
            piece[pieces - 1].length += edge[k + 1] - edge[k];
        else
            piece[pieces++] = (struct memmap_region){edge[k], edge[k + 1] - edge[k], type};
    }
    if (pieces > MEMMAP_MAX)
    {
        dropped = pieces - MEMMAP_MAX;
        pieces = MEMMAP_MAX;
    }
    out->count = 0;
    for (int i = 0; i < pieces; i++)
    {
        struct memmap_region r = piece[i];
        if (r.type == MEMMAP_USABLE)
        {
            uint64_t end = (r.base + r.length) / 4096 * 4096;
            uint64_t start = r.base % 4096 ? (r.base / 4096 + 1) * 4096 : r.base;
            if (r.base > UINT64_MAX - 4095 || end <= start)
                continue;
            r.base = start;
            r.length = end - start;
        }
        out->region[out->count++] = r;
    }
    return dropped;
}

// The number of rules a sanitized map breaks, given the input entries it came from.
static int model_check(const struct memmap *map, const struct model *m)
{
    int bad = map->count > MEMMAP_MAX;
    for (uint32_t i = 0; !bad && i < map->count; i++)
    {
        const struct memmap_region *r = &map->region[i];
        uint64_t at;
        bad += r->length == 0 || r->length > UINT64_MAX - r->base || r->type < 1 || r->type > 5;
        if (i > 0)
        {
            const struct memmap_region *p = &map->region[i - 1];
            bad += p->base + p->length > r->base || (p->base + p->length == r->base && p->type == r->type);
        }
        if (bad || r->type != MEMMAP_USABLE)
            continue;
        bad += r->base % 4096 != 0 || r->length % 4096 != 0;
        for (int j = 0; j < m->n; j++)
            bad += m->e[j].type != MEMMAP_USABLE && m->e[j].base < r->base + r->length && r->base < m->e[j].end;
        // covered by usable input: walk from the base through the usable entries over each point
        at = r->base;
        while (!bad && at < r->base + r->length)
        {
            uint64_t reach = at;
            for (int j = 0; j < m->n; j++)
                if (m->e[j].type == MEMMAP_USABLE && m->e[j].base <= at && m->e[j].end > reach)
                    reach = m->e[j].end;
            bad += reach == at;
            at = reach;
        }
    }
    return bad;
}

// 0 when a and b hold the same regions.
static int model_differ(const struct memmap *a, const struct memmap *b)
{
    if (a->count != b->count)
        return 1;
    for (uint32_t i = 0; i < a->count; i++)
        if (a->region[i].base != b->region[i].base || a->region[i].length != b->region[i].length ||
            a->region[i].type != b->region[i].type)
            return 1;
    return 0;
}

// Reads raw with the kernel (E820 entries when mb1_length is 0, else a Multiboot 1 mmap of that
// length) and with the model, sanitizes, and returns the first rule broken, or NULL. map gets the
// kernel's sanitized map, *res the Multiboot read result (0 for E820).
static const char *model_compare(const uint8_t *raw, uint32_t e820_count, uint32_t mb1_length, struct memmap *map, int *res)
{
    static struct model m;
    static struct memmap model_map;
    uint32_t dropped;

    map->count = 0;
    m.n = 0;
    *res = 0;
    if (mb1_length)
    {
        *res = memmap_from_multiboot1(map, raw, mb1_length);
        if (*res != model_from_multiboot1(&m, raw, mb1_length))
            return "Multiboot read result differs from the model's";
    }
    else if (memmap_from_e820(map, raw, e820_count) != model_from_e820(&m, raw, e820_count))
    {
        return "E820 entries left out for attribute bit 0 differ from the model's";
    }
    if (m.n <= MEMMAP_MAX)
    {
        if (map->count != (uint32_t)m.n)
            return "entry count differs from the model's";
        for (int i = 0; i < m.n; i++)
            if (map->region[i].base != m.e[i].base || map->region[i].base + map->region[i].length != m.e[i].end ||
                map->region[i].type != m.e[i].type)
                return "an entry differs from the model's";
    }
    dropped = memmap_sanitize(map);
    if (model_check(map, &m))
        return "sanitized map breaks a rule (order, overlap, merge, pages, coverage, holes)";
    if (m.n <= MEMMAP_MAX && ((int)dropped != model_sanitize(&m, &model_map) || model_differ(map, &model_map)))
        return "sanitized map differs from the model's";
    return 0;
}
