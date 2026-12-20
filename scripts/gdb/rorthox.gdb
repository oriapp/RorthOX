# gdb commands for RorthOX. Start QEMU with `make debug` (or `make replay`), then from the
# top of the checkout:
#
#   gdb-multiarch -x scripts/gdb/rorthox.gdb
#
# This loads the debug kernel's symbols (out/debug/bin/kernel.debug) and connects to QEMU on
# localhost:1234 (localhost:$GDB_PORT when GDB_PORT is set, as for make debug).
# RORTHOX_SYMBOLS=<file> and RORTHOX_GDB_TARGET=<host:port> change them;
# RORTHOX_GDB_TARGET=none only defines the commands. Sourced after a connection (VS Code),
# it only defines the commands. Needs a gdb with Python (gdb-multiarch on Ubuntu has it).
#
#   rx-tasks                    the task list: id, pid/parent pid, state, saved eip, path; * = current task
#   rx-current                  the current task and process, and where the CPU is
#   rx-pagewalk <address>       the page directory and page table entries for a virtual address
#                               under the current CR3, flags decoded
#   rx-log [n]                  the newest n lines of the kernel log ring (default 10)
#   rx-syscalls [<number>|off]  print each syscall (or only <number>) as it is called; off stops it
#   rx-kbd                      lock keys, the keyboard LED update in flight, who gets the keys
#   rx-irqs                     interrupts per PIC line since boot, and the spurious IRQ7/IRQ15 counts
#   rx-ata                      the disk driver: polling or IRQ 14, the command in flight, last status, failures
#   rx-locks                    the filesystem lock: owner, depth and waiters; the task waiting for the disk
#   rx-procs                    the process table: slot, pid, parent pid, console, unread child exits, kill pending / exiting, task state, path, current directory; * = gets the keys
#   rx-consoles                 the consoles: which is on the screen, each one's keyboard owner, leader and cursor
#
# QEMU runs these under TCG (make debug), so `break` works from the first instruction. Under KVM,
# use `hbreak` for anything set before the kernel is loaded.

set architecture i386

python
import os

import gdb


def rx_read32(address):
    return int.from_bytes(bytes(gdb.selected_inferior().read_memory(address, 4)), "little")


def rx_text(value):
    """A char array or char * as text, NULL-safe, non-printable bytes as '?'."""
    try:
        if value.type.strip_typedefs().code == gdb.TYPE_CODE_PTR and int(value) == 0:
            return "(null)"
        raw = value.string(encoding="latin-1", errors="replace")
    except gdb.error as e:
        return "(unreadable: %s)" % e
    return "".join(c if " " <= c <= "~" else "?" for c in raw)


def rx_need_target():
    if gdb.selected_thread() is None:
        raise gdb.GdbError("not connected to QEMU (make debug, then target remote localhost:1234)")


def rx_connected():
    try:
        return gdb.selected_inferior().connection is not None
    except AttributeError:
        return gdb.selected_inferior().pid != 0


def rx_setup():
    symbols = os.environ.get("RORTHOX_SYMBOLS", "out/debug/bin/kernel.debug")
    target = os.environ.get("RORTHOX_GDB_TARGET",
                            "localhost:" + os.environ.get("GDB_PORT", "1234"))
    if not gdb.objfiles():
        if os.path.isfile(symbols):
            gdb.execute("file " + symbols)
        else:
            print("rorthox.gdb: %s not found (make PROFILE=debug all)" % symbols)
    if target != "none" and not rx_connected():
        gdb.execute("target remote " + target)


def rx_keyboard_owner():
    """The process that gets the keys: the keyboard owner of the console on the screen (0 for none)."""
    return gdb.parse_and_eval("keyboard_owners")[int(gdb.parse_and_eval("vt_visible"))]


def rx_queue_name(address):
    """A wait queue by its symbol (e.g. a lock's queue), else its address; none for 0."""
    if address == 0:
        return "no queue"
    try:
        where = gdb.execute("info symbol 0x%x" % address, to_string=True).strip()
    except gdb.error:
        where = ""
    if " in section " in where:
        return "%s (0x%08x)" % (where.split(" in section ")[0], address)
    return "queue 0x%08x" % address


class RxTasks(gdb.Command):
    """The task list: id, process id, state, saved eip and program path. * marks the current task."""

    def __init__(self):
        super().__init__("rx-tasks", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        current = int(gdb.parse_and_eval("current_task"))
        task = gdb.parse_and_eval("task_head")
        count = 0
        # The list is short (one task per process); the bound stops a damaged list going round.
        while int(task) != 0 and count < 256:
            t = task.dereference()
            if int(t["state"]) == int(gdb.parse_and_eval("TASK_SLEEPING")):
                state = "sleeping until tick %d" % int(t["wake_tick"])
            elif int(t["state"]) == int(gdb.parse_and_eval("TASK_WAIT_KEY")):
                state = "waiting for a key"
            elif int(t["state"]) == int(gdb.parse_and_eval("TASK_BLOCKED")):
                state = "blocked on %s, %s, kernel esp 0x%08x" % (
                    rx_queue_name(int(t["waiting_on"])),
                    "until tick %d" % int(t["wake_tick"]) if int(t["wait_timed"]) else "no deadline",
                    int(t["kernel_esp"]))
            else:
                state = "runnable"
            process = t["process"]
            if int(process) != 0:
                pid = "%d/%d" % (int(process["pid"]), int(process["parent_pid"]))
                path = rx_text(process["filename"])
            else:
                pid, path = "-", "(no process)"
            print("%s task %-3d pid/parent %-7s eip 0x%08x  %-28s %s" %
                  ("*" if int(task) == current else " ", int(t["id"]), pid,
                   int(t["registers"]["ip"]), state, path))
            task = t["next"]
            count += 1
        if count == 0:
            print("no tasks yet")


class RxCurrent(gdb.Command):
    """The current task, the process that owns the keyboard, and where the CPU is."""

    def __init__(self):
        super().__init__("rx-current", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        task = gdb.parse_and_eval("current_task")
        if int(task) == 0:
            print("current task: none (booting, or the task that ran has just ended)")
        else:
            process = task["process"]
            path = rx_text(process["filename"]) if int(process) != 0 else "(no process)"
            print("current task: %d  %s" % (int(task["id"]), path))
        process = rx_keyboard_owner()
        if int(process) == 0:
            print("current process: none")
        else:
            print("current process: pid %d  %s" % (int(process["pid"]), rx_text(process["filename"])))
        pc = int(gdb.parse_and_eval("$pc"))
        ring = int(gdb.parse_and_eval("$cs")) & 3
        where = gdb.execute("info symbol 0x%x" % pc, to_string=True).strip()
        print("cpu: ring %d  eip 0x%08x  %s" % (ring, pc, where))


PAGE_FLAGS = [(0x01, "present"), (0x02, "writable"), (0x04, "user"), (0x08, "write-through"),
              (0x10, "cache-disabled"), (0x20, "accessed"), (0x40, "dirty"), (0x80, "4MiB"),
              (0x100, "global")]


def rx_flags(entry, directory):
    names = []
    for bit, name in PAGE_FLAGS:
        # Bit 7 is PS in a directory entry and PAT in a table entry.
        if bit == 0x80 and not directory:
            name = "pat"
        if entry & bit:
            names.append(name)
    if entry & 0x01:
        if not entry & 0x02:
            names.append("read-only")
        if not entry & 0x04:
            names.append("supervisor")
    return " ".join(names) if names else "not present"


class RxPagewalk(gdb.Command):
    """rx-pagewalk <address>: the page directory and page table entry for a virtual address under
    the current CR3, with their flags. The tables are read through gdb, which reads virtual
    addresses: that works because every RorthOX page directory maps the kernel heap, where the
    tables are, one to one."""

    def __init__(self):
        super().__init__("rx-pagewalk", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        if not arg.strip():
            raise gdb.GdbError("usage: rx-pagewalk <address>")
        address = int(gdb.parse_and_eval(arg)) & 0xFFFFFFFF
        cr0 = int(gdb.parse_and_eval("$cr0")) & 0xFFFFFFFF
        cr3 = int(gdb.parse_and_eval("$cr3")) & 0xFFFFFFFF
        cr4 = int(gdb.parse_and_eval("$cr4")) & 0xFFFFFFFF
        if not cr0 & 0x80000000:
            print("paging is off (CR0.PG = 0): 0x%08x is the physical address" % address)
            return
        directory = cr3 & 0xFFFFF000
        pde_at = directory + (address >> 22) * 4
        pde = rx_read32(pde_at)
        print("CR3 0x%08x" % cr3)
        print("PDE %4d at 0x%08x = 0x%08x  %s" % (address >> 22, pde_at, pde, rx_flags(pde, True)))
        if not pde & 0x01:
            return
        if pde & 0x80 and cr4 & 0x10:
            print("0x%08x -> 0x%08x (4 MiB page)" % (address, (pde & 0xFFC00000) | (address & 0x3FFFFF)))
            return
        pte_at = (pde & 0xFFFFF000) + ((address >> 12) & 0x3FF) * 4
        pte = rx_read32(pte_at)
        print("PTE %4d at 0x%08x = 0x%08x  %s" % ((address >> 12) & 0x3FF, pte_at, pte, rx_flags(pte, False)))
        if pte & 0x01:
            print("0x%08x -> 0x%08x" % (address, (pte & 0xFFFFF000) | (address & 0xFFF)))


class RxLog(gdb.Command):
    """rx-log [n]: the newest n lines (default 10) of the kernel log ring."""

    def __init__(self):
        super().__init__("rx-log", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        n = int(gdb.parse_and_eval(arg)) if arg.strip() else 10
        if n < 1:
            raise gdb.GdbError("usage: rx-log [n], n >= 1")
        ring = gdb.parse_and_eval("klog_ring")
        size = ring.type.sizeof
        head = int(gdb.parse_and_eval("klog_head")) & 0xFFFFFFFF
        tail = int(gdb.parse_and_eval("klog_tail")) & 0xFFFFFFFF
        # Byte counters since boot; the ring holds the bytes from head to tail.
        length = (tail - head) & 0xFFFFFFFF
        if length > size:
            raise gdb.GdbError("the log ring looks damaged: head %#x tail %#x" % (head, tail))
        base = int(ring.address)
        start = head % size
        first = min(length, size - start)
        inferior = gdb.selected_inferior()
        data = bytes(inferior.read_memory(base + start, first)) if first else b""
        if length > first:
            data += bytes(inferior.read_memory(base, length - first))
        # Stopped inside klog_drop_oldest, head is in the middle of a line: drop that part, as
        # the kernel's reader does for a cursor.
        if head != 0 and bytes(inferior.read_memory(base + (head - 1) % size, 1)) != b"\n":
            data = data[data.find(b"\n") + 1:] if b"\n" in data else b""
        lines = data.decode("latin-1").split("\n")
        if lines and lines[-1] == "":
            lines.pop()
        for line in lines[-n:]:
            print("".join(c if " " <= c <= "~" else "?" for c in line))


class RxSyscallTrace(gdb.Breakpoint):
    def __init__(self, only):
        super().__init__("syscall_dispatch")
        self.only = only

    def stop(self):
        number = int(gdb.parse_and_eval("args->nr"))
        if self.only is not None and number != self.only:
            return False
        names = gdb.parse_and_eval("syscall_names")
        count = names.type.sizeof // names[0].type.sizeof
        # number comes straight from the program's eax: only names inside the table, and a
        # slot this build leaves out is NULL.
        name = "(unknown)"
        words = []
        if 0 <= number < count and int(names[number]) != 0:
            name = rx_text(names[number])
            # The argument registers this syscall reads, as arch_syscall_args put them in args.
            nargs = int(gdb.parse_and_eval("syscall_nargs")[number])
            words = ["%#x" % int(gdb.parse_and_eval("args->arg[%d]" % i)) for i in range(nargs)]
        task = gdb.parse_and_eval("current_task")
        path = "(no task)"
        if int(task) != 0 and int(task["process"]) != 0:
            path = rx_text(task["process"]["filename"])
        print("syscall %d %s(%s)  %s" % (number, name, ", ".join(words), path))
        return False


class RxSyscalls(gdb.Command):
    """rx-syscalls [<number>|off]: print every syscall (or only <number>) as it is called,
    with its argument words and the calling program; off removes the trace. The shell asks for
    keys in a loop (syscall 2), so tracing everything is busy while it waits."""

    def __init__(self):
        super().__init__("rx-syscalls", gdb.COMMAND_USER)
        self.trace = None

    def invoke(self, arg, from_tty):
        rx_need_target()
        arg = arg.strip()
        # gdb's own delete may have removed the breakpoint already.
        if self.trace is not None and self.trace.is_valid():
            self.trace.delete()
        self.trace = None
        if arg == "off":
            print("syscall trace off")
            return
        only = int(gdb.parse_and_eval(arg)) if arg else None
        self.trace = RxSyscallTrace(only)
        print("tracing %s; continue to see them, rx-syscalls off to stop" %
              ("syscall %d" % only if only is not None else "every syscall"))


class RxKbd(gdb.Command):
    """The keyboard: Caps, Num and Scroll Lock, the LED update in flight, and the process that
    gets the keys."""

    PHASES = {0: "idle", 1: "waiting for the ACK of 0xED", 2: "waiting for the ACK of the LED byte"}

    def __init__(self):
        super().__init__("rx-kbd", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        leds = gdb.parse_and_eval("keyboard_leds")
        wanted = int(leds["wanted"])
        print("locks: caps %s  num %s  scroll %s" % tuple(
            "on" if wanted & bit else "off" for bit in (4, 2, 1)))
        phase = int(leds["phase"])
        line = "leds: wanted 0x%02x  %s" % (wanted, self.PHASES.get(phase, "phase %d?" % phase))
        if phase != 0:
            ticks = int(gdb.parse_and_eval("jiffies")) - int(leds["tick"])
            line += " (LED byte 0x%02x, %d resends, sent %d ticks ago)" % (
                int(leds["sent"]), int(leds["resends"]), ticks & 0xFFFFFFFF)
        if int(leds["resync"]):
            line += ", one more update to come"
        print(line)
        process = rx_keyboard_owner()
        if int(process) == 0:
            print("keys go to: no process")
        else:
            print("keys go to: pid %d  %s" % (int(process["pid"]), rx_text(process["filename"])))


class RxIrqs(gdb.Command):
    """Interrupts per PIC line since boot (what syscall 34 returns), then the spurious IRQ7 and
    IRQ15 counts, which no line counts."""

    def __init__(self):
        super().__init__("rx-irqs", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        counts = gdb.parse_and_eval("irq_count")
        # One counter per PIC line: the array's length is RORTHOX_IRQ_LINES
        first, last = counts.type.range()
        for irq in range(first, last + 1):
            print("irq %2d: %d" % (irq, int(counts[irq]) & 0xFFFFFFFF))
        print("spurious: irq 7: %d  irq 15: %d" % (
            int(gdb.parse_and_eval("spurious_irq7")) & 0xFFFFFFFF,
            int(gdb.parse_and_eval("spurious_irq15")) & 0xFFFFFFFF))


class RxAta(gdb.Command):
    """The disk driver (kernel/disk/disk.c): whether its waits poll (boot) or halt until IRQ 14,
    the command in flight, the last status a wait read, IRQ 14's count and the failed commands."""

    COMMANDS = {0x20: "READ SECTORS", 0x30: "WRITE SECTORS", 0xE7: "FLUSH CACHE", 0xEC: "IDENTIFY DEVICE"}
    STATUS_BITS = ((0x80, "BSY"), (0x40, "DRDY"), (0x20, "DF"), (0x08, "DRQ"), (0x01, "ERR"))

    def __init__(self):
        super().__init__("rx-ata", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        mode = int(gdb.parse_and_eval("ata_irq_mode"))
        print("waits: %s" % ("block until IRQ 14 or the next tick" if mode else "poll (boot)"))
        command = int(gdb.parse_and_eval("ata_command")) & 0xFF
        if command:
            print("command: 0x%02x %s" % (command, self.COMMANDS.get(command, "?")))
        else:
            print("command: none")
        status = int(gdb.parse_and_eval("ata_last_status")) & 0xFF
        bits = [name for bit, name in self.STATUS_BITS if status & bit]
        print("last status: 0x%02x %s" % (status, " ".join(bits) if bits else "-"))
        print("irq 14: %d" % (int(gdb.parse_and_eval("irq_count[14]")) & 0xFFFFFFFF))
        print("timeouts: %d  errors: %d" % (
            int(gdb.parse_and_eval("ata_timeouts")) & 0xFFFFFFFF,
            int(gdb.parse_and_eval("ata_errors")) & 0xFFFFFFFF))


class RxLocks(gdb.Command):
    """The filesystem lock (kernel/fs/file.c): who holds it and how deep, and the tasks waiting
    for it in the order they get it; then the task waiting for the disk."""

    def __init__(self):
        super().__init__("rx-locks", gdb.COMMAND_USER)

    @staticmethod
    def task_name(task):
        t = task.dereference()
        process = t["process"]
        if int(process) == 0:
            return "task %d (no process)" % int(t["id"])
        return "task %d pid %d %s" % (int(t["id"]), int(process["pid"]), rx_text(process["filename"]))

    def queue(self, name):
        task = gdb.parse_and_eval(name)["head"]
        count = 0
        # A task waits on one queue at a time; the bound stops a damaged one going round.
        while int(task) != 0 and count < 256:
            print("  %d. %s" % (count + 1, self.task_name(task)))
            task = task.dereference()["wait_next"]
            count += 1
        if count == 0:
            print("  none")

    def invoke(self, arg, from_tty):
        rx_need_target()
        lock = gdb.parse_and_eval("fs_lock_state")
        depth = int(lock["depth"])
        if depth == 0:
            print("fs_lock: free")
        elif int(lock["owner"]) == 0:
            print("fs_lock: held by the booting kernel, depth %d" % depth)
        else:
            print("fs_lock: held by %s, depth %d" % (self.task_name(lock["owner"]), depth))
        print("waiting for fs_lock:")
        self.queue("fs_lock_waiters")
        print("waiting for the disk:")
        self.queue("ata_queue")


class RxProcs(gdb.Command):
    """The process table: slot, pid, parent pid, console, unread child exits (wait), kill pending and exiting
    (kill), task state, program path and current directory. * marks the process that gets the keys."""

    STATES = {0: "runnable", 1: "sleeping", 2: "waiting for a key", 3: "blocked"}

    def __init__(self):
        super().__init__("rx-procs", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        table = gdb.parse_and_eval("processes")
        owner = int(rx_keyboard_owner())
        first, last = table.type.range()
        count = 0
        for slot in range(first, last + 1):
            process = table[slot]
            if int(process) == 0:
                continue
            p = process.dereference()
            task = p["task"]
            if int(task) == 0:
                state = "no task"
            else:
                number = int(task["state"])
                state = self.STATES.get(number, "state %d?" % number)
            # k: a kill is pending, x: the process is ending (process_terminate)
            ending = ("k" if int(p["kill_pending"]) else "-") + ("x" if int(p["exiting"]) else "-")
            print("%s slot %-2d pid %-3d parent %-3d console %d exits %-2d %s %-18s %-24s cwd %s" %
                  ("*" if int(process) == owner else " ", slot, int(p["pid"]), int(p["parent_pid"]), int(p["console"]) + 1,
                   int(p["exits_count"]), ending, state,
                   rx_text(p["filename"]), rx_text(p["cwd"])))
            count += 1
        if count == 0:
            print("no processes yet")


class RxConsoles(gdb.Command):
    """The consoles (Alt+F1 to Alt+F4): * marks the one on the screen; for each its keyboard owner, its
    leader (the shell started on it at boot) and where its cursor is."""

    def __init__(self):
        super().__init__("rx-consoles", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        rx_need_target()
        visible = int(gdb.parse_and_eval("vt_visible"))
        owners = gdb.parse_and_eval("keyboard_owners")
        consoles = gdb.parse_and_eval("vconsoles")
        table = gdb.parse_and_eval("processes")
        first, last = owners.type.range()
        for n in range(first, last + 1):
            owner = owners[n]
            keys = "keys to pid %d %s" % (int(owner["pid"]), rx_text(owner["filename"])) if int(owner) else "keys to nobody"
            leader = "none"
            low, high = table.type.range()
            for slot in range(low, high + 1):
                p = table[slot]
                if int(p) and bool(p["console_leader"]) and int(p["console"]) == n:
                    leader = "pid %d" % int(p["pid"])
            vt = consoles[n]
            print("%s console %d  %-40s leader %-8s cursor row %d col %d" %
                  ("*" if n == visible else " ", n + 1, keys, leader, int(vt["row"]), int(vt["col"])))


RxTasks()
RxCurrent()
RxPagewalk()
RxLog()
RxSyscalls()
RxKbd()
RxIrqs()
RxAta()
RxLocks()
RxProcs()
RxConsoles()
rx_setup()
end
