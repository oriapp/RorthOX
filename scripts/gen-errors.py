#!/usr/bin/env python3
"""Validate the error-number table and write status.h, the kernel's error list and the reference."""
import argparse
import pathlib
import re
import sys

import abi_lock

ROW = re.compile(r'(\S+)\s+(\S+)\s+(.+?)\s*\Z')
# Messages go into klog lines and C strings: keep them short and plain.
MESSAGE_MAX = 48


def fail(line, reason):
    raise ValueError(f'errors.tbl:{line}: {reason}')


def parse(table):
    rows = []
    numbers, names = set(), set()
    for line, text in enumerate(table.read_text().splitlines(), 1):
        if not text.strip() or text.startswith('#'):
            continue
        match = ROW.fullmatch(text)
        if not match:
            fail(line, 'expected number name message')
        nr, name, message = match.groups()
        if not re.fullmatch(r'[1-9][0-9]*', nr):
            fail(line, f'invalid error number {nr}')
        nr = int(nr)
        if nr in numbers:
            fail(line, f'duplicate number {nr}')
        numbers.add(nr)
        if not re.fullmatch(r'E[A-Z0-9]+', name):
            fail(line, f'invalid name {name}')
        if name in names:
            fail(line, f'duplicate name {name}')
        names.add(name)
        # A backslash would end status.h's comment line in a line continuation, and ?? starts a trigraph
        # (??/ is a backslash too) that -Werror stops on.
        if not all(' ' <= c <= '~' and c != '\\' for c in message) or '??' in message:
            fail(line, f'{name}: message is not printable ASCII without a backslash or ??')
        if len(message) > MESSAGE_MAX:
            fail(line, f'{name}: message longer than {MESSAGE_MAX} characters')
        rows.append(dict(nr=nr, name=name, message=message, line=line))
    if not rows:
        fail(1, 'empty table')
    for nr in range(1, len(rows) + 1):
        if nr not in numbers:
            # The numbers are distinct and 1..len(rows) isn't full, so some row is above nr: point at the first.
            fail(min(row['line'] for row in rows if row['nr'] > nr), f'missing error number {nr}')
    return sorted(rows, key=lambda row: row['nr'])


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def status_header(rows):
    lines = ['// Written by scripts/gen-errors.py from include/rorthox/errors.tbl. Do not edit.',
             '#ifndef RORTHOX_STATUS_H', '#define RORTHOX_STATUS_H', '',
             '#define RORTHOX_ALL_OK 0']
    defs = [f"#define {row['name']} {row['nr']}" for row in rows]
    width = max(len(d) for d in defs)
    lines += [f"{d.ljust(width)} // {row['message']}" for d, row in zip(defs, rows)]
    return '\n'.join(lines + ['', '#endif', ''])


def errors_header(rows):
    lines = ['// Written by scripts/gen-errors.py from include/rorthox/errors.tbl. Do not edit.',
             '#ifndef RORTHOX_ERRORS_H', '#define RORTHOX_ERRORS_H', '',
             f'#define ERROR_COUNT {len(rows)}', '',
             '#define ERROR_LIST(X) \\']
    lines += [f"    X({row['nr']}, {row['name']}, {c_string(row['message'])}) \\" for row in rows]
    return '\n'.join(lines + ['', '#endif', ''])


def docs(rows):
    lines = ['# Error codes', '',
             'Kernel functions and syscalls report an error as a negative number: `-ENOENT` is -10.',
             '0 (`RORTHOX_ALL_OK`) is success. The table is `include/rorthox/errors.tbl`; `include/rorthox/status.h` and this page are written from it by `make error-docs`.',
             'A number keeps its name for good (`include/rorthox/abi.lock`); new codes are appended.', '',
             '| Number | Name | Meaning |',
             '| ---: | --- | --- |']
    lines += [f"| {row['nr']} | `{row['name']}` | {row['message'].replace('|', '&#124;')} |" for row in rows]
    return '\n'.join(lines + [''])


def write_if_changed(path, content):
    if path.exists() and path.read_text() == content:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + '.tmp')
    tmp.write_text(content)
    tmp.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--table', type=pathlib.Path, required=True)
    parser.add_argument('--out', type=pathlib.Path, required=True)
    parser.add_argument('--status', type=pathlib.Path)
    parser.add_argument('--docs', type=pathlib.Path)
    lock_options = parser.add_mutually_exclusive_group()
    lock_options.add_argument('--lock', type=pathlib.Path, default=pathlib.Path('include/rorthox/abi.lock'))
    lock_options.add_argument('--no-lock', action='store_true')
    args = parser.parse_args()
    try:
        rows = parse(args.table)
        if not args.no_lock:
            abi_lock.check_errors(rows, args.lock)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    write_if_changed(args.out / 'rorthox-errors.h', errors_header(rows))
    if args.status:
        write_if_changed(args.status, status_header(rows))
    if args.docs:
        write_if_changed(args.docs, docs(rows))
    return 0


if __name__ == '__main__':
    sys.exit(main())
