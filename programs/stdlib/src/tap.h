#ifndef RORTHOX_TAP_H
#define RORTHOX_TAP_H
#include <stdbool.h>
#include <stdint.h>

// Test results on the debug log, one whole line per syscall (KTAP-style result lines with a
// TAP14 trailing plan):
//   # ready <who>                    <who> waits for keys now
//   ok <n> <name>                    one passed check
//   not ok <n> <name> # <reason>     one failed check
//   1..<n>                           the plan: this program's results are complete
//   # <text> <value>                 a note (key codes, arguments, counts)
// The kernel adds "# exit <status> <path>" when a process ends through syscall 9 (main's return
// value, through the start code), "# end <path>" when a process is gone and "# fault <vector> <path>"
// before that when a CPU exception ended it. Lines are cut at 255 characters, and bytes outside
// 0x20..0x7E become '?'. The count is per program. The kernel drops a line that could pass for
// one of its own: a note whose text is a kernel line's word (end, fault, exit, debug-exit,
// profile, pledge), "Bail out!", or a kernel log level letter followed by "[".

void tap_ready(const char *who);
void tap_ok(bool ok, const char *name);
void tap_fail(const char *name, const char *reason);
void tap_note(const char *text, int value);
void tap_note_hex(const char *text, uint32_t value);
// "# <text> <value> <string>", e.g. "# argv 1 two".
void tap_note_string(const char *text, int value, const char *string);
// Writes the plan; returns 0 if every check passed, else 1.
int tap_done(void);
// tap_done, then ends QEMU with its result through the exit device. Returns if there is none.
void tap_exit(void);

#endif // !RORTHOX_TAP_H
