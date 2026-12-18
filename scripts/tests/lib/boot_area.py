"""boot-area.sh, debugger side: the boot sector loads the whole kernel area, every sector once.

QEMU waits at reset. Break at KERNEL_LOAD_ADDRESS, the far jump's target, where nothing of the
kernel has run yet (stack_guard_init and the .data stores come later), and compare the memory
the boot sector filled with the kernel file the test put in sectors 1..KERNEL_SECTORS: every byte
of the window, and the 512 bytes after it must still be zero (a read of one sector too many
brings in the start of FAT 1). Then detach and let the OS boot.

Usage: boot_area.py <gdb socket> <kernel area file> <results file>
"""

import sys

from rsp import Results, Rsp, read_config

AFTER = 512


def main():
    sock, area_path, result_path = sys.argv[1:4]
    res = Results(result_path)
    config = read_config("build/config/rorthox-config.inc")
    load = config["KERNEL_LOAD_ADDRESS"]
    size = config["KERNEL_SECTORS"] * config["SECTOR_SIZE"]
    with open(area_path, "rb") as f:
        area = f.read()
    res.add("area_size", len(area) == size, "%d bytes in the file, the window is %d" % (len(area), size))

    r = Rsp(sock)
    r.add_breakpoint(load)
    eip = r.cont(120)
    r.remove_breakpoint(load)
    res.add("at_load_address", eip == load, "stopped at %#x" % eip)

    mem = r.read(load, size + AFTER)
    bad = [i for i in range(size) if mem[i] != area[i]]
    sector = bad[0] // config["SECTOR_SIZE"] + 1 if bad else 0
    res.add("window_equals_file", not bad,
            "%d bytes differ, first in kernel sector %d (LBA %d)" % (len(bad), sector, sector))
    res.add("after_window_zero", not any(mem[size:]), "bytes after the window are not zero")
    r.detach()


if __name__ == "__main__":
    main()
