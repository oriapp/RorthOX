#include "include/kernel/errname.h"
#include "status.h"
#include "rorthox-errors.h"

/*
 * Status code names and messages for log lines. scripts/gen-errors.py writes both status.h and
 * the ERROR_LIST from include/rorthox/errors.tbl; the asserts stop a status.h that is out of
 * date with the table (run make error-docs).
 */

// The X-macro arguments are errors.tbl's number, identifier and string literal, each used whole.
// NOLINTNEXTLINE(bugprone-macro-parentheses)
#define ERROR_CHECK(nr, name, msg) _Static_assert(name == nr, #name " in status.h differs from errors.tbl");
ERROR_LIST(ERROR_CHECK)

#define ERROR_NAME(nr, name, msg) [nr] = #name,
// NOLINTNEXTLINE(bugprone-macro-parentheses)
#define ERROR_MESSAGE(nr, name, msg) [nr] = msg,
static const char *const error_names[ERROR_COUNT + 1] = { ERROR_LIST(ERROR_NAME) };
static const char *const error_messages[ERROR_COUNT + 1] = { ERROR_LIST(ERROR_MESSAGE) };

// The table index for err or -err; 0 (no entry) for anything outside the table.
static int error_index(int err)
{
    // -INT_MIN overflows: compare without negating.
    if (err < 0 && err >= -ERROR_COUNT)
    {
        return -err;
    }
    if (err > 0 && err <= ERROR_COUNT)
    {
        return err;
    }
    return 0;
}

const char *errname(int err)
{
    int index = error_index(err);
    return index ? error_names[index] : "E?";
}

const char *errmsg(int err)
{
    int index = error_index(err);
    return index ? error_messages[index] : "unknown error";
}
