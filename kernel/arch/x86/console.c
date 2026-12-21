#include <stdint.h>
#include "include/kernel/console.h"
#include "include/kernel/tty.h"
#include "include/kernel/kconfig.h"
#include "config.h"
#include "io/io.h"
#include "string/string.h"

#define CONSOLE_MAX 4
#define DEBUGCON_PORT 0xE9

// QEMU's debugcon. Every write to port 0xE9 is here, and release images have none.
static void debugcon_write(const char *buf, size_t len)
{
    if (!IS_ENABLED(CONFIG_DEBUGCON))
    {
        return;
    }
    for (size_t i = 0; i < len; i++)
    {
        outb(DEBUGCON_PORT, buf[i]);
    }
}

static const struct console debugcon_console = {
    .name = "debugcon",
    .write = debugcon_write,
};

// debugcon is there from the first line on; the serial port joins in serial_init.
static const struct console *consoles[CONSOLE_MAX] = {
    IS_ENABLED(CONFIG_DEBUGCON) ? &debugcon_console : 0,
};
static size_t console_count = IS_ENABLED(CONFIG_DEBUGCON) ? 1 : 0;

void console_register(const struct console *console)
{
    for (size_t i = 0; i < console_count; i++)
    {
        if (consoles[i] == console)
        {
            return;
        }
    }
    if (console_count < CONSOLE_MAX)
    {
        consoles[console_count++] = console;
    }
}

void console_write(const char *buf, size_t len)
{
    for (size_t i = 0; i < console_count; i++)
    {
        consoles[i]->write(buf, len);
    }
}

/*
 * Debug I/O: the kernel's log lines go to every console
 */

void dbg_putc(char c)
{
    console_write(&c, 1);
}

void dbg_puts(const char *str)
{
    console_write(str, strlen(str));
}

// Like dbg_puts, but every byte outside printable ASCII (0x20..0x7E) goes out as '?'. For text a
// program chose, such as its path: it can't start a log line of its own or send escape sequences.
void dbg_puts_printable(const char *str)
{
    while (*str)
    {
        unsigned char c = *str;
        dbg_putc(c >= 0x20 && c <= 0x7e ? c : '?');
        str++;
    }
}
