#ifndef FILE_H
#define FILE_H
#include "pparser.h"
#include "policy.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int FILE_SEEK_MODE;

enum {
    SEEK_SET,
    SEEK_CUR,
    SEEK_END
};

typedef unsigned int FILE_MODE;

enum
{
    FILE_MODE_READ,
    FILE_MODE_WRITE,
    FILE_MODE_APPEND,
    FILE_MODE_INVALID
};

enum
{
    FILE_STAT_READ_ONLY = 0b00000001
};

typedef unsigned int FILE_STAT_FLAGS;

struct disk;
struct rorthox_dirent;
typedef void*(*FS_OPEN_FUNCTION)(struct disk *disk, struct path_part *path, FILE_MODE mode);
typedef int (*FS_READ_FUNCTION)(struct disk *disk, void *private, uint32_t size, uint32_t nmemb, char *out);
typedef int (*FS_RESOLVE_FUNCTION)(struct disk *disk);

typedef int (*FS_CLOSE_FUNCTION)(void *private);

typedef int (*FS_SEEK_FUNCTION)(void *private, uint32_t offset, FILE_SEEK_MODE seek_mode);

struct file_stat
{
    FILE_STAT_FLAGS flags;
    uint32_t filesize;
};

typedef int (*FS_STAT_FUNCTION)(struct disk *disk, void *private, struct file_stat *stat);

struct filesystem
{
    // Filesystem should return zero from resolve if the provided disk in using its filesystem
    FS_RESOLVE_FUNCTION resolve;
    FS_OPEN_FUNCTION open;
    void *(*open_policy)(struct disk *disk, struct path_part *path, FILE_MODE mode, FILE_OPEN_POLICY policy);
    FS_READ_FUNCTION read;
    FS_SEEK_FUNCTION seek;
    FS_STAT_FUNCTION stat;
    // Must not fail: process.c clears the handle first; fclose frees the descriptor only on success.
    FS_CLOSE_FUNCTION close;
    int (*read_bytes)(struct disk *disk, void *private, void *out, uint32_t count);
    int (*write_bytes)(struct disk *disk, void *private, const void *in, uint32_t count);
    int (*seek_signed)(void *private, int offset, FILE_SEEK_MODE whence);
    int (*readdir)(struct disk *disk, struct path_part *path, uint32_t cursor, struct rorthox_dirent *out);
    int (*unlink)(struct disk *disk, struct path_part *path);
    int (*mkdir)(struct disk *disk, struct path_part *path);
    int (*rmdir)(struct disk *disk, struct path_part *path);
    int (*rename)(struct disk *disk, struct path_part *source, struct path_part *destination);
    // 0 if path (never the root) names a directory, -ENOENT if nothing has that name, -ENOTDIR for a file.
    int (*is_directory)(struct disk *disk, struct path_part *path);
    const char *name;
};

struct file_descriptor
{
    // The descriptor index
    int index;
    const struct filesystem *filesystem;
    
    // Private data for internal file descriptor
    void *private;

    // The disk that the file descriptor should be used on
    struct disk *disk;
};


int fs_init(void);
int fopen(const char *filename, const char *mode_str);
int fopen_status(const char *filename, const char *mode_str);
int fseek(int fd, int offset, FILE_SEEK_MODE whence);
int fread(void *ptr, uint32_t size, uint32_t nmemb, int fd);
int fstat(int fd, struct file_stat *stat);
int fclose(int fd);
// Strict paths and byte counts for the file interface; buffers are kernel addresses.
int file_open(const char *filename, FILE_MODE mode);
int file_open_policy(const char *filename, FILE_MODE mode, FILE_OPEN_POLICY policy);
int file_read(int fd, void *buffer, uint32_t count);
int file_write(int fd, const void *buffer, uint32_t count);
int file_seek(int fd, int offset, FILE_SEEK_MODE whence);
int file_validate_path(const char *filename);
// 1 if <path> (kernel address) is exactly the root `<digit>:/` of a drive that exists, else 0. No disk
// I/O and no lock: open (-EISDIR), unlink (-EISDIR), mkdir (-EEXIST) and spawn (-EISDIR) refuse it.
int file_path_is_root(const char *path);
// A validated extended path (root allowed) and kernel output buffer.
int file_readdir(struct path_root *path, uint32_t cursor, struct rorthox_dirent *out);
// Removes a file by its extended path (kernel address); syntax is checked before any lookup.
int file_unlink(const char *filename);
// Creates one directory by its extended path (kernel address); syntax is checked before any lookup.
int file_mkdir(const char *filename);
// Removes an empty directory by its extended path (kernel address); syntax is checked before any lookup.
int file_rmdir(const char *filename);
// Renames or moves a file or directory to the complete new name (both extended paths, kernel
// addresses, one volume); both are checked before any lookup.
int file_rename(const char *oldpath, const char *newpath);
// 0 if the extended path (kernel address, the root allowed) names an existing directory; -ENOENT,
// -ENOTDIR for a file, -EINVARG for a path the extended parser refuses.
int file_directory_exists(const char *path);
// The path syscalls' trailing '/', which the caller cut off <path> (path_cut_slash): it asks for a
// directory. 0 when <path> names one, or names nothing and <missing_ok> (mkdir, a rename's new
// name); else the error of file_directory_exists() (-ENOTDIR for a file, -ENOENT for nothing).
// Callers that change the disk hold fs_lock across this and the operation, so the answer still holds.
int file_directory_slash(const char *path, int missing_ok);

void fs_insert_filesystem(const struct filesystem *filesystem);
const struct filesystem *fs_resolve(struct disk *disk);

// The filesystem lock: one task at a time in the VFS, the filesystems and the disk driver. Every
// public function above that reaches a filesystem or the disk takes it; a caller that needs
// several calls to be one step (a program load) holds it around them. It is recursive for its
// owner, the task_current() that took it (NULL while the kernel boots). A task that finds it
// taken blocks on fs_lock_waiters, and fs_unlock hands it to the first waiter, so waiters get it
// in the order they came. While holding it a task blocks only in a disk wait (deadline), and it
// never returns to ring 3, exits or is freed with it (task.c checks). IF=0, never from an IRQ
// callback; contention with no current task panics.
struct task;
struct wait_queue;
void fs_lock(void);
void fs_unlock(void);
// 1 when task holds the lock (never for NULL).
int fs_lock_held_by(const struct task *task);
// The owner (NULL when free, or held while the kernel boots) and the depth, 0 when free.
struct task *fs_lock_owner(int *depth);
extern struct wait_queue fs_lock_waiters;

#ifdef __cplusplus
}
#endif

#endif // !FILE_H