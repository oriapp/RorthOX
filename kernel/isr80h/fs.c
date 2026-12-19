#include "syscall.h"
#include "fs/file.h"
#include "fs/path.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "status.h"
#include "rorthox/file.h"
#include "pledge.h"
#include "string/string.h"
#include "include/kernel/klog.h"

SYSCALL_DEFINE3(readdir, struct user_ptr, path_address, uint32_t, cursor, struct user_ptr, address)
{
    struct task *task = task_current();
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_readdir_path, "readdir: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    struct path_root *root = pathparser_parse_extended(path, 1);
    if (IS_ERR(root))
    {
        return PTR_ERR(root);
    }
    struct rorthox_dirent out;
    // Validate the whole output before any directory traversal, even at EOF. The traversal may
    // block on the disk; only this process's own syscalls change its mappings meanwhile.
    res = task_validate_user_span(task, address, sizeof(out), 1);
    if (res == 0)
    {
        res = file_readdir(root, cursor, &out);
        if (res > 0)
        {
            int copied = task_copy_to_user(task, address, &out, sizeof(out));
            if (copied < 0)
            {
                res = copied;
            }
        }
    }
    pathparser_free_extended(root);
    return res;
}

SYSCALL_DEFINE2(open_long, struct user_ptr, path_address, int, mode)
{
    struct task *task = task_current();
    // Unsigned, as the mode always was: a negative mode is refused here, before any handle search.
    if ((uint32_t)mode > RORTHOX_FILE_APPEND)
    {
        return -EINVARG;
    }
    // A refused open ends the process here, before the path is read.
    pledge_check_open(SYSCALL_OPEN_LONG, mode);
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_open_long_path, "open_long: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    return process_open_file_policy(task->process, path, mode, FILE_OPEN_EXTENDED);
}

SYSCALL_DEFINE1(unlink, struct user_ptr, path_address)
{
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_unlink_path, "unlink: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task_current(), path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    return file_unlink(path);
}

SYSCALL_DEFINE1(mkdir, struct user_ptr, path_address)
{
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_mkdir_path, "mkdir: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task_current(), path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    return file_mkdir(path);
}

SYSCALL_DEFINE1(rmdir, struct user_ptr, path_address)
{
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_rmdir_path, "rmdir: buffer differs from syscalls.tbl");
    int res = task_copy_path_from_user(task_current(), path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    return file_rmdir(path);
}

SYSCALL_DEFINE2(rename, struct user_ptr, old_address, struct user_ptr, new_address)
{
    struct task *task = task_current();
    // Both paths are copied before any lookup, so a bad second path changes nothing.
    char oldpath[RORTHOX_FS_PATH_MAX];
    char newpath[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(oldpath) == SYSCALL_STRMAX_rename_oldpath && sizeof(newpath) == SYSCALL_STRMAX_rename_newpath,
                   "rename: buffers differ from syscalls.tbl");
    int res = task_copy_path_from_user(task, old_address, oldpath, sizeof(oldpath));
    if (res == 0)
    {
        res = task_copy_path_from_user(task, new_address, newpath, sizeof(newpath));
    }
    if (res < 0)
    {
        return res;
    }
    return file_rename(oldpath, newpath);
}

SYSCALL_DEFINE1(chdir, struct user_ptr, path_address)
{
    struct task *task = task_current();
    char path[RORTHOX_FS_PATH_MAX];
    _Static_assert(sizeof(path) == SYSCALL_STRMAX_chdir_path, "chdir: buffer differs from syscalls.tbl");
    int res = process_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return res;
    }
    // Empty components and a trailing '/' survive the resolver: refused here, before the store's assert.
    if (!path_is_normal(path))
    {
        return -EINVARG;
    }
    res = file_directory_exists(path);
    if (res < 0)
    {
        return res;
    }
    process_set_cwd(task->process, path);
    klog_debug("proc", "pid %d cwd %s", task->process->pid, path);
    return 0;
}

// All of size is checked, also when the directory needs less: a buffer the process can't write
// is refused whatever the directory is.
SYSCALL_DEFINE2(getcwd, struct user_ptr, buf, unsigned int, size)
{
    struct task *task = task_current();
    if (size == 0)
    {
        return -EINVARG;
    }
    int res = task_validate_user_span(task, buf, size, 1);
    if (res < 0)
    {
        return res;
    }
    const char *cwd = task->process->cwd;
    uint32_t length = strnlen(cwd, sizeof(task->process->cwd)) + 1;
    if (size < length)
    {
        return -EINVARG;
    }
    res = task_copy_to_user(task, buf, cwd, length);
    if (res < 0)
    {
        return res;
    }
    return (int)length;
}
