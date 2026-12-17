#!/usr/bin/env python3
"""Check syscall, error and category ABI rows against the append-only lock."""
import argparse
import importlib.util
import pathlib
import re
import sys

# A lock records types, not parameter names. Keep __user: it describes the
# address space in which a pointer is valid.
LOCK_ROW = re.compile(r'syscall (0|[1-9][0-9]*) ([a-z][a-z0-9_]*) (.+?) \((.*)\)\Z')
# An error number is locked to its name; the message may change.
ERROR_ROW = re.compile(r'error ([1-9][0-9]*) (E[A-Z0-9]+)\Z')
CATEGORY_ROW = re.compile(r'category (0|[1-9][0-9]*) ([a-z][a-z0-9_]*)\Z')
HEADER = '# Syscall ABI: append new rows only with make abi-lock.\n'
# Syscalls and categories count from 0; errors count from 1 (0 is success).
FIRST = {'syscall': 0, 'error': 1, 'category': 0}


def row_text(row):
    types = ', '.join(kind for kind, _ in row['params']) or 'void'
    return f"syscall {row['nr']} {row['name']} {row['result']} ({types})"


def error_text(row):
    return f"error {row['nr']} {row['name']}"


def read_lock(path):
    """The lock's text and its rows by kind, each kind contiguous from its first number."""
    text = path.read_text()
    if not text.startswith(HEADER):
        raise ValueError(f'{path}: missing ABI lock header')
    locked = {kind: [] for kind in FIRST}
    for number, line in enumerate(text.splitlines()[1:], 2):
        for kind, pattern in (('syscall', LOCK_ROW), ('error', ERROR_ROW), ('category', CATEGORY_ROW)):
            match = pattern.fullmatch(line)
            if match:
                break
        else:
            raise ValueError(f'{path}:{number}: invalid locked row')
        if int(match.group(1)) != FIRST[kind] + len(locked[kind]):
            raise ValueError(f'{path}:{number}: locked {kind} numbers must be contiguous and ordered')
        locked[kind].append(line)
    return text, locked


def unlocked(locked, kind, rows, text_of):
    """Refuse edits to locked rows of one kind; return the table rows not locked yet."""
    first = FIRST[kind]
    for index, previous in enumerate(locked[kind]):
        if index >= len(rows) or text_of(rows[index]) != previous:
            name = rows[index]['name'] if index < len(rows) else 'missing'
            raise ValueError(f'{kind} {first + index} {name} differs from ABI lock ({previous})')
    return rows[len(locked[kind]):]


def check_lock(path, groups, update=False):
    """groups: (kind, rows sorted by number, row -> lock line). With update, append the
    rows not locked yet; nothing is written unless every locked row of every kind matches."""
    text, locked = read_lock(path)
    new = []
    for kind, rows, text_of in groups:
        for row in unlocked(locked, kind, rows, text_of):
            if not update:
                raise ValueError(f"{kind} {row['nr']} {row['name']} is not locked: run make abi-lock")
            new.append(text_of(row))
    if new:
        if not text.endswith('\n'):
            text += '\n'
        tmp = path.with_name(path.name + '.tmp')
        tmp.write_text(text + ''.join(line + '\n' for line in new))
        tmp.replace(path)


def category_rows():
    from syscall_table import CATEGORIES
    return [dict(nr=bit, name=name) for bit, name in enumerate(CATEGORIES)]


def category_text(row):
    return f"category {row['nr']} {row['name']}"


def check(rows, path, update=False):
    check_lock(path, [('syscall', rows, row_text), ('category', category_rows(), category_text)], update)


def check_errors(rows, path, update=False):
    check_lock(path, [('error', rows, error_text)], update)


def load(name, file):
    spec = importlib.util.spec_from_file_location(name, pathlib.Path(__file__).with_name(file))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--table', type=pathlib.Path, required=True)
    parser.add_argument('--errors', type=pathlib.Path)
    parser.add_argument('--lock', type=pathlib.Path, required=True)
    parser.add_argument('--update-lock', action='store_true')
    args = parser.parse_args()
    try:
        groups = [('syscall', load('gen_syscalls', 'gen-syscalls.py').parse(args.table), row_text)]
        if args.errors:
            groups.append(('error', load('gen_errors', 'gen-errors.py').parse(args.errors), error_text))
        groups.append(('category', category_rows(), category_text))
        check_lock(args.lock, groups, args.update_lock)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
