#!/usr/bin/env python3
"""Reject allocated ELF sections not covered by the flat kernel's linker map."""
import re
import subprocess
import sys


def main(path):
    listing = subprocess.check_output(['i686-elf-objdump', '-h', path], text=True)
    sections = re.findall(r'^\s*\d+\s+(\S+)\s+[^\n]*\n\s+([^\n]*)', listing, re.M)
    if not sections:
        raise ValueError('no ELF sections found')
    unexpected = [name for name, flags in sections if 'ALLOC' in flags.split(', ') and
                  name not in {'.text', '.asm', '.rodata', '.data', '.bss'}]
    if unexpected:
        raise ValueError('unexpected allocated kernel sections: ' + ', '.join(unexpected))


if __name__ == '__main__':
    try:
        main(sys.argv[1])
    except (IndexError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f'kernel sections: {error}')
