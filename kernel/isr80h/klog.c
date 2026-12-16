#include "syscall.h"
#include "task/task.h"
#include "status.h"
#include "include/kernel/klog.h"

// The most a call copies, NUL included. On the entry stack, never sized by len.
#define KLOG_READ_MAX 256
_Static_assert(KLOG_READ_MAX >= KLOG_LINE_MAX + 1, "a whole line and its NUL must fit");

// Stack items: the cursor's address (in/out), the buffer and its length. Both user spans are
// checked before the ring is read, so a bad buffer is refused even at the end of the log, and
// nothing is written on an error. IF=0 and kernel CR3 keep the checked spans stable.
SYSCALL_DEFINE3(klog_read, struct user_ptr, cursor_address, struct user_ptr, buffer, unsigned int, len)
{
    struct task *task = task_current();
    if (len < 2)
    {
        return -EINVARG;
    }
    uint32_t size = len > KLOG_READ_MAX ? KLOG_READ_MAX : len;

    uint32_t cursor;
    int res = task_validate_user_span(task, cursor_address, sizeof(cursor), 1);
    if (res < 0)
    {
        return res;
    }
    res = task_validate_user_span(task, buffer, size, 1);
    if (res < 0)
    {
        return res;
    }
    res = task_copy_from_user(task, &cursor, cursor_address, sizeof(cursor));
    if (res < 0)
    {
        return res;
    }

    char out[KLOG_READ_MAX];
    uint32_t copied = klog_copy_cut(&cursor, out, size - 1);
    out[copied] = 0;
    // Only the bytes filled and the NUL: the rest of out is old stack.
    res = task_copy_to_user(task, buffer, out, copied + 1);
    if (res < 0)
    {
        return res;
    }
    res = task_copy_to_user(task, cursor_address, &cursor, sizeof(cursor));
    if (res < 0)
    {
        return res;
    }
    return copied;
}
