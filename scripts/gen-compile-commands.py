#!/usr/bin/env python3
"""Collect actual C compile commands for the current ordered kernel objects."""
import json
from pathlib import Path
import shlex
import sys

output = Path(sys.argv[1])
entries = []
for object_name in sys.argv[2:]:
    obj = Path(object_name)
    cmdfile = obj.parent / ('.' + obj.name + '.cmd')
    line = cmdfile.read_text().strip()
    if not line.startswith('savedcmd_') or ' := ' not in line:
        raise ValueError(f'missing C compilation command: {cmdfile}')
    command = line.split(' := ', 1)[1]
    words = shlex.split(command)
    if '-c' not in words:
        raise ValueError(f'not a C compilation command: {cmdfile}')
    source = words[words.index('-c') + 1]
    entries.append({'directory': str(Path.cwd()), 'file': source, 'command': command})
output.write_text(json.dumps(entries, indent=2) + '\n')
