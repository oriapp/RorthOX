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

// Start with cursor 0; returns the next cursor, 0 at end, or a negative error.
// Errors and EOF leave out unchanged. Restart at 0 after changing the directory.
int rorthox_readdir(const char *path, uint32_t cursor, struct rorthox_dirent *out);

// Absolute 0:/ paths. WRITE truncates or creates; APPEND creates or writes at the current EOF.
int rorthox_open(const char *path, int mode);
// ASCII long names, paths up to 259 characters; creation may grow a subdirectory.
int rorthox_open_long(const char *path, int mode);
// Removes a file (never a directory) by its short or ASCII long name; refused while it is open.
int rorthox_unlink(const char *path);
// Creates one directory (short or ASCII long name) in an existing directory; no missing parents.
int rorthox_mkdir(const char *path);
// Removes an empty directory (only `.` and `..` left) by its short or ASCII long name; never the root.
int rorthox_rmdir(const char *path);
// Renames or moves a file or directory to the complete new name; never replaces an existing name.
// Not atomic: an interruption can lose the name (see the README).
int rorthox_rename(const char *oldpath, const char *newpath);
// Byte counts, at most 4096 per call. Larger requests may return short counts; loop to finish.
int rorthox_read(int fd, void *buffer, unsigned int count);
int rorthox_write(int fd, const void *buffer, unsigned int count);
// Returns the new position, restricted to 0..filesize.
int rorthox_seek(int fd, int offset, int whence);
int rorthox_stat(int fd, struct rorthox_file_stat *out);
int rorthox_close(int fd);

#endif
