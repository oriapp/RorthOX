#!/usr/bin/env python3
"""Validate the syscall ABI table and write the C and NASM number headers."""
import argparse
import pathlib
import re
import sys

IDENT = r'[A-Za-z_][A-Za-z_0-9]*'
SCALAR = {'int', 'unsigned int', 'int32_t', 'uint32_t', 'size_t', 'char'}
RESULT = {'void', 'int', 'uint32_t', 'void *'}
POINTER = re.compile(r'(?:const )?(?:void|char|struct ' + IDENT + r') __user \*')
SIGNATURE = re.compile(r'(.+?)\s*\((.*)\)\s*\Z')
ROW = re.compile(r'(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(.+)\Z')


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
        return
    args = raw.split(',')
    if len(args) > 5:
        fail(line, 'at most five arguments are supported')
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
            description_allowed = False
            continue
        description_allowed = False
        match = ROW.fullmatch(text)
        if not match:
            fail(line, 'expected number name profile bad-args function signature')
        nr, name, profile, bad, function, sig = match.groups()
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
        if bad not in ('-EINVARG', '0'):
            fail(line, f'invalid bad-args {bad}')
        signature(sig, line)
        rows.append((nr, name, line))
        description_allowed = True
    if not rows:
        fail(1, 'empty table')
    for nr in range(len(rows)):
        if nr not in numbers:
            fail(rows[-1][2], f'missing syscall number {nr}')
    return sorted(rows)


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
    parser.add_argument('--profiles')
    parser.add_argument('--docs', type=pathlib.Path)
    args = parser.parse_args()
    if args.profiles is not None:
        parser.error('--profiles is not emitted until the profile slice')
    if args.docs:
        parser.error('--docs is not emitted until the documentation slice')
    try:
        rows = parse(args.table)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    for ext, prefix in (('h', '#define'), ('inc', '%define')):
        lines = [f'{prefix} SYSCALL_{name.upper()} {nr}' for nr, name, _ in rows]
        lines.append(f'{prefix} SYSCALL_COUNT {len(rows)}')
        write_if_changed(args.out / f'rorthox-syscalls.{ext}', '\n'.join(lines) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
