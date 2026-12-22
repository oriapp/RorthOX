#ifndef _KERNEL_PROTOCOL_H
#define _KERNEL_PROTOCOL_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The kernel's test protocol lines on the debug log (docs/testing.md): the lines the test
 * harness trusts as the kernel's, not a program's. Each kind has one word, "# <word> ...".
 * A new kind is a new value here and a word in protocol.c: syscall 26 then refuses program
 * lines that look like it without any other change.
 */
enum protocol_kind
{
    PROTOCOL_END,        // "# end <path>": a process is gone (exit and fault alike)
    PROTOCOL_FAULT,      // "# fault <vector> <path>": a ring-3 exception ended the process
    PROTOCOL_EXIT,       // "# exit <status> <path>": syscall 9, before its "# end"
    PROTOCOL_DEBUG_EXIT, // "# debug-exit <code> <path>": syscall 27, before the exit device
    PROTOCOL_PROFILE,    // "# profile <name>": the build profile, once at boot
    PROTOCOL_PLEDGE,     // "# pledge <nr> <path>": a call outside its promises ended the process, before its "# end"
    PROTOCOL_HALT,       // "# halt <reason>": the kernel stops for good, e.g. "early" (arch_boot_continue)
    PROTOCOL_KINDS,
};

// Writes "# <word>[ <value>][ <text>]\n" to the consoles, only in builds with CONFIG_TEST_HOOKS
// (release writes nothing). value is kernel text (a number, the profile name), text may be
// program-chosen (a path); a NULL or empty one is left out with its space. Bytes outside
// 0x20..0x7E in either go out as '?', so the line is always one printable line.
// Call with IF=0. Every kernel write to a console is a whole line like this one, written
// before the kernel returns to ring 3 (only this, klog, the panic report and syscall 26's own
// line with its newline write to the consoles), so a program's syscall 26 line always starts a
// line of the log.
void protocol_line(enum protocol_kind kind, const char *value, const char *text);

// 0 if a program may write line (syscall 26), -EINVARG if it holds a byte outside 0x20..0x7E or a
// harness reader could take it for a kernel line. line is the kernel's copy, NUL-terminated.
int protocol_program_line(const char *line);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_PROTOCOL_H
