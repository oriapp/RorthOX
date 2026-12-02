#include "fs.h"
#include "fs/file.h"
#include "task/task.h"
#include "task/process.h"
#include "kernel.h"
#include "status.h"
#include "../../include/rorthox/file.h"

void *isr80h_command_readdir(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t path_word = 0, cursor = 0, address_word = 0;
    if (task_get_stack_item(task, 0, &path_word) < 0 ||
        task_get_stack_item(task, 1, &cursor) < 0 || task_get_stack_item(task, 2, &address_word) < 0)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr path_address = user_ptr_from_word(path_word);
    struct user_ptr address = user_ptr_from_word(address_word);
    char path[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return ERROR(res);
    }
    struct path_root *root = pathparser_parse_extended(path, 1);
    if (ISERR(root))
    {
        return root;
    }
    struct rorthox_dirent out;
    // IF=0 and kernel CR3: validate the whole output before any directory traversal, even at EOF.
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
    return ERROR(res);
}

void *isr80h_command_open_long(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t path_word = 0, mode = 0;
    if (task_get_stack_item(task, 0, &path_word) < 0 ||
        task_get_stack_item(task, 1, &mode) < 0 || mode > RORTHOX_FILE_APPEND)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr path_address = user_ptr_from_word(path_word);
    char path[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return ERROR(res);
    }
    return ERROR(process_open_file_policy(task->process, path, mode, FILE_OPEN_EXTENDED));
}

void *isr80h_command_unlink(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t path_word = 0;
    if (task_get_stack_item(task, 0, &path_word) < 0)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr path_address = user_ptr_from_word(path_word);
    char path[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return ERROR(res);
    }
    return ERROR(file_unlink(path));
}

void *isr80h_command_mkdir(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t path_word = 0;
    if (task_get_stack_item(task, 0, &path_word) < 0)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr path_address = user_ptr_from_word(path_word);
    char path[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return ERROR(res);
    }
    return ERROR(file_mkdir(path));
}

void *isr80h_command_rmdir(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t path_word = 0;
    if (task_get_stack_item(task, 0, &path_word) < 0)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr path_address = user_ptr_from_word(path_word);
    char path[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, path_address, path, sizeof(path));
    if (res < 0)
    {
        return ERROR(res);
    }
    return ERROR(file_rmdir(path));
}

void *isr80h_command_rename(struct interrupt_frame *frame)
{
    struct task *task = task_current();
    uint32_t old_word = 0, new_word = 0;
    if (task_get_stack_item(task, 0, &old_word) < 0 || task_get_stack_item(task, 1, &new_word) < 0)
    {
        return ERROR(-EINVARG);
    }
    struct user_ptr old_address = user_ptr_from_word(old_word);
    struct user_ptr new_address = user_ptr_from_word(new_word);
    // Both paths are copied before any lookup, so a bad second path changes nothing.
    char oldpath[RORTHOX_FS_PATH_MAX];
    char newpath[RORTHOX_FS_PATH_MAX];
    int res = task_copy_path_from_user(task, old_address, oldpath, sizeof(oldpath));
    if (res == 0)
    {
        res = task_copy_path_from_user(task, new_address, newpath, sizeof(newpath));
    }
    if (res < 0)
    {
        return ERROR(res);
    }
    return ERROR(file_rename(oldpath, newpath));
}
