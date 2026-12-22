#!/usr/bin/env python3
"""Reject allocated ELF sections not covered by the flat kernel's linker map."""
import os
import re
import subprocess
import sys


def main(path):
    with open(path, 'rb') as elf:
        header = elf.read(5)
    # .boot32 is the x86-64 kernel's 32-bit entry and .boot32.bss its bootstrap page tables; an i686
    # (ELF32) kernel has neither.
    allowed = {'.text', '.asm', '.rodata', '.data', '.bss'} | ({'.boot32', '.boot32.bss'} if header[4:5] == b'\x02' else set())
    listing = subprocess.check_output([os.environ.get('OBJDUMP', 'i686-elf-objdump'), '-h', path], text=True)
    sections = re.findall(r'^\s*\d+\s+(\S+)\s+[^\n]*\n\s+([^\n]*)', listing, re.M)
    if not sections:
        raise ValueError('no ELF sections found')
    unexpected = [name for name, flags in sections if 'ALLOC' in flags.split(', ') and
                  name not in allowed]
    if unexpected:
        raise ValueError('unexpected allocated kernel sections: ' + ', '.join(unexpected))


if __name__ == '__main__':
    try:
        main(sys.argv[1])
    except (IndexError, OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f'kernel sections: {error}')
