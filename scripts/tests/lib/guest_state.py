"""Guest state at a known point: which tasks and processes are left, which one is the shell and
which process owns the keyboard. The screen shows what a program printed, not that it has ended.

guest_state.py <gdb socket> <results file> <tag> name=hex... option=value...

The names are the kernel symbols and offsets from kernel-symbols.sh: isr80h_handler, current_task,
task_head, task_tail, current_process (keyboard_owners: its first entry is console 1's keyboard
owner), processes, max (process slots), consoles, next, prev, tid (the task id), process, directory,
state (struct task), id, task, filename (struct process) and cs (struct
interrupt_frame); task_next and pause (IRQ_ON_AND_PAUSE), kernel_chunk and wait_key (the value of
TASK_WAIT_KEY). The getkey syscall number and the ring-3 code selector come from build/config/.

The rendezvous: QEMU's gdbstub stops the guest at one of two kinds of point, for the task named by
at= (the first task in the list, the shell, or the last one):
  - a getkey syscall (isr80h_handler) made by that task from ring 3 (the frame's cs) with its page
    directory in CR3. A task that asks for a key has finished everything it did before, and the
    kernel runs with interrupts off, so no other task is halfway through a syscall (an exit, a
    print) either;
  - a quiescent stop: the task waits for a key in syscall 33 (state TASK_WAIT_KEY) and the guest
    is at task_next (every switch of tasks) or IRQ_ON_AND_PAUSE (every task waits, the CPU is about
    to halt). The waiting task has finished everything it did before and the kernel is not in the
    middle of anything, at ring 0 and with its own page directory in CR3 (the task's directory is
    not loaded: the task is not running).
If the task list doesn't have tasks= entries yet (a program is still ending), or the task is in
neither state, the guest runs on and is stopped again, until timeout=. After a syscall stop in
another task it runs for a moment with only the quiescent stops armed: with the guest stopped at
every syscall, the virtual clock hardly moves, and a task that makes syscalls in a loop would
never let a tick (and so a switch of tasks) come.
At the rendezvous, with the guest stopped, it checks:
  <tag>_rendezvous      the stop above (getkey from ring 3 with the task's own CR3, or the quiescent
                        stop with the task in TASK_WAIT_KEY, ring 0 and the kernel's CR3)
  <tag>_list_consistent next/prev links, task_tail, every task's process points back to the task
                        and sits in its slot, the slots hold exactly the listed processes,
                        current_task is in the list
  <tag>_task_count      tasks= tasks in the list besides the shells of consoles 2 and up (each
                        console has its shell from boot; console 1's shell is the first task)
  <tag>_keyboard_owner  owner=first|last: current_process is that task's process
  <tag>_same_shell      shell=<file>: the first task, its process and its task id are the ones
                        saved there (task ids only go up, so a shell started again has a new one)
Options: save=<file> writes the first task, its process and its task id; screen=<file> writes the VGA text
screen as it is at the stop (the screen can't be halfway through a scroll there); memory=<hex address>,
<hex bytes>,<file> writes those bytes of memory as they are at the stop (e.g. the VGA page with its colours);
monitor=<file>,<command> writes what that QEMU monitor command prints at the stop (e.g. "info pic": no
interrupt handler is halfway through there, so every EOI the kernel sends is out).
No rendezvous before timeout= is reported as FAIL <tag>_timeout; any other error ends the session
as FAIL <tag>_session.
Then it detaches and the guest runs on. Run it only while no other debugger is attached.
"""

import struct
import sys
import time

from rsp import Results, Rsp, RspError, RspTimeout, read_config

RUN_FOR = 0.05     # seconds the guest runs on between two tries


class NoRendezvous(RspError):
    """timeout= ran out before the rendezvous: reported as <tag>_timeout."""


def walk(r, k):
    """[(task, process, page directory chunk, task id)] from task_head, and the problems found on the way."""
    tasks, bad = [], []
    prev, task = 0, r.read32(k["task_head"])
    while task:
        if len(tasks) == k["max"] + 1:
            bad.append("more than %d tasks in the list (a cycle?)" % k["max"])
            break
        process = r.read32(task + k["process"])
        if r.read32(task + k["prev"]) != prev:
            bad.append("task %#x prev %#x, expected %#x" % (task, r.read32(task + k["prev"]), prev))
        if not process or r.read32(process + k["task"]) != task:
            bad.append("task %#x: process %#x does not point back to it" % (task, process))
        tasks.append((task, process, r.read32(task + k["directory"]), r.read32(task + k["tid"])))
        prev, task = task, r.read32(task + k["next"])
    return tasks, bad


def name(r, k, process):
    return r.read(process + k["filename"], 64).split(b"\0")[0].decode("latin-1") if process else "-"


def vga_text(data):
    rows = []
    for i in range(0, 4000, 160):
        rows.append("".join(chr(c) if 32 <= c < 127 else " " for c in data[i:i + 160:2]).rstrip())
    return "\n".join(rows) + "\n"


def main():
    sock, result_path, tag = sys.argv[1:4]
    args = dict(a.split("=", 1) for a in sys.argv[4:])
    k = {n: int(args.pop(n), 16) for n in ("isr80h_handler", "current_task", "task_head", "task_tail",
                                            "current_process", "processes", "max", "consoles", "next", "prev", "tid", "process",
                                            "directory", "id", "task", "filename", "cs", "task_next", "pause",
                                            "kernel_chunk", "state", "wait_key")}
    config = read_config("build/config/rorthox-config.h")
    k["getkey"] = read_config("build/config/rorthox-syscalls.h")["SYSCALL_GETKEY"]
    k["user_cs"] = config["USER_CODE_SEGMENT"]
    at = args.get("at", "first")
    want = int(args.get("tasks", "1")) + k["consoles"] - 1
    timeout = float(args.get("timeout", "20"))
    res = Results(result_path)
    r = None
    deadline = time.monotonic() + timeout
    seen = "no stop yet"
    syscall_stop, ticks = k["isr80h_handler"], (k["task_next"], k["pause"])
    window = 0.0    # until when only the stops at a task switch or a halt are armed
    try:
        r = Rsp(sock)
        while True:
            now = time.monotonic()
            left = deadline - now
            if left <= 0:
                raise NoRendezvous("no rendezvous within %d s: %s" % (timeout, seen))
            # After a syscall stop in another task the guest runs on for a moment with the syscall
            # stop off: a task that makes syscalls in a loop would stop it again at once, the
            # virtual clock hardly moves and the switch of tasks that comes with a tick never shows.
            in_window = now < window
            armed = ticks if in_window else ticks + (syscall_stop,)
            for addr in list(r.breakpoints):
                if addr not in armed:
                    r.remove_breakpoint(addr)
            for addr in armed:
                if addr not in r.breakpoints:
                    r.add_breakpoint(addr)
            try:
                eip = r.cont(max(0.01, min(left, window - now)) if in_window else left)
            except RspTimeout:
                if not in_window:
                    # No stop before the deadline is the same answer as running out of time above.
                    raise NoRendezvous("no rendezvous within %d s: %s" % (timeout, seen))
                window = 0.0
                continue
            if eip not in armed:
                # A breakpoint another debugger left behind: the stack is not the kernel's.
                raise RspError("stopped at %#x, not at a breakpoint of this rendezvous" % eip)
            current = r.read32(k["current_task"])
            tasks, bad = walk(r, k)
            target = (tasks[0] if at == "first" else tasks[-1]) if tasks else None
            quiescent = eip != syscall_stop
            if quiescent:
                state = r.read32(target[0] + k["state"]) if target else None
                found = state == k["wait_key"]
                if not found:
                    seen = "the task is in state %s at a quiescent stop" % state
            else:
                esp = r.reg("esp")
                command, frame = struct.unpack("<II", r.read(esp + 4, 8))
                found = command == k["getkey"] and target and current == target[0]
            if found:
                if len(tasks) == want:
                    break
                seen = "%d tasks %s, expected %d" % (len(tasks), [name(r, k, t[1]) for t in tasks], want)
            if not quiescent:
                window = time.monotonic() + RUN_FOR

        cr3 = r.control_registers()["cr3"]
        if quiescent:
            # Nothing runs: the kernel's page directory is loaded, in ring 0.
            kernel = r.read32(r.read32(k["kernel_chunk"]))
            cs = r.reg("cs")
            res.add("%s_rendezvous" % tag, cs & 3 == 0 and cr3 & 0xFFFFF000 == kernel & 0xFFFFF000,
                    "task %#x waits for a key (stopped at %s): cs %#x, cr3 %#x, kernel directory %#x" %
                    (target[0], "IRQ_ON_AND_PAUSE" if eip == k["pause"] else "task_next", cs, cr3, kernel))
        else:
            cs = r.read32(frame + k["cs"])
            directory = r.read32(target[2])
            res.add("%s_rendezvous" % tag, cs == k["user_cs"] and cr3 & 0xFFFFF000 == directory,
                    "getkey of task %#x: frame cs %#x, cr3 %#x, task directory %#x" % (current, cs, cr3, directory))

        owner = r.read32(k["current_process"])
        slots = struct.unpack("<%dI" % k["max"], r.read(k["processes"], 4 * k["max"]))
        tail = r.read32(k["task_tail"])
        if tail != tasks[-1][0]:
            bad.append("task_tail %#x, last task %#x" % (tail, tasks[-1][0]))
        for t, p, _, _ in tasks:
            pid = struct.unpack("<H", r.read(p + k["id"], 2))[0] if p else -1
            if not (0 <= pid < k["max"]) or slots[pid] != p:
                bad.append("process %#x (id %d) not in its slot" % (p, pid))
        live = sorted(s for s in slots if s)
        if live != sorted(t[1] for t in tasks):
            bad.append("slots %s, processes in the list %s" %
                       (["%#x" % s for s in live], ["%#x" % t[1] for t in tasks]))
        where = "IRQ_ON_AND_PAUSE" if eip == k["pause"] else "task_next" if quiescent else "a getkey syscall"
        print("  %s: stopped at %s, tasks %s, current %#x, keyboard owner %#x" %
              (tag, where, ["%#x/%#x id %d %s" % (t, p, i, name(r, k, p)) for t, p, _, i in tasks], current, owner),
              flush=True)
        res.add("%s_list_consistent" % tag, not bad, "; ".join(bad))
        res.add("%s_task_count" % tag, len(tasks) == want, "%d tasks, expected %d" % (len(tasks), want))
        if "owner" in args:
            expected = tasks[0][1] if args["owner"] == "first" else tasks[-1][1]
            res.add("%s_keyboard_owner" % tag, owner == expected,
                    "current_process %#x, expected %#x" % (owner, expected))
        if "save" in args:
            with open(args["save"], "w") as f:
                f.write("%#x %#x %#x\n" % (tasks[0][0], tasks[0][1], tasks[0][3]))
        if "shell" in args:
            with open(args["shell"]) as f:
                shell = tuple(int(x, 16) for x in f.read().split())
            first = (tasks[0][0], tasks[0][1], tasks[0][3])
            res.add("%s_same_shell" % tag, first == shell,
                    "first task %#x/%#x id %d, the shell was %#x/%#x id %d" % (first + shell))
        if "screen" in args:
            with open(args["screen"], "w") as f:
                f.write(vga_text(r.read(0xB8000, 4000)))
        if "memory" in args:
            address, length, path = args["memory"].split(",", 2)
            data = r.read(int(address, 16), int(length, 16))
            with open(path, "wb") as f:
                f.write(data)
        if "monitor" in args:
            path, command = args["monitor"].split(",", 1)
            text = r.monitor(command)
            with open(path, "w") as f:
                f.write(text)
        r.detach()
    except (RspError, OSError) as e:
        res.add("%s_%s" % (tag, "timeout" if isinstance(e, NoRendezvous) else "session"), False, str(e))
        try:
            if r:
                r.detach()
        except Exception:
            pass
    return 0 if res.lines and all(line.startswith("PASS") for line in res.lines) else 1


if __name__ == "__main__":
    sys.exit(main())
