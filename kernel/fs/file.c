#include "file.h"
#include "config.h"
#include "memory/memory.h"
#include "memory/heap/kheap.h"
#include "string/string.h"
#include "disk/disk.h"
#include "fat/fat16.h"
#include "status.h"
#include "include/kernel/tty.h"
#include "include/kernel/err.h"
#include "include/kernel/init.h"
#include "include/kernel/assert.h"
#include "task/task.h"
#include "interrupt/interrupt.h"

// Filesystem functionality

const struct filesystem *filesystems[RORTHOX_MAX_FILESYSTEMS]; // An array of fs pointers
struct file_descriptor *file_descriptors[RORTHOX_MAX_FILE_DESCRIPTORS];

// The filesystem lock (file.h). depth 0: free, owner unused.
static struct
{
    struct task *owner;
    int depth;
} fs_lock_state;
struct wait_queue fs_lock_waiters = WAIT_QUEUE_INIT;

void fs_lock(void)
{
    KASSERT(irqs_disabled());
    // An IRQ callback may run in the idle loop while current_task is a task that is blocked, so
    // task_current() is only the caller's own task outside callbacks.
    KASSERT(!irq_callback_running());
    struct task *task = task_current();
    if (fs_lock_state.depth == 0)
    {
        fs_lock_state.owner = task;
        fs_lock_state.depth = 1;
        return;
    }
    if (fs_lock_state.owner == task)
    {
        fs_lock_state.depth++;
        return;
    }
    if (!task)
    {
        PANIC("Filesystem lock wanted with no current task\n", __FILE__, __LINE__);
    }
    // fs_unlock makes the first waiter the owner before it wakes it.
    wait_queue_block(&fs_lock_waiters, 0);
    KASSERT(fs_lock_state.owner == task && fs_lock_state.depth == 1);
}

void fs_unlock(void)
{
    KASSERT(irqs_disabled());
    KASSERT(fs_lock_state.depth > 0 && fs_lock_state.owner == task_current());
    if (--fs_lock_state.depth)
    {
        return;
    }
    // Hand over, not free for all: a task that calls again at once queues behind the waiters.
    struct task *next = wake_up_one(&fs_lock_waiters);
    fs_lock_state.owner = next;
    fs_lock_state.depth = next ? 1 : 0;
}

int fs_lock_held_by(const struct task *task)
{
    return task && fs_lock_state.depth > 0 && fs_lock_state.owner == task;
}

struct task *fs_lock_owner(int *depth)
{
    *depth = fs_lock_state.depth;
    return fs_lock_state.depth ? fs_lock_state.owner : 0;
}

static const struct filesystem **fs_get_free_filesystem(void)
{
    int i;
    for (i = 0; i < RORTHOX_MAX_FILESYSTEMS; i++)
    {
        if (filesystems[i] == 0)
        {
            return &filesystems[i];
        }
    }

    return 0; // No free fs
}

void fs_insert_filesystem(const struct filesystem *filesystem)
{
    // Check if fs == 0, panic system
    const struct filesystem **fs;
    fs = fs_get_free_filesystem();
    if (!fs)
    {
        // Panic the system.
        print("Problem inserting filesystem\n");
        while(1) {}
    }

    // The loop above never ends, so fs is never null here.
    // cppcheck-suppress nullPointerRedundantCheck
    *fs = filesystem;
}

static void fs_static_load(void)
{
    fs_insert_filesystem(fat16_init());
}

static void fs_load(void)
{
    memset(filesystems, 0, sizeof(filesystems));
    fs_static_load();
}

// Registers FAT16; disk_search_and_init (a later level) resolves the disk's filesystem through it
int fs_init(void)
{
    memset(file_descriptors, 0, sizeof(file_descriptors));
    fs_load();
    return 0;
}
fs_initcall(fs_init);

static void file_free_descriptor(struct file_descriptor *desc)
{
    file_descriptors[desc->index - 1] = 0;
    kfree(desc);
}

static int file_new_descriptor(struct file_descriptor **desc_out)
{
    int res = -ENOMEM;
    int i;
    for (i = 0; i < RORTHOX_MAX_FILE_DESCRIPTORS; i++)
    {
        if (file_descriptors[i] == 0) // We found something to use
        {
            struct file_descriptor *desc = kzalloc(sizeof(struct file_descriptor));
            if (!desc)
            {
                break;
            }
            // Descriptors start at 1
            desc->index = i + 1;
            file_descriptors[i] = desc;
            *desc_out = desc;
            res = 0; // Everythign went O.K
            break;
        }
    }

    return res;
}

// Return the filedescriptor for the given file descriptor id
static struct file_descriptor *file_get_descriptor(int fd)
{
    if (fd <= 0 || fd > RORTHOX_MAX_FILE_DESCRIPTORS)
    {
        return 0; // invalid fs passed
    }

    // Descriptors start at 1
    int index = fd - 1;

    return file_descriptors[index];
}

const struct filesystem *fs_resolve(struct disk *disk)
{
    const struct filesystem *fs = 0;
    int i;
    fs_lock();
    for (i = 0; i < RORTHOX_MAX_FILESYSTEMS; i++)
    {
        if (filesystems[i] != 0 && filesystems[i]->resolve(disk) == 0)
        {
            fs = filesystems[i];
            break;
        }
    }
    fs_unlock();

    return fs;
}

static FILE_MODE file_get_mode_by_string(const char *str)
{
    FILE_MODE mode = FILE_MODE_INVALID;
    if (strncmp(str, "r", 1) == 0)
    {
        mode = FILE_MODE_READ;
    }
    else if (strncmp(str, "w", 1) == 0)
    {
        mode = FILE_MODE_WRITE;
    }
    else if (strncmp(str, "a", 1) == 0)
    {
        mode = FILE_MODE_APPEND;
    }
    return mode;
}

// It's the interface of opening a file.
// Its responsibale for locating the correct file system to open a file on.
static int file_open_status_policy(const char *filename, FILE_MODE mode, FILE_OPEN_POLICY policy)
{
    int res = 0;
    if (policy == FILE_OPEN_LEGACY && mode != FILE_MODE_READ && file_validate_path(filename) < 0)
    {
        return -EINVARG;
    }
    struct file_descriptor *desc = 0;
    struct path_root *root_path = policy == FILE_OPEN_LEGACY ? pathparser_parse(filename, NULL) :
        pathparser_parse_extended(filename, 0);
    if (IS_ERR(root_path))
    {
        return PTR_ERR(root_path);
    }
    if (!root_path)
    {
        res = -EINVARG;
        goto out;
    }

    // we cannot just have a root path 0:/ other than 0:/test.txt
    if (!root_path->first)
    {
        res = -EINVARG;
        goto out;
    }

    // Ensure the disk we are reading from exists
    struct disk *disk = disk_get(root_path->drive_no);
    // 1:/test.txt we dont have drive 1 in the system
    if (!disk)
    {
        res = -EIO;
        goto out;
    }

    if (!disk->filesystem)
    {
        res = -EIO;
        goto out;
    }

    if (mode == FILE_MODE_INVALID)
    {
        res = -EINVARG;
        goto out;
    }

    if (mode != FILE_MODE_READ)
    {
        res = file_new_descriptor(&desc);
        if (res < 0)
        {
            goto out;
        }
    }
    void *descriptor_private_data;
    if (policy == FILE_OPEN_LEGACY)
    {
        descriptor_private_data = disk->filesystem->open(disk, root_path->first, mode);
    }
    else
    {
        descriptor_private_data = disk->filesystem->open_policy ?
            disk->filesystem->open_policy(disk, root_path->first, mode, policy) : ERR_PTR(-EUNIMP);
    }
    if (IS_ERR(descriptor_private_data))
    {
        res = PTR_ERR(descriptor_private_data);
        goto out;
    }

    res = desc ? 0 : file_new_descriptor(&desc);
    if (res < 0)
    {
        disk->filesystem->close(descriptor_private_data);
        goto out;
    }

    desc->filesystem = disk->filesystem;
    desc->private = descriptor_private_data;
    desc->disk = disk;
    res = desc->index;

out:
    if (res < 0 && desc)
    {
        file_free_descriptor(desc);
    }
    if (policy == FILE_OPEN_LEGACY)
    {
        pathparser_free(root_path);
    }
    else
    {
        pathparser_free_extended(root_path);
    }
    return res;
}

int fopen_status(const char *filename, const char *mode_str)
{
    fs_lock();
    int res = file_open_status_policy(filename, file_get_mode_by_string(mode_str), FILE_OPEN_LEGACY);
    fs_unlock();
    return res;
}

int file_validate_path(const char *filename)
{
    if (!filename || strnlen(filename, RORTHOX_MAX_PATH) >= RORTHOX_MAX_PATH ||
        strncmp(filename, "0:/", 3) != 0)
    {
        return -EINVARG;
    }
    const char *p = filename + 3;
    do
    {
        int base = 0;
        int ext = 0;
        int dot = 0;
        while (*p && *p != '/')
        {
            unsigned char c = *p++;
            if (c == '.')
            {
                if (dot || !base)
                {
                    return -EINVARG;
                }
                dot = 1;
                continue;
            }
            if (c <= 0x20 || c >= 0x7F)
            {
                return -EINVARG;
            }
            const char *bad = "\"*+,:;<=>?[\\]|";
            for (int i = 0; bad[i]; i++)
            {
                if (c == (unsigned char)bad[i])
                {
                    return -EINVARG;
                }
            }
            if ((!dot && ++base > 8) || (dot && ++ext > 3))
            {
                return -EINVARG;
            }
        }
        if (!base || (dot && !ext))
        {
            return -EINVARG;
        }
        if (!*p)
        {
            return 0;
        }
        p++;
    } while (*p);
    return -EINVARG;
}

int file_open(const char *filename, FILE_MODE mode)
{
    // Locked in file_open_policy
    return file_open_policy(filename, mode, FILE_OPEN_LEGACY);
}

int file_path_is_root(const char *path)
{
    return path && isdigit(path[0]) && path[1] == ':' && path[2] == '/' && !path[3] &&
           disk_get(tonumericdigit(path[0]));
}

int file_open_policy(const char *filename, FILE_MODE mode, FILE_OPEN_POLICY policy)
{
    if (mode > FILE_MODE_APPEND || policy > FILE_OPEN_EXTENDED)
    {
        return -EINVARG;
    }
    // The root is a directory too, also for the legacy 8.3 rules, which never accept it.
    if (file_path_is_root(filename))
    {
        return -EISDIR;
    }
    if (policy == FILE_OPEN_LEGACY && file_validate_path(filename) < 0)
    {
        return -EINVARG;
    }
    fs_lock();
    int fd = file_open_status_policy(filename, mode, policy);
    if (fd > 0)
    {
        struct file_stat stat;
        int res = fstat(fd, &stat);
        if (res < 0)
        {
            fclose(fd);
            fd = res;
        }
    }
    fs_unlock();
    return fd;
}

int file_readdir(struct path_root *path, uint32_t cursor, struct rorthox_dirent *out)
{
    if (!path || !out)
    {
        return -EINVARG;
    }
    struct disk *disk = disk_get(path->drive_no);
    if (!disk || !disk->filesystem)
    {
        return -EIO;
    }
    fs_lock();
    int res = disk->filesystem->readdir ? disk->filesystem->readdir(disk, path->first, cursor, out) : -EUNIMP;
    fs_unlock();
    return res;
}

enum file_path_operation
{
    FILE_PATH_UNLINK,
    FILE_PATH_MKDIR,
    FILE_PATH_RMDIR
};

// Parses an extended path, runs one operation of its volume's filesystem on it (-EUNIMP when the
// filesystem has none, -EIO when there is no such disk or filesystem) and frees the path. The
// lock for file_unlink, file_mkdir and file_rmdir.
static int file_path_operation(const char *filename, enum file_path_operation operation)
{
    // The root always exists and is never removed by unlink; rmdir refuses it as before (-EINVARG).
    if (operation != FILE_PATH_RMDIR && file_path_is_root(filename))
    {
        return operation == FILE_PATH_UNLINK ? -EISDIR : -EEXIST;
    }
    struct path_root *root = pathparser_parse_extended(filename, 0);
    if (IS_ERR(root))
    {
        return PTR_ERR(root);
    }
    int res = -EIO;
    struct disk *disk = disk_get(root->drive_no);
    fs_lock();
    if (disk && disk->filesystem)
    {
        int (*function)(struct disk *disk, struct path_part *path) = 0;
        switch (operation)
        {
        case FILE_PATH_UNLINK:
            function = disk->filesystem->unlink;
            break;
        case FILE_PATH_MKDIR:
            function = disk->filesystem->mkdir;
            break;
        case FILE_PATH_RMDIR:
            function = disk->filesystem->rmdir;
            break;
        }
        res = function ? function(disk, root->first) : -EUNIMP;
    }
    fs_unlock();
    pathparser_free_extended(root);
    return res;
}

int file_unlink(const char *filename)
{
    return file_path_operation(filename, FILE_PATH_UNLINK);
}

int file_mkdir(const char *filename)
{
    return file_path_operation(filename, FILE_PATH_MKDIR);
}

int file_rmdir(const char *filename)
{
    return file_path_operation(filename, FILE_PATH_RMDIR);
}

int file_rename(const char *oldpath, const char *newpath)
{
    struct path_root *source = pathparser_parse_extended(oldpath, 0);
    if (IS_ERR(source))
    {
        return PTR_ERR(source);
    }
    struct path_root *destination = pathparser_parse_extended(newpath, 0);
    if (IS_ERR(destination))
    {
        pathparser_free_extended(source);
        return PTR_ERR(destination);
    }
    // No move between volumes.
    int res = -EINVARG;
    struct disk *disk = disk_get(source->drive_no);
    if (source->drive_no == destination->drive_no)
    {
        res = -EIO;
        if (disk && disk->filesystem)
        {
            fs_lock();
            res = disk->filesystem->rename ? disk->filesystem->rename(disk, source->first, destination->first) : -EUNIMP;
            fs_unlock();
        }
    }
    pathparser_free_extended(destination);
    pathparser_free_extended(source);
    return res;
}

int file_directory_exists(const char *path)
{
    struct path_root *root = pathparser_parse_extended(path, 1);
    if (IS_ERR(root))
    {
        return PTR_ERR(root);
    }
    // The root always is one.
    int res = 0;
    if (root->first)
    {
        res = -EIO;
        struct disk *disk = disk_get(root->drive_no);
        if (disk && disk->filesystem)
        {
            fs_lock();
            res = disk->filesystem->is_directory ? disk->filesystem->is_directory(disk, root->first) : -EUNIMP;
            fs_unlock();
        }
    }
    pathparser_free_extended(root);
    return res;
}

int file_directory_slash(const char *path, int missing_ok)
{
    int res = file_directory_exists(path);
    return res == -ENOENT && missing_ok ? 0 : res;
}

int file_read(int fd, void *buffer, uint32_t count)
{
    int res;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc || !desc->filesystem->read_bytes)
    {
        res = -EBADF;
    }
    else if (count > 0x7FFFFFFF || (count && !buffer))
    {
        res = -EINVARG;
    }
    else
    {
        res = desc->filesystem->read_bytes(desc->disk, desc->private, buffer, count);
    }
    fs_unlock();
    return res;
}

int file_write(int fd, const void *buffer, uint32_t count)
{
    int res;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc || !desc->filesystem->write_bytes)
    {
        res = -EBADF;
    }
    else if (count > 0x7FFFFFFF || (count && !buffer))
    {
        res = -EINVARG;
    }
    else
    {
        res = desc->filesystem->write_bytes(desc->disk, desc->private, buffer, count);
    }
    fs_unlock();
    return res;
}

int file_seek(int fd, int offset, FILE_SEEK_MODE whence)
{
    int res;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc || !desc->filesystem->seek_signed)
    {
        res = -EBADF;
    }
    else
    {
        res = desc->filesystem->seek_signed(desc->private, offset, whence);
    }
    fs_unlock();
    return res;
}

int fopen(const char *filename, const char *mode_str)
{
    // Locked in fopen_status
    int res = fopen_status(filename, mode_str);
    // fopen shouldnt return negative values
    if (res < 0)
        res = 0;
    
    return res;
}

int fstat(int fd, struct file_stat *stat)
{
    int res = 0;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc)
    {
        res = -EIO;
        goto out;
    }

    res = desc->filesystem->stat(desc->disk, desc->private, stat);

out:
    fs_unlock();
    return res;
}

int fclose(int fd)
{
    int res = 0;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc)
    {
        res = -EIO;
        goto out;
    }

    res = desc->filesystem->close(desc->private);
    if (res == RORTHOX_ALL_OK)
    {
        file_free_descriptor(desc);
    }

out:
    fs_unlock();
    return res;
}

int fseek(int fd, int offset, FILE_SEEK_MODE whence)
{
    int res = 0;
    fs_lock();
    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc)
    {
        res = -EIO;
        goto out;
    }

    res = desc->filesystem->seek(desc->private, offset, whence);
    
out:
    fs_unlock();
    return res;
}

int fread(void *ptr, uint32_t size, uint32_t nmemb, int fd)
{
    int res = 0;
    fs_lock();
    if (size == 0 || nmemb == 0 || fd < 1)
    {
        res = -EINVARG;
        goto out;
    }

    struct file_descriptor *desc = file_get_descriptor(fd);
    if (!desc)
    {
        res = -EINVARG;
        goto out;
    }

    res = desc->filesystem->read(desc->disk, desc->private, size, nmemb, (char*) ptr);
out:
    fs_unlock();
    return res;
}



/*
Test


Test GDB:
    1. add-symbol-file ../build/kernelfull.o 0x0100000
    2. target remote | qemu-system-i386 -hda ./os.bin -S -gdb stdio
    3. break fat16_resolve
    4. c
*/