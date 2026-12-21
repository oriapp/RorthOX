#!/usr/bin/env python3
"""Read the time fields of FAT16 directory entries from a disk image (an independent reader for
scripts/tests/file-dates.sh: it shares no code with the kernel).

  dirent_times.py entry <image> <path>     the entry <path> names (short or long name, any case, / between parts)
  dirent_times.py dots <image> <dir>       the `.` and `..` records of directory <dir>
  dirent_times.py list <image> <dir>...    every entry of each directory ("" is the root), `.` and `..` included
  dirent_times.py clusters <image>         the number of data clusters (what fsck.fat reports)

One line per entry: <created date> <created time> <tenths> <access date> <modified date> <modified time>
<attribute> <size> <path>, the FAT words as 0x hex and the rest as decimal. Long-name records, deleted
slots and the volume label are not entries. Exits 1 with a message if a path doesn't exist.
"""
import struct
import sys


class Image:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        (self.bps, self.spc, reserved, fats, self.root_entries, _total, _media, spf) = struct.unpack_from(
            '<HBHBHHBH', self.data, 11)
        self.fat = reserved * self.bps
        self.root = (reserved + fats * spf) * self.bps
        self.start = self.root + self.root_entries * 32

    def chain(self, cluster):
        out = []
        while 2 <= cluster < 0xFFF8:
            out.append(cluster)
            cluster = struct.unpack_from('<H', self.data, self.fat + 2 * cluster)[0]
        return out

    def directory(self, cluster):
        if cluster == 0:
            return self.data[self.root:self.start]
        size = self.spc * self.bps
        return b''.join(self.data[self.start + (c - 2) * size:self.start + (c - 1) * size] for c in self.chain(cluster))

    def entries(self, cluster):
        """(long name or None, short name, raw 32 bytes) of every live entry of a directory."""
        data = self.directory(cluster)
        pieces = []
        for o in range(0, len(data), 32):
            raw = data[o:o + 32]
            if raw[0] == 0:
                break
            if raw[0] == 0xE5:
                pieces = []
                continue
            if raw[11] & 0x3F == 0x0F:
                pieces.append(raw[1:11] + raw[14:26] + raw[28:32])
                continue
            if raw[11] & 0x08:
                pieces = []
                continue
            base, ext = raw[0:8].decode('latin-1').rstrip(), raw[8:11].decode('latin-1').rstrip()
            short = base + ('.' + ext if ext else '')
            long_name = None
            if pieces:
                text = b''.join(reversed(pieces)).decode('utf-16-le')
                long_name = text.split('\0')[0].split('\uffff')[0]
            pieces = []
            yield long_name, short, raw

    def lookup(self, path):
        cluster, raw = 0, None
        for part in [p for p in path.split('/') if p]:
            for long_name, short, e in self.entries(cluster):
                if part.lower() in (short.lower(), (long_name or '').lower()):
                    cluster, raw = struct.unpack_from('<H', e, 26)[0], e
                    break
            else:
                sys.exit('%s: no such entry in %s' % (part, path))
        return cluster, raw


def line(name, raw):
    (tenths, ctime, cdate, adate, _high, mtime, mdate, _cluster, size) = struct.unpack_from('<xBHHHHHHHI', raw, 12)
    return '0x%04x 0x%04x %d 0x%04x 0x%04x 0x%04x %d %d %s' % (cdate, ctime, tenths, adate, mdate, mtime, raw[11],
                                                                 size, name)


def main(argv):
    if len(argv) < 2 or (len(argv) < 3 and argv[0] != 'clusters'):
        sys.exit(__doc__)
    cmd, img = argv[0], Image(argv[1])
    if cmd == 'clusters':
        print((struct.unpack_from('<H', img.data, 19)[0] - img.start // img.bps) // img.spc)
    elif cmd == 'entry':
        print(line(argv[2], img.lookup(argv[2])[1]))
    elif cmd == 'dots':
        for _long, short, raw in img.entries(img.lookup(argv[2])[0]):
            if short in ('.', '..'):
                print(line(argv[2] + '/' + short, raw))
    elif cmd == 'list':
        for d in argv[2:]:
            for long_name, short, raw in img.entries(img.lookup(d)[0]):
                print(line((d + '/' if d else '') + (long_name or short), raw))
    else:
        sys.exit(__doc__)


main(sys.argv[1:])
