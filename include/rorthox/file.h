#ifndef RORTHOX_FILE_H
#define RORTHOX_FILE_H

#include <stdint.h>
#include <stddef.h>
#include "status.h"

#define RORTHOX_FILE_READ 0
#define RORTHOX_FILE_WRITE 1
#define RORTHOX_FILE_APPEND 2
#define RORTHOX_SEEK_SET 0
#define RORTHOX_SEEK_CUR 1
#define RORTHOX_SEEK_END 2
#define RORTHOX_FILE_STAT_READ_ONLY 1
#define RORTHOX_FILE_MAX_OPEN 16

struct rorthox_file_stat
{
    uint32_t flags;
    uint32_t filesize;
};

_Static_assert(sizeof(struct rorthox_file_stat) == 8, "file stat must be 8 bytes");
_Static_assert(offsetof(struct rorthox_file_stat, flags) == 0, "file stat flags must be at 0");
_Static_assert(offsetof(struct rorthox_file_stat, filesize) == 4, "file stat size must be at 4");

struct rorthox_dirent
{
    uint32_t filesize;
    uint32_t attributes;
    char name[256];
    char short_name[13];
    uint8_t reserved[3];
};

_Static_assert(sizeof(struct rorthox_dirent) == 280, "directory entry size");
_Static_assert(offsetof(struct rorthox_dirent, filesize) == 0, "directory entry filesize");
_Static_assert(offsetof(struct rorthox_dirent, attributes) == 4, "directory entry attributes");
_Static_assert(offsetof(struct rorthox_dirent, name) == 8, "directory entry name");
_Static_assert(offsetof(struct rorthox_dirent, short_name) == 264, "directory entry alias");
_Static_assert(offsetof(struct rorthox_dirent, reserved) == 277, "directory entry reserved");

#endif
