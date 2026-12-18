/*
 * Host stand-in for the kernel heap, used by the host checks in scripts/tests/host/.
 *
 * kzalloc/kmalloc/kfree hand out memory from one area below 2 GiB, so a pointer survives the
 * kernel's 32-bit casts on a 64-bit host. Freed memory is never reused: it is
 * filled with KALLOC_POISON, and kalloc_poison_errors() finds later writes to it. Every call is
 * counted, and kalloc_fail_at(n) makes the n-th allocation call return NULL. Built with
 * AddressSanitizer, everything but the live blocks is poisoned and blocks have a gap of 16 bytes
 * between them: an access past a block, or to a freed one, is a report.
 */
#ifndef HOST_KALLOC_H
#define HOST_KALLOC_H

#include <stddef.h>

#define KALLOC_POISON 0xA5

void kalloc_init(void);
// Start every later allocation on a multiple of align bytes (a power of two; kalloc_init sets 16).
// 4096 gives page-aligned blocks like the kernel heap.
void kalloc_set_alignment(size_t align);
// Make allocation call number n (counted from 1 since kalloc_init) return NULL. 0 = never.
void kalloc_fail_at(int n);
// 1 if the chosen allocation call happened (and returned NULL).
int kalloc_failed(void);
// Allocation calls so far (kzalloc and kmalloc).
int kalloc_calls(void);
// 1 if an allocation was refused because the test arena (or its table of blocks) was full, since kalloc_init.
int kalloc_exhausted(void);
// Bytes handed out since kalloc_init (each size rounded up to 16, freed ones included).
size_t kalloc_handed_out(void);
// Allocations not freed yet.
int kalloc_live(void);
// 1 if ptr is the start of a live allocation.
int kalloc_is_live(const void *ptr);
// Size of the live allocation at ptr, -1 if there is none.
long kalloc_size(const void *ptr);
// Live allocation number i (0 = oldest live one), NULL past the end.
void *kalloc_live_at(int i);
// Store in bases (at most max) the starts of the live allocations that overlap [start, end),
// oldest first, in one pass. Returns how many were stored.
int kalloc_live_overlapping(const void *start, const void *end, void **bases, int max);
// Frees of something that isn't a live allocation (double free, bad pointer).
int kalloc_bad_frees(void);
// Freed allocations that were written to after kfree.
int kalloc_poison_errors(void);
// Name of the function that made allocation call n (needs -rdynamic), or "?".
const char *kalloc_caller(int n);
// Fill the next <bytes> bytes after the last allocation with copies of <pattern> (<size> bytes),
// like stale data that a read past the end of an allocation would see. Call after kalloc_init().
void kalloc_fill_unused(const void *pattern, size_t size, size_t bytes);

// Guarded allocation: the next allocation of exactly <size> bytes gets pages of its own outside
// the arena, between two unreadable pages, starting right after the lower one
// (KALLOC_GUARD_BELOW) or ending right before the upper one (KALLOC_GUARD_ABOVE). Any access
// just before or past it is a SIGSEGV. Call after kalloc_init(); KALLOC_GUARD_NONE turns it off.
#define KALLOC_GUARD_NONE 0
#define KALLOC_GUARD_BELOW 1
#define KALLOC_GUARD_ABOVE 2
void kalloc_guard_next(size_t size, int where);
// The allocation call number (as for kalloc_caller) that got the guard pages, 0 if none did.
int kalloc_guard_call(void);

void *kzalloc(size_t size);
void *kmalloc(size_t size);
void kfree(void *ptr);

#endif
