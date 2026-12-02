/*
 * Syscall 25 (open with an ASCII long name): the real handler (kernel/isr80h/fs.c), the real
 * process handle table (kernel/task/process.c), the VFS (file.c, pparser.c), fat16.c and vfat.c on
 * the image disk model (fat-image.c). Only the user-memory primitives are stand-ins: the two stack
 * operands and the copy of the path into the handler's own buffer, which fail or succeed as the
 * case says and must be asked for exactly 260 bytes (RORTHOX_FS_PATH_MAX).
 *
 * argv[1] is an image made by scripts/tests/lib/open-long-image.py: the directory full (one
 * cluster, every slot used), the directory d, the read-only file RO.TXT and the volume label
 * RORTHOX in the root. The numbers below come from that layout and from the handler's contract
 * (operand and path copy first, then the handle, then the path syntax, then the file system),
 * not from reading the code.
 */
#include "host.h"
#include "kalloc.h"
#include "fat-image.h"
#include "task/task.h"
#include "task/process.h"
#include "isr80h/syscall.h"
#include "fs/file.h"
#include "disk/disk.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "status.h"
#include "memory/memory.h"
#include "string/string.h"
#include "rorthox/file.h"

static struct task current;
static struct process process;
static uint32_t args[2];
static const char *input;
static int fail_scalar = -1, fail_copy, copies, opens, forced, checks, failures;
static void *(*original)(struct disk *, struct path_part *, FILE_MODE, FILE_OPEN_POLICY);
static const struct filesystem *original_fs;
static struct filesystem hooked_fs;

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

struct task *task_current(void) { return &current; }
int task_get_stack_item(struct task *task, int index, uint32_t *value)
{
    CHECK(task == &current && index >= 0 && index < 2);
    if (index == fail_scalar) return -EINVARG;
    *value = args[index];
    return 0;
}
int task_copy_path_from_user(struct task *task, struct user_ptr address, char *out, uint32_t max)
{
    copies++;
    CHECK(task == &current && address.addr == 0x1234 && max == 260);
    if (fail_copy) return -EINVARG;
    // Like the real copy: a path with no NUL in its 260 bytes is refused.
    if (strlen(input) >= max) return -EINVARG;
    strncpy(out, input, max);
    return 0;
}
// Stands in for the file system's open to see what the handle table asks for.
static void *hook(struct disk *disk, struct path_part *path, FILE_MODE mode, FILE_OPEN_POLICY policy)
{
    opens++;
    CHECK(policy == FILE_OPEN_EXTENDED && path && mode == args[1]);
    if (forced) return ERR_PTR(forced);
    return original(disk, path, mode, policy);
}
static void hook_on(void)
{
    disk_get(0)->filesystem = &hooked_fs;
}
static void hook_off(void)
{
    disk_get(0)->filesystem = original_fs;
}
// One syscall 25 call. copies and opens count what it reached.
static int call(const char *path, int mode)
{
    input = path;
    args[0] = 0x1234;
    args[1] = (uint32_t)mode;
    copies = opens = 0;
    return (int)syscall_entry_open_long();
}
static int slots_free(void)
{
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++) if (process.files[i] != 0) return 0;
    return 1;
}
static void path_of(char *out, const char *prefix, int total)
{
    int n = (int)strlen(prefix);
    memcpy(out, prefix, n);
    for (int i = n; i < total - 4; i++) out[i] = 'a';
    memcpy(out + total - 4, ".txt", 5);
}

int main(int argc, char **argv)
{
    if (argc != 2) { printf("usage: file-open-long <image>\n"); return 2; }
    fimg_open(argv[1]);
    CHECK(fimg_mount() == 0);
    current.process = &process;
    original_fs = disk_get(0)->filesystem;
    original = original_fs->open_policy;
    // The filesystem's table is const: the hook goes into a copy the disk points at.
    hooked_fs = *original_fs;
    hooked_fs.open_policy = hook;
    int live = kalloc_live();

    // Operands, the path copy and the mode come first: nothing else is reached.
    hook_on();
    for (int s = 0; s < 2; s++)
    {
        fail_scalar = s;
        CHECK(call("0:/Long host name.txt", RORTHOX_FILE_WRITE) == -EINVARG && copies == 0 && opens == 0);
    }
    fail_scalar = -1;
    fail_copy = 1;
    CHECK(call("0:/Long host name.txt", RORTHOX_FILE_WRITE) == -EINVARG && copies == 1 && opens == 0);
    fail_copy = 0;
    CHECK(call("0:/Long host name.txt", 3) == -EINVARG && copies == 0 && opens == 0);
    CHECK(call("0:/Long host name.txt", -1) == -EINVARG && copies == 0 && opens == 0);
    CHECK(call("0:/Long host name.txt", 0x80000001) == -EINVARG && copies == 0 && opens == 0);

    // A refusal from below reaches the caller unchanged and leaves the slot free and the heap as it was.
    int errors[] = { -EUNIMP, -ENOMEM, -ENOENT, -ERDONLY, -EIO, -ENOSPC };
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); i++)
    {
        forced = errors[i];
        CHECK(call("0:/Long host name.txt", RORTHOX_FILE_WRITE) == errors[i] && opens == 1 && copies == 1);
        CHECK(slots_free() && kalloc_live() == live);
    }
    forced = 0;

    // The old entry point keeps its rules, and 25 forwards the extended policy (the hook checks it).
    hook_off();
    CHECK(process_open_file(&process, "0:/Long host name.txt", RORTHOX_FILE_WRITE) == -EINVARG);
    CHECK(process_open_file(&process, "0:/full/NEW.TXT", RORTHOX_FILE_WRITE) == -ENOSPC);
    CHECK(slots_free() && kalloc_live() == live);
    hook_on();
    CHECK(call("0://bad", RORTHOX_FILE_WRITE) == -EINVARG && copies == 1 && opens == 0 && slots_free());
    CHECK(call("0:/Long host name.txt", RORTHOX_FILE_WRITE) == 1 && opens == 1 && copies == 1);
    CHECK(process.files[0] > 0 && process_close_file(&process, 1) == 0 && slots_free());
    for (int mode = 0; mode <= 2; mode++)
    {
        CHECK(call("0:/Long host name.txt", mode) == 1 && opens == 1);
        CHECK(process_close_file(&process, 1) == 0);
    }
    CHECK(kalloc_live() == live);

    // Directories and the volume label (every mode), the read-only file, a missing file.
    hook_off();
    const char *directories[] = { "0:/", "0:/full", "0:/FULL", "0:/d", "0:/D" };
    for (unsigned i = 0; i < 5; i++)
        for (int mode = 0; mode <= 2; mode++)
        {
            CHECK(call(directories[i], mode) == -EINVARG);
            CHECK(slots_free() && kalloc_live() == live);
        }
    const char *label_names[] = { "0:/RORTHOX", "0:/rorthox", "0:/Rorthox" };
    for (unsigned i = 0; i < 3; i++)
    {
        CHECK(call(label_names[i], RORTHOX_FILE_READ) == -ENOENT);
        CHECK(call(label_names[i], RORTHOX_FILE_WRITE) == -EISTKN);
        CHECK(call(label_names[i], RORTHOX_FILE_APPEND) == -EISTKN);
        CHECK(slots_free() && kalloc_live() == live);
    }
    CHECK(call("0:/d/RORTHOX", RORTHOX_FILE_READ) == -ENOENT);
    CHECK(call("0:/RO.TXT", RORTHOX_FILE_WRITE) == -ERDONLY && call("0:/ro.txt", RORTHOX_FILE_APPEND) == -ERDONLY);
    CHECK(call("0:/Missing long name.txt", RORTHOX_FILE_READ) == -ENOENT && call("0:/missing/x.txt", RORTHOX_FILE_WRITE) == -ENOENT);
    CHECK(call("0:/.", RORTHOX_FILE_READ) == -EINVARG && call("0:/..", RORTHOX_FILE_WRITE) == -EINVARG);
    CHECK(call("0:/d/..", RORTHOX_FILE_READ) == -EINVARG && call("0:/d/.", RORTHOX_FILE_APPEND) == -EINVARG);
    CHECK(slots_free() && kalloc_live() == live);
    // READ of the read-only file works; its content is untouched by the refused modes.
    int fd = call("0:/RO.TXT", RORTHOX_FILE_READ);
    char text[16] = { 0 };
    CHECK(fd == 1 && fread(text, 1, 10, process_file_descriptor(&process, fd)) == 10 && memcmp(text, "read only\n", 10) == 0);
    CHECK(process_close_file(&process, fd) == 0);

    // A 259-character path (the longest) creates and reopens; the unterminated 260 bytes never reach the VFS.
    char path[300];
    path_of(path, "0:/d/", 259);
    CHECK(strlen(path) == 259);
    hook_on();
    CHECK(call(path, RORTHOX_FILE_WRITE) == 1 && copies == 1 && opens == 1);
    CHECK(process_close_file(&process, 1) == 0);
    hook_off();
    CHECK(call(path, RORTHOX_FILE_READ) == 1 && process_close_file(&process, 1) == 0);
    fail_copy = 1;
    CHECK(call(path, RORTHOX_FILE_READ) == -EINVARG && slots_free());
    fail_copy = 0;
    hook_on();
    path_of(path, "0:/d/", 260);
    CHECK(strlen(path) == 260 && call(path, RORTHOX_FILE_READ) == -EINVARG && opens == 0 && slots_free());
    path_of(path, "0:/d/", 262);
    CHECK(call(path, RORTHOX_FILE_WRITE) == -EINVARG && opens == 0 && slots_free());
    hook_off();
    CHECK(kalloc_live() == live);

    // Every allocation (and, in the child, the retry after it) on the way to growing the full directory:
    // a refusal releases the slot and the descriptor and leaves nothing allocated; the next try works.
    {
        int n, reached = 0, refused = 0;
        for (n = 1; n <= 80 && !reached; n++)
        {
            fflush(0);
            pid_t pid = fork();
            if (pid == 0)
            {
                int before = failures;
                kalloc_fail_at(kalloc_calls() + n);
                int res = call("0:/full/Sweep grown name.txt", RORTHOX_FILE_WRITE);
                int hit = kalloc_failed();
                kalloc_fail_at(0);
                if (!hit)
                {
                    CHECK(res == 1);
                    fflush(0); _exit(failures != before ? 1 : 100);
                }
                CHECK(res == -ENOMEM && kalloc_live() == live && slots_free());
                CHECK(call("0:/full/Sweep grown name.txt", RORTHOX_FILE_WRITE) == 1 && process_close_file(&process, 1) == 0);
                CHECK(call("0:/full/sweep GROWN name.txt", RORTHOX_FILE_READ) == 1 && process_close_file(&process, 1) == 0);
                fflush(0); _exit(failures != before ? 1 : 0);
            }
            int status = 0;
            waitpid(pid, &status, 0);
            checks++;
            if (!WIFEXITED(status) || (WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 100))
            {
                printf("FAIL growth sweep, allocation %d failing: status %d\n", n, status);
                failures++;
            }
            else if (WEXITSTATUS(status) == 100) reached = 1;
            else refused++;
        }
        CHECK(reached && refused >= 3);   // several allocation points, and the sweep got to the end
    }

    // Growth through 25 of the full directory; 13 still refuses it.
    CHECK(call("0:/full/Grown mixed.txt", RORTHOX_FILE_WRITE) == 1 && process_close_file(&process, 1) == 0);
    CHECK(call("0:/full/grown MIXED.txt", RORTHOX_FILE_READ) == 1 && process_close_file(&process, 1) == 0);
    // 13 does not grow a directory, but it can use the room 25 made.
    int legacy = process_open_file(&process, "0:/full/NEW2.TXT", RORTHOX_FILE_WRITE);
    CHECK(legacy == 1 && process_close_file(&process, legacy) == 0 && slots_free());
    CHECK(kalloc_live() == live);

    // 16 handles in use: the 17th is -EMFILE for a valid or a malformed copied path and touches nothing,
    // while a bad pointer or an unterminated path is -EINVARG first.
    hook_on();
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++) CHECK(call("0:/Long host name.txt", RORTHOX_FILE_READ) == i + 1);
    int saved[RORTHOX_FILE_MAX_OPEN];
    memcpy(saved, process.files, sizeof(saved));
    CHECK(call("0:/Long host name.txt", RORTHOX_FILE_WRITE) == -EMFILE && copies == 1 && opens == 0);
    CHECK(call("0:/Should not exist.txt", RORTHOX_FILE_WRITE) == -EMFILE && opens == 0);
    CHECK(call("0://bad", RORTHOX_FILE_WRITE) == -EMFILE && copies == 1 && opens == 0);
    fail_copy = 1;
    CHECK(call("0:/Long host name.txt", RORTHOX_FILE_READ) == -EINVARG && opens == 0);
    fail_copy = 0;
    fail_scalar = 1;
    CHECK(call("0:/Long host name.txt", RORTHOX_FILE_READ) == -EINVARG && copies == 0 && opens == 0);
    fail_scalar = -1;
    CHECK(memcmp(saved, process.files, sizeof(saved)) == 0);
    for (int i = 0; i < RORTHOX_FILE_MAX_OPEN; i++) CHECK(process_close_file(&process, i + 1) == 0);
    hook_off();
    CHECK(call("0:/Should not exist.txt", RORTHOX_FILE_READ) == -ENOENT);   // the 17th create made nothing
    CHECK(slots_free() && kalloc_live() == live && kalloc_bad_frees() == 0);

    // Every allocation refusal on the way releases the reserved slot and the descriptor.
    const char *sweeps[] = { "0:/Another long host name.txt", "0:/full/Another grown name.txt", "0:/Long host name.txt" };
    for (unsigned s = 0; s < 3; s++)
    {
        int n, last = 0;
        for (n = 1; n <= 60; n++)
        {
            kalloc_fail_at(kalloc_calls() + n);
            int res = call(sweeps[s], RORTHOX_FILE_WRITE);
            int hit = kalloc_failed();
            kalloc_fail_at(0);
            if (!hit)
            {
                CHECK(res == 1 && process_close_file(&process, 1) == 0);
                break;
            }
            last = n;
            CHECK(res == -ENOMEM);
            CHECK(kalloc_live() == live && slots_free());
        }
        CHECK(last >= 3 && n < 60);   // several allocation points on this path, and the sweep reached the end
    }
    CHECK(kalloc_live() == live && kalloc_bad_frees() == 0);

    printf("file-open-long host check: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
