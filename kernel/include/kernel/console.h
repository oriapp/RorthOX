#ifndef _KERNEL_CONSOLE_H
#define _KERNEL_CONSOLE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// An output device for the kernel's log lines. The VGA screen is not one: it shows what the
// shell and programs print.
struct console
{
    const char *name;
    void (*write)(const char *buf, size_t len);
};

// Adds a console to the list. Each console is added once; a full list ignores the rest.
void console_register(const struct console *console);
// Writes len bytes to every console in the list: debugcon (port 0xE9) when CONFIG_DEBUGCON is
// on, and the serial port when it answered at boot. Call with IF=0, like every kernel path:
// the consoles are not reentrant.
void console_write(const char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_CONSOLE_H
