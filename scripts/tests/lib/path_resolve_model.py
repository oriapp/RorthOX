#!/usr/bin/env python3
"""Checks path_resolve's results against a model written from the rules in kernel/fs/path.h.

    path_resolve_model.py <records>

Each record (scripts/tests/host/path-resolve.c) is "<cwd> <input> <size> <result> <out>", strings in
hex and "-" for an empty one. The model shares no code with the kernel: it joins the strings, splits
the part after the drive at every '/' and walks the parts left to right with a stack ("." goes, ".."
pops, at the root it pops nothing; a last "." or ".." keeps a trailing '/'). posixpath would
collapse "//", which the rules keep.
Prints "path-resolve model: <n> records, <differ> differ" and exits 1 if one differs.
"""
import sys

EINVARG = 2


def unhex(text):
    return b'' if text == '-' else bytes.fromhex(text)


def has_drive(path):
    return len(path) >= 3 and path[0:1].isdigit() and path[1:3] == b':/'


def resolve(cwd, path, size):
    """(result, out) for path_resolve(cwd, path, out, size)."""
    if size == 0 or not path or not has_drive(cwd):
        return -EINVARG, b''
    if has_drive(path):
        joined = path
    elif path.startswith(b'/'):
        joined = cwd[0:2] + path
    else:
        joined = (cwd if cwd.endswith(b'/') else cwd + b'/') + path
    stack = []
    for part in joined[3:].split(b'/'):
        if part == b'.':
            continue
        if part == b'..':
            if stack:
                stack.pop()
            continue
        stack.append(part)
    out = joined[0:3] + b'/'.join(stack)
    # A last part "." or ".." leaves a trailing '/', except at the root.
    if joined[3:].split(b'/')[-1] in (b'.', b'..') and len(out) > 3:
        out += b'/'
    if len(out) + 1 > size:
        return -EINVARG, b''
    return 0, out


def main():
    count = differ = 0
    with open(sys.argv[1], encoding='ascii') as records:
        for line in records:
            cwd, path, size, result, out = line.split()
            count += 1
            want = resolve(unhex(cwd), unhex(path), int(size))
            got = (int(result), unhex(out))
            if got != want:
                differ += 1
                if differ <= 20:
                    print(f'  differs: cwd {unhex(cwd)!r} input {unhex(path)!r} size {size}: '
                          f'got {got!r}, the model says {want!r}')
    print(f'path-resolve model: {count} records, {differ} differ')
    return 1 if differ or not count else 0


if __name__ == '__main__':
    sys.exit(main())
