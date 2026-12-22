#!/usr/bin/env python3
"""Validate the syscall ABI table and write its headers, user stubs and reference."""
import argparse
import pathlib
import sys

import abi_lock
# abi_lock.py reads the table through this module's parse.
from syscall_table import CATEGORIES, MAX_ARGS, OPTION, WORD_BYTES, parse


def arg_word(row, index, word_bytes):
    """The C expression for argument index of row in struct syscall_args *args: one word as it
    is, a wider argument from its words, low word first. Each word goes through uint32_t, so a
    64-bit host build ignores bits above a word."""
    fact = row['types'][index]
    first, words = fact['word'], fact['bytes'] // word_bytes
    if words == 1:
        return f'((args)->arg[{first}])'
    # The uint32_t casts below take a word as 32 bits: a wider word needs them changed first.
    assert word_bytes == 4, 'arg_word knows 4-byte words only'
    shift = 8 * word_bytes
    return '(' + ' | '.join(f'(uint64_t)(uint32_t)(args)->arg[{first + i}]' + (f' << {shift * i}' if i else '')
                            for i in range(words)) + ')'


def c_int64(value):
    """value as an int64_t constant. -2**63 can't be written as one literal: 9223372036854775808
    doesn't fit in long long."""
    return '(-9223372036854775807LL - 1)' if value == -2**63 else f'{value}LL'


def kernel_header(rows, profiles, arch):
    """The kernel's view: the handler list, argument counts and prototypes."""
    # Rows with profile none have no handler: their slots stay empty.
    built = [row for row in rows if row['profile'] in profiles]
    lines = [
        '// Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
        '// Included by kernel/isr80h/syscall.h, which defines the types used here.',
        '#ifndef RORTHOX_SYSCALL_KERNEL_H',
        '#define RORTHOX_SYSCALL_KERNEL_H',
        '',
        f'#define SYSCALL_MAX_ARGS {MAX_ARGS}',
        '// The bytes of one argument word on this architecture; a wider argument takes more words.',
        f'#define SYSCALL_WORD_BYTES {WORD_BYTES[arch]}',
        '// The rows with an argument wider than one word, in every profile; kernel/isr80h/trace.c needs 0.',
        f"#define SYSCALL_WIDE_ARGS {sum(row['nwords'] != len(row['types']) for row in rows)}",
        'struct syscall_args;',
        '',
        '#define SYSCALL_LIST(X) \\',
    ]
    lines += [f"    X({row['nr']}, {row['name']}) \\" for row in built]
    for row in built:
        name, params = row['name'], row['params']
        # A user pointer reaches the kernel as struct user_ptr; scalars keep their table type.
        args = ', '.join(('struct user_ptr' if '__user' in kind else kind) + ' ' + arg
                         for kind, arg in params) or 'void'
        lines += [
            '',
            f'#define SYSCALL_NARGS_{name} {len(params)}',
            f"#define SYSCALL_NWORDS_{name} {row['nwords']}",
        ]
        # Argument i: its value in an entry's args, the bytes of its words and its first word.
        for index, fact in enumerate(row['types']):
            lines += [
                f'#define SYSCALL_ARG_{name}_{index}(args) {arg_word(row, index, WORD_BYTES[arch])}',
                f"#define SYSCALL_ARG_BYTES_{name}_{index} {fact['bytes']}",
                f"#define SYSCALL_ARG_WORD_{name}_{index} {fact['word']}",
            ]
        lines += [
            f'intptr_t sys_{name}({args});',
            f'intptr_t syscall_entry_{name}(const struct syscall_args *args);',
        ]
    # Every string limit of the table, also of rows this build leaves out: a handler checks its
    # buffer against it (_Static_assert), so the table and the handler can't drift apart.
    lines.append('')
    lines += [f"#define SYSCALL_STRMAX_{row['name']}_{fact['name']} {fact['max']}"
              for row in rows for fact in row['types'] if fact['kind'] == 'string']
    lines.append('')
    lines += [f'#define RORTHOX_PLEDGE_{name.upper()} (1u << {bit})'
              for bit, name in enumerate(CATEGORIES)]
    # The category names in bit order, for the kernel's log lines.
    lines.append('#define SYSCALL_CATEGORY_NAMES ' + ', '.join(f'"{name}"' for name in CATEGORIES))
    lines += [
        'extern const char *const syscall_names[SYSCALL_COUNT];',
        'extern const uint32_t syscall_categories[SYSCALL_COUNT];',
        '#ifdef SYSCALL_CATEGORIES_DEFINE',
        'const uint32_t syscall_categories[SYSCALL_COUNT] = {',
    ]
    lines += [f"    [{row['nr']}] = {('0' if row['category'] == '-' else 'RORTHOX_PLEDGE_' + row['category'].upper())},"
              for row in rows if row['profile'] in profiles]
    lines += [
        '};',
        '#endif',
        '',
        '#endif',
    ]
    return '\n'.join(lines) + '\n'


RESULT_KINDS = {'void': 'VOID', 'int': 'INT', 'uint32_t': 'UINT', 'void *': 'PTR'}


def types_header(rows, profiles):
    """What each argument of each syscall in this build is, from the table's annotations."""
    lines = [
        '// Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
        '// The type facts of the syscalls this build has (see docs/syscalls.md), for code that reads',
        '// or makes calls, like a tracer or a fuzzer. They describe the calls; the handlers still check',
        '// every argument themselves. The one file that defines SYSCALL_TYPES_TABLE before including',
        '// this header gets the table; the others only its declaration.',
        '#ifndef RORTHOX_SYSCALL_TYPES_H',
        '#define RORTHOX_SYSCALL_TYPES_H',
        '#include <stdint.h>',
        '#include "rorthox-syscalls.h"',
        '',
        f'#define SYSCALL_TYPE_MAX_ARGS {MAX_ARGS}',
        '',
        '// A result or argument kind. SYSCALL_KIND_NONE marks an empty slot.',
        'enum syscall_kind',
        '{',
        '    SYSCALL_KIND_NONE,',
        '    SYSCALL_KIND_VOID,',
        '    SYSCALL_KIND_INT,',
        '    SYSCALL_KIND_UINT,',
        '    SYSCALL_KIND_CHAR,',
        '    SYSCALL_KIND_SIZE,',
        '    SYSCALL_KIND_PTR,       // a pointer result',
        '    SYSCALL_KIND_STRING,    // a NUL-terminated string the kernel reads, at most max bytes with the NUL',
        '    SYSCALL_KIND_BUF_IN,    // a buffer the kernel reads, of the size in argument length',
        '    SYSCALL_KIND_BUF_OUT,   // a buffer the kernel writes, of the size in argument length',
        '    SYSCALL_KIND_OBJ_IN,    // one object the kernel reads',
        '    SYSCALL_KIND_OBJ_OUT,   // one object the kernel writes',
        '    SYSCALL_KIND_OBJ_INOUT, // one object the kernel reads and writes',
        '    SYSCALL_KIND_ADDR,      // an address the kernel checks but never reads or writes through',
        '    SYSCALL_KIND_INT64,     // a 64-bit scalar: two words on i686, low then high',
        '    SYSCALL_KIND_UINT64,',
        '};',
        '',
        '// lo..hi are the only values the call accepts.',
        '#define SYSCALL_ARG_RANGE 0x1',
        '// A longer string is cut to max - 1 bytes, not refused.',
        '#define SYSCALL_ARG_CUT 0x2',
        '// What the kernel writes into the buffer ends with a NUL.',
        '#define SYSCALL_ARG_NUL 0x4',
        '',
        'struct syscall_arg_type',
        '{',
        '    uint8_t kind;',
        '    uint8_t flags;',
        '    int8_t length;  // the argument that holds the buffer size, or -1',
        '    uint32_t max;   // a string\'s limit with the NUL, or 0',
        '    int64_t lo;',
        '    int64_t hi;',
        '};',
        '',
        'struct syscall_type',
        '{',
        '    uint8_t result; // SYSCALL_KIND_NONE: no handler in this build',
        '    uint8_t nargs;  // arguments, not words: a 64-bit argument is one entry of arg[]',
        '    struct syscall_arg_type arg[SYSCALL_TYPE_MAX_ARGS];',
        '};',
        '',
        'extern const struct syscall_type syscall_types[SYSCALL_COUNT];',
        '',
        '#ifdef SYSCALL_TYPES_TABLE',
        'const struct syscall_type syscall_types[SYSCALL_COUNT] = {',
    ]
    for row in rows:
        if row['profile'] not in profiles:
            continue
        lines.append(f"    [{row['nr']}] = {{ .result = SYSCALL_KIND_{RESULT_KINDS[row['result']]}, "
                     f".nargs = {len(row['types'])}, .arg = {{  // {row['name']}")
        for fact in row['types']:
            fields = [f".kind = SYSCALL_KIND_{fact['kind'].upper()}"]
            flags = [flag for flag, on in (('RANGE', fact['lo'] is not None), ('CUT', fact['cut']),
                                           ('NUL', fact['nul'])) if on]
            if flags:
                fields.append('.flags = ' + ' | '.join(f'SYSCALL_ARG_{flag}' for flag in flags))
            fields.append(f".length = {fact['length'] if fact['length'] is not None else -1}")
            if fact['max'] is not None:
                fields.append(f".max = {fact['max']}")
            if fact['lo'] is not None:
                fields += [f".lo = {c_int64(fact['lo'])}", f".hi = {c_int64(fact['hi'])}"]
            lines.append(f"        {{ {', '.join(fields)} }},  // {fact['name']}")
        lines.append('    } },')
    lines += ['};', '#endif', '', '#endif']
    return '\n'.join(lines) + '\n'


def user_header(rows, profiles):
    structs = sorted({kind.split('struct ', 1)[1].split(' ', 1)[0]
                      for row in rows if row['profile'] in profiles and row['function'] != '-'
                      for kind, _ in row['params'] if 'struct ' in kind})
    lines = ['// Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
             '#ifndef RORTHOX_SYSCALL_USER_H', '#define RORTHOX_SYSCALL_USER_H',
             '#include <stddef.h>', '#include <stdint.h>', '']
    lines += [f'#define RORTHOX_PLEDGE_{name.upper()} (1u << {bit})'
              for bit, name in enumerate(CATEGORIES)]
    lines.append('')
    lines += [f'struct {name};' for name in structs]
    lines.append('')
    for row in rows:
        if row['profile'] not in profiles or row['function'] == '-':
            continue
        args = ', '.join(f"{kind.replace('__user ', '')}{name}" if kind.endswith('*')
                         else f'{kind} {name}' for kind, name in row['params']) or 'void'
        lines.append(f"{row['result']} {row['function']}({args});")
    return '\n'.join(lines + ['', '#endif', ''])


# The registers that carry argument words 1-6 on i686 (kernel/arch/i686/syscall.c reads them).
ARG_REGISTERS = ('ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp')
# The ones of them a cdecl function must give back unchanged; ecx and edx are the caller's.
SAVED_REGISTERS = ('ebx', 'esi', 'edi')


def user_asm(rows, profiles):
    """One stub per user function: arguments from the cdecl stack into the syscall registers.

    Argument word i is the stack word at ebp + 8 + 4 * i: a 64-bit argument is two stack words,
    low then high, and goes into two registers in that order. ebp is the frame pointer until the
    last load, which reads word 6 through it; the final pop restores it. A stub without arguments
    is push ebp, mov ebp esp, mov eax, int, pop, ret.
    """
    lines = ['; Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
             '%include "rorthox-config.inc"', '[BITS 32]', '', 'section .asm', '']
    for row in rows:
        if row['profile'] not in profiles or row['function'] == '-':
            continue
        name, count = row['function'], row['nwords']
        used = ARG_REGISTERS[:count]
        saved = [reg for reg in SAVED_REGISTERS if reg in used]
        lines += [f'global {name}:function', f'{name}:', '    push ebp', '    mov ebp, esp']
        lines += [f'    push {reg}' for reg in saved]
        lines += [f'    mov {reg}, [ebp + {8 + 4 * index}]' for index, reg in enumerate(used)]
        lines += [f"    mov eax, SYSCALL_{row['name'].upper()}", '    int SYSCALL_VECTOR']
        lines += [f'    pop {reg}' for reg in reversed(saved)]
        lines += ['    pop ebp', '    ret', '']
    return '\n'.join(lines)


def user_asm_x86_64(rows, profiles):
    """One stub per user function: the System V arguments are already in rdi, rsi, rdx, rcx, r8
    and r9; syscall takes the fourth in r10, as it overwrites rcx (and r11) with the return
    state. The callee-saved rbx, rbp and r12-r15 stay untouched."""
    lines = ['; Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
             '%include "rorthox-config.inc"', '[BITS 64]', '', 'section .asm', '']
    for row in rows:
        if row['profile'] not in profiles or row['function'] == '-':
            continue
        lines += [f"global {row['function']}:function", f"{row['function']}:"]
        lines += ['    mov r10, rcx'] if row['nwords'] >= 4 else []
        lines += [f"    mov eax, SYSCALL_{row['name'].upper()}", '    syscall', '    ret', '']
    return '\n'.join(lines)


def docs(rows):
    lines = ['# Syscalls', '',
             'A program calls `int 0x80` with the syscall number in `eax` and argument words 1-6 in `ebx`, `ecx`, `edx`, `esi`, `edi` and `ebp`, in declaration order.',
             'Every argument is one 32-bit word, except `int64_t` and `uint64_t`, which take two: the low half, then the high half (the order of Linux i386). The user function takes them from the stack in the same order, so a call has at most six words, and three 64-bit arguments leave no room for another. On x86-64 a word will be 64 bits and such an argument one register.',
             'A call that returns leaves the result in `eax`; every other general register comes back as it was.',
             'Unless a row says otherwise, a negative result is an error (see [the error codes](errors.md)).',
             'A pointer argument the process doesn\'t own, or can\'t write where the call writes, for the bytes the call would touch (NULL included) gives -EFAULT, and an `_In_z_` string longer than its limit gives -EINVARG, unless the row says otherwise.',
             'A call with the profile `all` exists in every build. Any other profile names a Kconfig option: the call exists only in builds that turn it on (`TEST_HOOKS`: the debug and test builds). A build without the call, and every build for a retired row (`none`), answers it with `-ENOSYS`, like a number outside the table.', '',
             'The annotations in front of an argument say what the kernel does with it. The names are the ones FreeBSD uses in `syscalls.master`, from Microsoft\'s SAL 2.0; `_In_z_(N)` and `_Addr_` are RorthOX\'s own. Every pointer has exactly one of these:', '',
             '- `_In_z_(N)`: a NUL-terminated string the kernel reads; one that needs more than N bytes with its NUL is refused.',
             '- `_In_reads_or_z_(N)`: a string the kernel reads up to its NUL or N bytes, whichever comes first; a longer one is cut there.',
             '- `_In_reads_bytes_(n)`, `_Out_writes_bytes_(n)`: a buffer of `n` bytes the kernel reads or writes, `n` being another, unsigned, argument.',
             '- `_Out_writes_z_(n)`: the same for a buffer the kernel writes, and what it writes ends with a NUL.',
             '- `_In_`, `_Out_`, `_Inout_`: one object the kernel reads, writes, or both.',
             '- `_Addr_`: an address the kernel checks but never reads or writes through (FreeBSD and SAL would write `_In_opt_` for `free`\'s argument).', '',
             'A scalar argument may have `_In_range_(lo, hi)` (SAL): the values the call accepts, both ends included; it refuses any other.',
             'A length or a string limit is an upper bound on what the kernel touches, and a handler may clamp it: `klog_read` reads and writes at most 256 bytes of `buf`, whatever `len` says. `process_load_start` reads up to 107 bytes of `filename` before it refuses a name longer than 104 characters, and looks for a name without `/` or `:` that is longer than 100 characters only in `0:/` (with `0:/bin/` it no longer fits the 108-byte path).',
             '`include/rorthox/abi.lock` locks the number, name, result and argument types of each call, not its annotations or profile: a new limit or range on a published call passes the lock check, so narrowing one is a change in behaviour that only review catches.',
             'The annotations describe each call for the tools that read the table; the build also writes them to `rorthox-syscall-types.h`. The handlers stay the authority: each checks its arguments itself, and the string limits are checked against the handlers\' buffers at compile time.',
             'A category groups calls for the per-program promise mask. `-` is reserved for exit and pledge: those calls always remain available. Category bit numbers are locked in `include/rorthox/abi.lock`; changing a call\'s category is a behaviour change and requires review.', '',
             '| Number | Name | Profile | Category | User function | Signature |',
             '| ---: | --- | --- | --- | --- | --- |']
    for row in rows:
        args = ', '.join((fact['annotation'] + ' ' if fact['annotation'] else '') +
                         (f"{kind.replace('__user ', '')}{name}" if kind.endswith('*') else f'{kind} {name}')
                         for (kind, name), fact in zip(row['params'], row['types'])) or 'void'
        sig = f"{row['result']} ({args})"
        lines.append(f"| {row['nr']} | `{row['name']}` | `{row['profile']}` | `{row['category']}` | "
                     f"`{row['function']}` | `{sig}` |")
    lines += ['', '## Details', '']
    for row in rows:
        lines += [f"### {row['nr']} {row['name']}", '', row['description'] or 'No description.', '']
    return '\n'.join(lines)


def write_if_changed(path, content):
    if path.exists() and path.read_text() == content:
        return
    tmp = path.with_name(path.name + '.tmp')
    tmp.write_text(content)
    tmp.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--table', type=pathlib.Path, required=True)
    parser.add_argument('--out', type=pathlib.Path, required=True)
    parser.add_argument('--options', required=True,
                        help='every Kconfig bool option, comma-separated (a profile is all, none or one of them)')
    parser.add_argument('--enabled', default='', help='the options this build turns on, comma-separated')
    parser.add_argument('--arch', required=True, help='the architecture, which sets the bytes of an argument word')
    parser.add_argument('--docs', type=pathlib.Path)
    lock_options = parser.add_mutually_exclusive_group()
    lock_options.add_argument('--lock', type=pathlib.Path, default=pathlib.Path('include/rorthox/abi.lock'))
    lock_options.add_argument('--no-lock', action='store_true')
    args = parser.parse_args()
    options = [name for name in args.options.split(',') if name]
    enabled = [name for name in args.enabled.split(',') if name]
    if not all(OPTION.fullmatch(name) for name in options) or len(set(options)) != len(options):
        parser.error('--options must be distinct option names')
    if not set(enabled) <= set(options) or len(set(enabled)) != len(enabled):
        parser.error('--enabled must be distinct names from --options')
    # The profiles whose rows this build has.
    profiles = {'all'} | set(enabled)
    try:
        rows = parse(args.table, set(options), args.arch)
        if not args.no_lock:
            abi_lock.check(rows, args.lock)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    for ext, prefix in (('h', '#define'), ('inc', '%define')):
        lines = [f"{prefix} SYSCALL_{row['name'].upper()} {row['nr']}" for row in rows]
        lines.append(f'{prefix} SYSCALL_COUNT {len(rows)}')
        if ext == 'h':
            # Every promise category (syscall 30): the set of the first program.
            lines.append(f'#define RORTHOX_PLEDGE_ALL 0x{(1 << len(CATEGORIES)) - 1:x}')
        write_if_changed(args.out / f'rorthox-syscalls.{ext}', '\n'.join(lines) + '\n')
    write_if_changed(args.out / 'rorthox-syscall-kernel.h', kernel_header(rows, profiles, args.arch))
    write_if_changed(args.out / 'rorthox-syscalls-user.h', user_header(rows, profiles))
    write_if_changed(args.out / 'rorthox-syscalls.asm',
                     user_asm_x86_64(rows, profiles) if args.arch == 'x86_64' else user_asm(rows, profiles))
    write_if_changed(args.out / 'rorthox-syscall-types.h', types_header(rows, profiles))
    if args.docs:
        args.docs.parent.mkdir(parents=True, exist_ok=True)
        write_if_changed(args.docs, docs(rows))
    return 0


if __name__ == '__main__':
    sys.exit(main())
