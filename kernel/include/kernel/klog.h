#ifndef _KERNEL_KLOG_H
#define _KERNEL_KLOG_H

#include <stddef.h>
#include <stdint.h>
#include "kconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

// Kernel log levels, most severe first (Linux printk's KERN_ERR .. KERN_DEBUG).
enum klog_level
{
    KLOG_ERR = 0,
    KLOG_WARN = 1,
    KLOG_INFO = 2,
    KLOG_DEBUG = 3,
};

// The longest line, '\n' included. Longer lines are cut and end in "...".
#define KLOG_LINE_MAX 160
// Bytes in the ring; the oldest whole lines make room for new ones.
#define KLOG_RING_SIZE 16384

// Writes one line "<E|W|I|D> [<ticks>] <subsys>: <text>\n". Every line goes to the ring; lines
// at or above the console level's severity also go to the consoles. Bytes outside 0x20..0x7E
// become '?' after formatting, so text a program chose can't fake a line or send escapes.
// The format is the kernel's vsnprintf (%d %i %u %x %X %c %s %% %02d); an unknown
// conversion cuts the line there. Call with IF=0.
void klog(int level, const char *subsys, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#define klog_err(subsys, ...) klog(KLOG_ERR, subsys, __VA_ARGS__)
#define klog_warn(subsys, ...) klog(KLOG_WARN, subsys, __VA_ARGS__)
#define klog_info(subsys, ...) klog(KLOG_INFO, subsys, __VA_ARGS__)
// Debug lines are compiled in only with CONFIG_KLOG_DEBUG; release has neither the call nor
// its format string.
#define klog_debug(subsys, ...)                                             \
    do                                                                      \
    {                                                                       \
        if (IS_ENABLED(CONFIG_KLOG_DEBUG))                                  \
        {                                                                   \
            klog(KLOG_DEBUG, subsys, __VA_ARGS__);                          \
        }                                                                   \
    } while (0)

// The most verbose level the consoles get (KLOG_ERR .. KLOG_DEBUG; others are clamped).
// The ring keeps every level that is compiled in.
void klog_set_console_level(int level);
int klog_get_console_level(void);

// Copies whole lines from the ring, starting at *cursor, into out (no terminating NUL), and
// moves *cursor past them. Returns the bytes copied: 0 at the end of the log, or when the next
// line doesn't fit in len (give len >= KLOG_LINE_MAX). A cursor of 0 at boot, or one outside
// the ring (the lines were dropped, or it never was valid), starts at the oldest line; a
// cursor inside a line starts at the next one. Cursors are byte counts since boot and wrap
// at 2^32. Call with IF=0.
uint32_t klog_copy(uint32_t *cursor, char *out, size_t len);

// klog_copy, but when the next line doesn't fit in len it copies the first len bytes of that
// line alone (no '\n') and moves *cursor past the whole line, so a small buffer still gets
// every line. For syscall 28. Call with IF=0.
uint32_t klog_copy_cut(uint32_t *cursor, char *out, size_t len);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_KLOG_H
