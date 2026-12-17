#!/usr/bin/env python3
"""Validate the syscall ABI table and write its headers, user stubs and reference."""
import argparse
import pathlib
import re
import sys

import abi_lock

IDENT = r'[A-Za-z_][A-Za-z_0-9]*'
SCALAR = {'int', 'unsigned int', 'int32_t', 'uint32_t', 'size_t', 'char'}
RESULT = {'void', 'int', 'uint32_t', 'void *'}
POINTER = re.compile(r'(?:const )?(?:void|char|uint32_t|struct ' + IDENT + r') __user \*')
SIGNATURE = re.compile(r'(.+?)\s*\((.*)\)\s*\Z')
ROW = re.compile(r'(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(.+)\Z')
# The most arguments a syscall can take; the kernel header passes it on as SYSCALL_MAX_ARGS.
MAX_ARGS = 6


def fail(line, reason):
    raise ValueError(f'syscalls.tbl:{line}: {reason}')


def signature(text, line):
    match = SIGNATURE.fullmatch(text)
    if not match:
        fail(line, 'invalid signature')
    result, raw = match.groups()
    result = ' '.join(result.split())
    if result not in RESULT:
        fail(line, f'type {result} is not one 32-bit word')
    if raw.strip() == 'void':
        return result, []
    args = raw.split(',')
    params = []
    if len(args) > MAX_ARGS:
        fail(line, 'at most six arguments are supported')
    names = set()
    for arg in args:
        arg = ' '.join(arg.split())
        if '...' in arg or '[' in arg or ']' in arg or '(' in arg or ')' in arg:
            fail(line, 'variadic, array and function pointer arguments are not supported')
        match = re.fullmatch(r'(.+?)(?:\s*\*\s*|\s+)(%s)' % IDENT, arg)
        if not match:
            fail(line, f'invalid argument {arg}')
        name = match.group(2)
        if name in names:
            fail(line, f'duplicate parameter {name}')
        names.add(name)
        # The asterisk is part of the type, not of the parameter name.
        prefix = arg[:match.start(2)].strip()
        type_name = re.sub(r'\s*\*\s*$', ' *', prefix)
        type_name = ' '.join(type_name.split())
        if '*' in type_name and '__user' not in type_name:
            fail(line, 'pointer argument requires __user')
        if '__user' in type_name and '*' not in type_name:
            fail(line, '__user on a scalar argument')
        if type_name not in SCALAR and not POINTER.fullmatch(type_name):
            fail(line, f'type {type_name} is not one 32-bit word')
        params.append((type_name, name))
    return result, params


def parse(table):
    rows = []
    numbers, names, functions = set(), set(), set()
    description_allowed = False
    for line, text in enumerate(table.read_text().splitlines(), 1):
        if not text.strip() or text.lstrip().startswith('#'):
            description_allowed = False
            continue
        if text[0].isspace():
            if re.match(r'[0-9]+\s+[A-Za-z_][A-Za-z_0-9]*(?:\s|$)', text.lstrip()):
                fail(line, 'indented syscall row')
            if not description_allowed:
                fail(line, 'description without an immediately preceding row')
            rows[-1]['description'] = text.strip()
            description_allowed = False
            continue
        description_allowed = False
        match = ROW.fullmatch(text)
        if not match:
            fail(line, 'expected number name profile function signature')
        nr, name, profile, function, sig = match.groups()
        if not re.fullmatch(r'0|[1-9][0-9]*', nr):
            fail(line, 'invalid syscall number')
        nr = int(nr)
        if nr in numbers:
            fail(line, f'duplicate number {nr}')
        numbers.add(nr)
        if (not re.fullmatch(r'[a-z][a-z0-9_]*', name)
                or name in {'count', 'vector'}
                or f'SYSCALL_{name.upper()}' in names):
            fail(line, f'invalid, reserved or duplicate name {name}')
        names.add(f'SYSCALL_{name.upper()}')
        if function != '-':
            if not re.fullmatch(IDENT, function) or function in functions:
                fail(line, f'invalid or duplicate user function {function}')
            functions.add(function)
        if profile not in ('all', 'test', 'none'):
            fail(line, f'unknown profile {profile}')
        result, params = signature(sig, line)
        rows.append(dict(nr=nr, name=name, line=line, profile=profile,
                         function=function, result=result, params=params, description=''))
        description_allowed = True
    if not rows:
        fail(1, 'empty table')
    for nr in range(len(rows)):
        if nr not in numbers:
            fail(rows[-1]['line'], f'missing syscall number {nr}')
    return sorted(rows, key=lambda row: row['nr'])


def kernel_header(rows, profiles):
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
            f'intptr_t sys_{name}({args});',
            f'intptr_t syscall_entry_{name}(const struct syscall_args *args);',
        ]
    lines += [
        '',
        'extern const char *const syscall_names[SYSCALL_COUNT];',
        '',
        '#endif',
    ]
    return '\n'.join(lines) + '\n'


def user_header(rows, profiles):
    structs = sorted({kind.split('struct ', 1)[1].split(' ', 1)[0]
                      for row in rows if row['profile'] in profiles and row['function'] != '-'
                      for kind, _ in row['params'] if 'struct ' in kind})
    lines = ['// Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
             '#ifndef RORTHOX_SYSCALL_USER_H', '#define RORTHOX_SYSCALL_USER_H',
             '#include <stddef.h>', '#include <stdint.h>', '']
    lines += [f'struct {name};' for name in structs]
    lines.append('')
    for row in rows:
        if row['profile'] not in profiles or row['function'] == '-':
            continue
        args = ', '.join(f"{kind.replace('__user ', '')}{name}" if kind.endswith('*')
                         else f'{kind} {name}' for kind, name in row['params']) or 'void'
        lines.append(f"{row['result']} {row['function']}({args});")
    return '\n'.join(lines + ['', '#endif', ''])


# The registers that carry arguments 1-6 on i686 (kernel/arch/i686/syscall.c reads them).
ARG_REGISTERS = ('ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp')
# The ones of them a cdecl function must give back unchanged; ecx and edx are the caller's.
SAVED_REGISTERS = ('ebx', 'esi', 'edi')


def user_asm(rows, profiles):
    """One stub per user function: arguments from the cdecl stack into the syscall registers.

    ebp is the frame pointer until the last load, which reads argument 6 through it; the final
    pop restores it. A stub without arguments is push ebp, mov ebp esp, mov eax, int, pop, ret.
    """
    lines = ['; Written by scripts/gen-syscalls.py from include/rorthox/syscalls.tbl. Do not edit.',
             '%include "rorthox-config.inc"', '[BITS 32]', '', 'section .asm', '']
    for row in rows:
        if row['profile'] not in profiles or row['function'] == '-':
            continue
        name, count = row['function'], len(row['params'])
        used = ARG_REGISTERS[:count]
        saved = [reg for reg in SAVED_REGISTERS if reg in used]
        lines += [f'global {name}:function', f'{name}:', '    push ebp', '    mov ebp, esp']
        lines += [f'    push {reg}' for reg in saved]
        lines += [f'    mov {reg}, [ebp + {8 + 4 * index}]' for index, reg in enumerate(used)]
        lines += [f"    mov eax, SYSCALL_{row['name'].upper()}", '    int SYSCALL_VECTOR']
        lines += [f'    pop {reg}' for reg in reversed(saved)]
        lines += ['    pop ebp', '    ret', '']
    return '\n'.join(lines)


def docs(rows):
    lines = ['# Syscalls', '',
             'A program calls `int 0x80` with the syscall number in `eax` and arguments 1-6 in `ebx`, `ecx`, `edx`, `esi`, `edi` and `ebp`, in declaration order.',
             'A call that returns leaves the result in `eax`; every other general register comes back as it was.',
             'Unless a row says otherwise, a negative result is an error (see [the error codes](errors.md)).',
             'Calls with the `test` profile exist in debug and test builds; the release build answers them with `-ENOSYS`, like a number outside the table.', '',
             '| Number | Name | Profile | User function | Signature |',
             '| ---: | --- | --- | --- | --- |']
    for row in rows:
        args = ', '.join(f"{kind.replace('__user ', '')}{name}" if kind.endswith('*')
                         else f'{kind} {name}' for kind, name in row['params']) or 'void'
        sig = f"{row['result']} ({args})"
        lines.append(f"| {row['nr']} | `{row['name']}` | `{row['profile']}` | "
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
    parser.add_argument('--profiles', required=True)
    parser.add_argument('--docs', type=pathlib.Path)
    lock_options = parser.add_mutually_exclusive_group()
    lock_options.add_argument('--lock', type=pathlib.Path, default=pathlib.Path('include/rorthox/abi.lock'))
    lock_options.add_argument('--no-lock', action='store_true')
    args = parser.parse_args()
    profiles_list = args.profiles.split(',')
    profiles = set(profiles_list)
    if 'all' not in profiles or not profiles <= {'all', 'test'} or len(profiles) != len(profiles_list):
        parser.error('--profiles must be all or all,test')
    try:
        rows = parse(args.table)
        if not args.no_lock:
            abi_lock.check(rows, args.lock)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    for ext, prefix in (('h', '#define'), ('inc', '%define')):
        lines = [f"{prefix} SYSCALL_{row['name'].upper()} {row['nr']}" for row in rows]
        lines.append(f'{prefix} SYSCALL_COUNT {len(rows)}')
        write_if_changed(args.out / f'rorthox-syscalls.{ext}', '\n'.join(lines) + '\n')
    write_if_changed(args.out / 'rorthox-syscall-kernel.h', kernel_header(rows, profiles))
    write_if_changed(args.out / 'rorthox-syscalls-user.h', user_header(rows, profiles))
    write_if_changed(args.out / 'rorthox-syscalls.asm', user_asm(rows, profiles))
    if args.docs:
        args.docs.parent.mkdir(parents=True, exist_ok=True)
        write_if_changed(args.docs, docs(rows))
    return 0


if __name__ == '__main__':
    sys.exit(main())
