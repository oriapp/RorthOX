"""Debugger side of early-fault.sh.

early_fault.py <socket> <map> <config> <results>

QEMU waits at reset. Break at kheap_init, the first thing kernel_main does that needs the heap, and
check that the IDT is already loaded (paging still off, interrupts off). Then put a ud2 at eip and
let the guest run on: the #UD has to reach the kernel's own handler. Without an IDT it ends in a
triple fault. The panic, the halt and QEMU still running are checked by the bash test.
"""

import sys

from rsp import EFLAGS_IF, Results, Rsp, RspError, read_config, read_map


def main(sock, map_path, config_path, result_path):
    res = Results(result_path)
    symbols, _ = read_map(map_path)
    kernel_cs = read_config(config_path)["KERNEL_CODE_SELECTOR"]
    r = Rsp(sock)
    try:
        r.add_breakpoint(symbols["kheap_init"])
        eip = r.cont(60)
        cr = r.control_registers()
        res.add("stopped_before_heap", eip == symbols["kheap_init"] and r.reg("cs") == kernel_cs and
                not cr["cr0"] & 0x80000000 and not r.reg("eflags") & EFLAGS_IF,
                "eip %#x cs %#x cr0 %#x eflags %#x" % (eip, r.reg("cs"), cr["cr0"], r.reg("eflags")))
        res.add("idt_loaded", cr["idt_base"] == symbols["idt_descriptors"] and cr["idt_limit"] != 0,
                "idtr base %#x limit %#x (want %#x)" % (cr["idt_base"], cr["idt_limit"], symbols["idt_descriptors"]))
        r.remove_breakpoint(symbols["kheap_init"])
        r.write(eip, b"\x0f\x0b")       # ud2
        r.detach()
    except (RspError, OSError, KeyError) as e:
        res.add("session", False, str(e))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:5]))
