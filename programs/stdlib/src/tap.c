#include "tap.h"
#include "rorthox-config.h"
#ifndef CONFIG_TEST_HOOKS
#error "CONFIG_TEST_HOOKS must be defined by rorthox-config.h"
#endif
#include "rorthox.h"
#include "stdlib.h"

static int tap_count = 0;
static int tap_failed = 0;

// One line, built here and written with one syscall.
static char tap_line[256];
static int tap_length = 0;

static void tap_append(const char *text)
{
    while (text && *text && tap_length < (int)sizeof(tap_line) - 1)
    {
        char c = *text++;
        tap_line[tap_length++] = (c >= 0x20 && c <= 0x7e) ? c : '?';
    }
    tap_line[tap_length] = 0;
}

static void tap_begin(const char *text)
{
    tap_length = 0;
    tap_line[0] = 0;
    tap_append(text);
}

static void tap_write(void)
{
#if CONFIG_TEST_HOOKS
    rorthox_debug_write(tap_line);
#else
    (void)tap_line;
#endif
}

static void tap_result(bool ok, const char *name)
{
    tap_count++;
    if (!ok)
    {
        tap_failed++;
    }
    tap_begin(ok ? "ok " : "not ok ");
    tap_append(itoa(tap_count));
    tap_append(" ");
    tap_append(name);
}

void tap_ready(const char *who)
{
    tap_begin("# ready ");
    tap_append(who);
    tap_write();
}

void tap_ok(bool ok, const char *name)
{
    tap_result(ok, name);
    tap_write();
}

void tap_fail(const char *name, const char *reason)
{
    tap_result(false, name);
    tap_append(" # ");
    tap_append(reason);
    tap_write();
}

void tap_note(const char *text, int value)
{
    tap_begin("# ");
    tap_append(text);
    tap_append(" ");
    tap_append(itoa(value));
    tap_write();
}

void tap_note_hex(const char *text, uint32_t value)
{
    char hex[11] = "0x";
    int shift = 28;
    int i = 2;
    // No leading zeros, but at least one digit.
    while (shift > 0 && !((value >> shift) & 0xf))
    {
        shift -= 4;
    }
    for (; shift >= 0; shift -= 4)
    {
        hex[i++] = "0123456789abcdef"[(value >> shift) & 0xf];
    }
    hex[i] = 0;

    tap_begin("# ");
    tap_append(text);
    tap_append(" ");
    tap_append(hex);
    tap_write();
}

void tap_note_string(const char *text, int value, const char *string)
{
    tap_begin("# ");
    tap_append(text);
    tap_append(" ");
    tap_append(itoa(value));
    tap_append(" ");
    tap_append(string);
    tap_write();
}

int tap_done(void)
{
    tap_begin("1..");
    tap_append(itoa(tap_count));
    tap_write();
    return tap_failed ? 1 : 0;
}

void tap_exit(void)
{
#if CONFIG_TEST_HOOKS
    rorthox_debug_exit(tap_done());
#else
    (void)tap_done();
    rorthox_exit();
#endif
}
