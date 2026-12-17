#!/usr/bin/env python3
"""Check the syscall ABI against its append-only lock file."""
import argparse
import importlib.util
import pathlib
import re
import sys

# A lock records types, not parameter names. Keep __user: it describes the
# address space in which a pointer is valid.
LOCK_ROW = re.compile(r'syscall (0|[1-9][0-9]*) ([a-z][a-z0-9_]*) (.+?) \((.*)\)\Z')
HEADER = '# Syscall ABI: append new rows only with make abi-lock.\n'


def row_text(row):
    types = ', '.join(kind for kind, _ in row['params']) or 'void'
    return f"syscall {row['nr']} {row['name']} {row['result']} ({types})"


def read_lock(path):
    text = path.read_text()
    if not text.startswith(HEADER):
        raise ValueError(f'{path}: missing ABI lock header')
    locked = []
    for number, line in enumerate(text.splitlines()[1:], 2):
        match = LOCK_ROW.fullmatch(line)
        if not match:
            raise ValueError(f'{path}:{number}: invalid locked syscall row')
        nr = int(match.group(1))
        if nr != len(locked):
            raise ValueError(f'{path}:{number}: locked syscall numbers must be contiguous and ordered')
        locked.append(line)
    return locked


def check(rows, path, update=False):
    """Refuse edits to existing signatures; optionally append new signatures."""
    locked = read_lock(path)
    for nr, previous in enumerate(locked):
        if nr >= len(rows) or row_text(rows[nr]) != previous:
            name = rows[nr]['name'] if nr < len(rows) else 'missing'
            raise ValueError(f'syscall {nr} {name} differs from ABI lock ({previous})')
    for row in rows[len(locked):]:
        if not update:
            raise ValueError(f"syscall {row['nr']} {row['name']} is not locked: run make abi-lock")
    if update and len(rows) > len(locked):
        contents = HEADER + ''.join(line + '\n' for line in locked)
        contents += ''.join(row_text(row) + '\n' for row in rows[len(locked):])
        tmp = path.with_name(path.name + '.tmp')
        tmp.write_text(contents)
        tmp.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--table', type=pathlib.Path, required=True)
    parser.add_argument('--lock', type=pathlib.Path, required=True)
    parser.add_argument('--update-lock', action='store_true')
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location('gen_syscalls', pathlib.Path(__file__).with_name('gen-syscalls.py'))
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    try:
        check(generator.parse(args.table), args.lock, args.update_lock)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
