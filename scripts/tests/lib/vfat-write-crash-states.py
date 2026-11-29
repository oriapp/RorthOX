#!/usr/bin/env python3
"""fsck.fat on the crash states fat-vfat-write.c exported: what a stop at any write or flush may leave.

  vfat-write-crash-states.py <dir> <cuts.txt> <clusters> <what>

<cuts.txt> lists "<image>\\t<live|dead>" (live: the short entry of the new file is on the media with its
long-name records; dead: it is not). Every image is checked with fsck.fat -n (LC_ALL=C), which must
exit 0 or 1 and print the version line, the summary line "<image>: N files, U/<clusters> clusters" and nothing
on stderr. Between them only these findings may appear:
  - an orphaned long-name part or a fragment outside a sequence (records written before their short entry),
  - FATs that differ (using the first), and clusters it would reclaim (a growing directory stopped
    between its steps).
A live image must have no finding at all and exit 0. Anything else (a cross-link, a bad directory, a
file's size, an unknown line) fails. Prints "<what>: N crash states checked, L live (clean), D dead
(findings: ...)" and, as its last line, "<what>: crash states ok" or the first thing wrong.
"""
import os
import re
import subprocess
import sys

ALLOWED = [
    r'Orphaned long file name part ".*"',
    r'  Auto-deleting\.',
    r'Long filename fragment ".*" found outside a LFN sequence\.',
    r'  \(Maybe the start bit is missing on the last fragment\)',
    r'  Not auto-correcting this\.',
    r'FATs differ but appear to be intact\.',
    r'  Using first FAT\.',
    r'Reclaimed [0-9]+ unused clusters? \([0-9]+ bytes\)\.',
    r'',
    r'Leaving filesystem unchanged\.',
]


def main(directory, manifest, clusters, what):
    os.environ['LC_ALL'] = 'C'
    fsck = os.environ.get('FSCK_FAT', 'fsck.fat')
    entries = [line.rstrip('\n').split('\t') for line in open(manifest) if line.strip()]
    live = dead = 0
    kinds = set()
    for image, state in entries:
        path = os.path.join(directory, image)
        try:
            r = subprocess.run([fsck, '-n', path], capture_output=True, text=True)
        except OSError as e:
            print('%s: crash states: cannot run %s: %s' % (what, fsck, e))
            return 1
        lines = r.stdout.splitlines()
        problem = None
        if r.stderr:
            problem = 'stderr: ' + r.stderr.splitlines()[0]
        elif r.returncode not in (0, 1):
            problem = 'exit status %d' % r.returncode
        elif len(lines) < 2 or not re.match(r'^fsck\.fat [0-9][0-9.]* \([0-9-]+\)$', lines[0]):
            problem = 'no version line'
        elif not re.match(r'^%s: [0-9]+ files, [0-9]+/%s clusters$' % (re.escape(path), clusters), lines[-1]):
            problem = 'summary: ' + lines[-1]
        else:
            findings = lines[1:-1]
            for line in findings:
                if not any(re.fullmatch(p, line) for p in ALLOWED):
                    problem = 'finding: ' + line
                    break
            if problem is None and state == 'live' and (findings or r.returncode != 0):
                problem = 'a live state is not clean: ' + (findings[0] if findings else 'exit %d' % r.returncode)
            if problem is None and state != 'live' and r.returncode == 1 and not findings:
                problem = 'exit 1 without a finding'
            if problem is None:
                for line in findings:
                    kinds.add(re.sub(r'"[^"]*"', '"..."', re.sub(r'[0-9]+', 'N', line)).strip())
        if problem:
            print('%s: crash states: %s: %s' % (what, image, problem))
            return 1
        if state == 'live':
            live += 1
        else:
            dead += 1
    if live < 1 or dead < 10:
        print('%s: crash states: only %d live and %d dead states in %s' % (what, live, dead, manifest))
        return 1
    print('%s: %d crash states checked, %d live (clean), %d dead (%d kinds of finding)' % (what, live + dead, live, dead, len(kinds - {''})))
    print('%s: crash states ok' % what)
    return 0


if __name__ == '__main__':
    if len(sys.argv) != 5:
        print('usage: vfat-write-crash-states.py <dir> <cuts.txt> <clusters> <what>', file=sys.stderr)
        sys.exit(2)
    sys.exit(main(*sys.argv[1:]))
