#include "syscall.h"
#include "kernel.h"
#include "fs/file.h"
#include "fs/path.h"
#include "task/task.h"
#include "task/process.h"
#include "memory/heap/kheap.h"
#include "status.h"
#include "pledge.h"

#define FILE_TRANSFER_SIZE 4096

_Static_assert(RORTHOX_FILE_READ == FILE_MODE_READ && RORTHOX_FILE_WRITE == FILE_MODE_WRITE &&
    RORTHOX_FILE_APPEND == FILE_MODE_APPEND, "file modes must match the public interface");
_Static_assert(RORTHOX_SEEK_SET == SEEK_SET && RORTHOX_SEEK_CUR == SEEK_CUR &&
    RORTHOX_SEEK_END == SEEK_END, "seek origins must match the public interface");
_Static_assert(RORTHOX_FILE_STAT_READ_ONLY == FILE_STAT_READ_ONLY, "file stat flags must match");

SYSCALL_DEFINE2(file_open, struct user_ptr, path_address, int, mode)
{
    struct task *task = task_current();
    // Unsigned, as the mode always was: a negative mode is refused here, before any handle search.
    if ((uint32_t)mode > RORTHOX_FILE_APPEND)
    {
        return -EINVARG;
    }
    // A refused open ends the process here, before the path is read.
    pledge_check_open(SYSCALL_FILE_OPEN, mode);

    char path[RORTHOX_MAX_PATH];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_file_open_path, "file_open: buffer differs from syscalls.tbl");
    int res = process_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    // A trailing '/' asks for a directory: never creates a file, and a file gives -ENOTDIR. Long
    // names are refused first, as without it.
    int slash = path_cut_slash(path);
    if (slash && file_validate_path(path) < 0)
    {
        return -EINVARG;
    }
    fs_lock();
    res = slash ? file_directory_slash(path, 0) : 0;
    if (res == 0)
    {
        res = process_open_file(task->process, path, mode);
    }
    fs_unlock();
    return res;
}

// The checked user span stays valid through the transfer even when the call blocks on the disk:
// only this process's own syscalls change its mappings, and it is in this one. The access check
// and the transfer each take the filesystem lock; only this process can change its handle
// between them.
static int isr80h_file_transfer(int write, int handle, struct user_ptr address, unsigned int count)
{
    struct task *task = task_current();
    if (count > INT32_MAX)
    {
        return -EINVARG;
    }
    int fd = process_file_descriptor(task->process, handle);
    if (fd < 0)
    {
        return fd;
    }

    // A zero-byte operation checks access mode without touching the buffer or disk.
    int res = write ? file_write(fd, 0, 0) : file_read(fd, 0, 0);
    if (res < 0 || !count)
    {
        return res;
    }
    res = task_validate_user_span(task, address, count, !write);
    if (res < 0)
    {
        return res;
    }

    void *buffer = kmalloc(FILE_TRANSFER_SIZE);
    if (!buffer)
    {
        return -ENOMEM;
    }
    uint32_t chunk = count > FILE_TRANSFER_SIZE ? FILE_TRANSFER_SIZE : count;
    if (write)
    {
        res = task_copy_from_user(task, buffer, address, chunk);
        if (res == 0)
        {
            res = file_write(fd, buffer, chunk);
        }
    }
    else
    {
        res = file_read(fd, buffer, chunk);
        if (res > 0)
        {
            int copied = task_copy_to_user(task, address, buffer, res);
            if (copied < 0)
            {
                res = copied;
            }
        }
    }
    kfree(buffer);
    return res;
}

SYSCALL_DEFINE3(file_read, int, fd, struct user_ptr, buffer, unsigned int, count)
{
    return isr80h_file_transfer(0, fd, buffer, count);
}

SYSCALL_DEFINE3(file_write, int, fd, struct user_ptr, buffer, unsigned int, count)
{
    return isr80h_file_transfer(1, fd, buffer, count);
}

SYSCALL_DEFINE3(file_seek, int, handle, int, offset, int, whence)
{
    struct task *task = task_current();
    int fd = process_file_descriptor(task->process, handle);
    if (fd < 0)
    {
        return fd;
    }
    return file_seek(fd, offset, whence);
}

SYSCALL_DEFINE2(file_stat, int, handle, struct user_ptr, address)
{
    struct task *task = task_current();
    int fd = process_file_descriptor(task->process, handle);
    if (fd < 0)
    {
        return fd;
    }
    struct rorthox_file_stat out;
    int res = task_validate_user_span(task, address, sizeof(out), 1);
    if (res < 0)
    {
        return res;
    }
    struct file_stat stat;
    res = fstat(fd, &stat);
    if (res < 0)
    {
        return res;
    }
    out.flags = stat.flags;
    out.filesize = stat.filesize;
    return task_copy_to_user(task, address, &out, sizeof(out));
}

SYSCALL_DEFINE1(file_close, int, handle)
{
    struct task *task = task_current();
    return process_close_file(task->process, handle);
}
