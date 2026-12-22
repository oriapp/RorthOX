"""The x86-64 kernel's GDT, TSS and IDT as the CPU sees them, from QEMU monitor output.

Usage: descriptors64.py <monitor.log> <kernel.map>
monitor.log holds "info registers" and "x /<n>gx" dumps of gdt (8 quadwords), tss (13) and idt
(512), at the addresses kernel.map gives. Prints "PASS <name>" or "FAIL <name>: <why>" per check.
Field layouts: Intel SDM Vol. 3A 3.4.5 (segment descriptors), 8.2.3 (the 16-byte TSS descriptor),
8.7 (the 64-bit TSS) and 6.14.1 (16-byte gates).
"""

import re
import sys

from rsp import read_map


def main(log_path, map_path):
    log = open(log_path, errors="replace").read().replace("\r", "")
    symbols, _ = read_map(map_path)
    memory = {}
    for addr, words in re.findall(r"^([0-9a-f]{16}): ((?:0x[0-9a-f]{16} ?)+)$", log, re.M):
        for i, word in enumerate(words.split()):
            for b in range(8):
                memory[int(addr, 16) + 8 * i + b] = (int(word, 16) >> (8 * b)) & 0xFF

    def read(addr, size):
        if any(addr + i not in memory for i in range(size)):
            raise KeyError("no dump of %#x" % addr)
        return sum(memory[addr + i] << (8 * i) for i in range(size))

    def register(pattern):
        found = re.findall(pattern, log, re.M)
        return found[-1] if found else None

    def check(name, ok, why):
        print(("PASS " if ok else "FAIL ") + name + ("" if ok else ": " + why))

    gdt, tss, idt = symbols["gdt"], symbols["tss"], symbols["idt"]
    text = (symbols["__text_start"], symbols["__text_end"])

    gdtr = register(r"^GDT=\s+([0-9a-f]+) ([0-9a-f]+)$")
    check("gdtr", gdtr and int(gdtr[0], 16) == gdt and int(gdtr[1], 16) == 0x3F, "GDTR %s, gdt at %#x" % (gdtr, gdt))
    idtr = register(r"^IDT=\s+([0-9a-f]+) ([0-9a-f]+)$")
    check("idtr", idtr and int(idtr[0], 16) == idt and int(idtr[1], 16) == 0xFFF, "IDTR %s, idt at %#x" % (idtr, idt))
    tr = register(r"^TR =([0-9a-f]{4}) ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+)")
    # QEMU's TR cache keeps the type ltr read (9); the busy bit goes to memory (tss_descriptor).
    check("tr", tr and int(tr[0], 16) == 0x30 and int(tr[1], 16) == tss and int(tr[2], 16) == 0x67
          and (int(tr[3], 16) >> 8) & 0x9D == 0x89, "TR %s, tss at %#x" % (tr, tss))
    segments = {s: register(r"^%s\s*=([0-9a-f]{4}) " % s) for s in ("CS", "SS", "DS", "ES")}
    check("segments", segments == {"CS": "0008", "SS": "0010", "DS": "0010", "ES": "0010"}, str(segments))

    def segment(slot):
        d = read(gdt + 8 * slot, 8)
        return {"access": (d >> 40) & 0xFF, "l": (d >> 53) & 1, "db": (d >> 54) & 1}

    code, data, user_data, user_code = segment(1), segment(2), segment(4), segment(5)
    check("gdt_kernel", code == {"access": 0x9B, "l": 1, "db": 0} and data["access"] == 0x93,
          "code %s, data %s" % (code, data))
    check("gdt_null_0x18", read(gdt, 8) == 0 and read(gdt + 0x18, 8) == 0, "slots 0 and 0x18 must be null")
    check("gdt_user", user_code == {"access": 0xFB, "l": 1, "db": 0} and user_data["access"] == 0xF3,
          "code %s, data %s" % (user_code, user_data))
    low, high = read(gdt + 0x30, 8), read(gdt + 0x38, 8)
    base = (low >> 16) & 0xFFFFFF | ((low >> 56) & 0xFF) << 24 | (high & 0xFFFFFFFF) << 32
    limit = low & 0xFFFF | ((low >> 48) & 0xF) << 16
    check("tss_descriptor", base == tss and limit == 0x67 and (low >> 40) & 0xFF == 0x8B
          and (low >> 55) & 1 == 0 and high >> 32 == 0, "base %#x limit %#x access %#x" % (base, limit, (low >> 40) & 0xFF))

    ist = [read(tss + 0x24 + 8 * i, 8) for i in range(7)]
    check("tss_ist", all(ist[:3]) and len(set(ist[:3])) == 3 and all(s % 16 == 0 for s in ist[:3])
          and not any(ist[3:]), "IST1-7 %s" % [hex(s) for s in ist])
    check("tss_iomap_base", read(tss + 0x66, 2) == 104, "I/O map base %d" % read(tss + 0x66, 2))

    targets, bad, dpl, ist_of = set(), [], {}, {}
    for v in range(256):
        lo, hi = read(idt + 16 * v, 8), read(idt + 16 * v + 8, 8)
        target = lo & 0xFFFF | ((lo >> 48) & 0xFFFF) << 16 | (hi & 0xFFFFFFFF) << 32
        if (lo >> 16) & 0xFFFF != 0x08 or (lo >> 40) & 0x9F != 0x8E or (lo >> 35) & 0x1F or hi >> 32 \
                or not text[0] <= target < text[1]:
            bad.append(v)
        targets.add(target)
        dpl[v], ist_of[v] = (lo >> 45) & 3, (lo >> 32) & 7
    check("idt_gates", not bad and len(targets) == 256,
          "vectors %s are not present 64-bit interrupt gates to selector 0x08 in the kernel's code" % bad[:8])
    want_dpl3 = {3, 4}
    check("idt_dpl", {v for v in dpl if dpl[v] == 3} == want_dpl3 and set(dpl.values()) <= {0, 3},
          "DPL 3 gates %s" % sorted(v for v in dpl if dpl[v]))
    want_ist = {2: 2, 8: 1, 18: 3}
    check("idt_ist", {v: s for v, s in ist_of.items() if s} == want_ist,
          "IST gates %s" % {v: s for v, s in ist_of.items() if s})
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(*sys.argv[1:]))
    except (OSError, KeyError, TypeError) as error:
        print("FAIL descriptors64: %s" % error)
        sys.exit(1)
