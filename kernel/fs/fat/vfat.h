#ifndef VFAT_H
#define VFAT_H

#include <stdint.h>

struct vfat_lfn
{
    char name[256];
    int length;
    uint8_t next;
    uint8_t checksum;
    uint8_t valid;
    uint8_t started;
};

uint8_t vfat_checksum(const uint8_t alias[11]);
int vfat_name_valid(const char *name);
void vfat_lfn_reset(struct vfat_lfn *state);
void vfat_lfn_feed(struct vfat_lfn *state, const uint8_t entry[32]);
int vfat_lfn_finish(struct vfat_lfn *state, const uint8_t alias[11]);
// Display only: nonprintable/OEM bytes (including NUL and first-byte 0x05) become '?'.
// NTRes case bits affect ASCII letters only. Matching never uses these substitutions.
void vfat_short_name(const uint8_t entry[32], char out[13]);
int vfat_short_match(const uint8_t entry[32], const char *name);

struct vfat_alias
{
    uint8_t base[8];
    uint8_t extension[3];
    uint8_t length;
    uint8_t extension_length;
    uint8_t direct;
    uint8_t lfn;
};

int vfat_alias_basis(const char *name, struct vfat_alias *basis);
int vfat_alias_candidate(const struct vfat_alias *basis, uint32_t tail, uint8_t alias[11]);
uint32_t vfat_alias_number(const struct vfat_alias *basis, const char *name);
// Capacity is in bytes; success returns the number of physical LFN entries (short entry excluded).
int vfat_lfn_encode(const char *name, const uint8_t alias[11], uint8_t *records, uint32_t capacity);

#endif
