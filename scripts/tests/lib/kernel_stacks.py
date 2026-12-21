"""kernel-stacks.sh, debugger side: every task enters the kernel on a stack of its own.

kernel_stacks.py <socket> <map> <results> task_process=<offset> process_id=<offset> task_state=<offset>
                 task_kernel_esp=<offset> task_registers=<offset> wait_queue_head=<offset>   (offsets in hex)

Three tasks (programs/stktest: the first one is process 0, the shell of console 1, and the two it starts
get the next free slots after the other consoles' shells, which only wait for a key and never enter
the kernel again) sleep in a loop. The process ids are the slot numbers; the three are the first three
ids seen, and an entry from a fourth is an error. At every syscall entry
(isr80h_handler) the debugger reads the TSS esp0 and the CPU frame the entry left there, and it
checks, once every task has been seen four times:
  - the first process keeps the old stack top, and each one's top lies its slot number of whole slots
    below it (same distance every time, the slots inside the TSS stack region); the slot size is what
    two of them differ by, over the distance of their slot numbers;
  - every entry's frame (eip cs eflags esp ss, user code and data selectors) lies right below that
    task's own top, and the kernel stack pointer is inside the task's own slot;
  - at an entry of another task, the frame at the first process's top is still its own: the eip cs
    eflags esp ss the kernel saved for it at its last entry from ring 3. That entry may be a syscall
    or an interrupt (a tick preempts it in ring 3 and another task runs); an entry of another task on
    that stack would leave that task's frame there (the three tasks' frames differ, so a shared stack
    would show);
  - the lowest word of every slot holds the same non-zero guard word.
Then it waits for a stop at which a task is blocked on the disk wait (the last process reads its file on a
throttled drive: the wait queue of the ATA channel holds it) and checks that the stack pointer saved for it
lies inside its own slot, where it resumes.
Then, while the task of the second process sleeps, it writes 0 over the lowest word of its slot and lets
the guest run: the next switch to that task must reach PANIC before the task enters the kernel again
(the shell script looks at the panic report on the debug log).
"""

import struct
import sys
import time

from rsp import Results, Rsp, RspError, kernel_stack_top, read_config, read_map

STOPS = 4           # entries seen of each task before judging
MIN_SLOT = 0x4000   # a slot must hold the deepest kernel path (about 7 KiB) several times
REGISTERS_IP = 28   # ip cs flags esp ss: offsets 28..47 of struct registers, the CPU frame's order (task.h)
SLEEPING = 1        # enum task_state
BLOCKED = 3


def main():
    sock, map_path, result_path = sys.argv[1:4]
    opt = {k: int(v, 16) for k, v in (a.split("=") for a in sys.argv[4:])}
    config = read_config("build/config/rorthox-config.h", "build/config/rorthox-config.inc")
    symbols, _ = read_map(map_path)
    res = Results(result_path)
    r = Rsp(sock)
    entry = symbols["isr80h_handler"]
    r.add_breakpoint(entry)

    def current_pid():
        task = r.read32(symbols["current_task"])
        return task, r.read32(r.read32(task + opt["task_process"]) + opt["process_id"]) & 0xFFFF   # uint16_t

    def next_entry(timeout=30):
        """Run to the next syscall entry: (task, process id, tss.esp0, kernel esp)."""
        if r.cont(timeout) != entry:
            raise RspError("stopped somewhere else")
        task, pid = current_pid()
        return task, pid, kernel_stack_top(r, symbols), r.reg("esp")

    try:
        tops, frames, tasks = {}, {}, {}
        inside, kept = [], []
        seen = {}
        shell = None   # the first process's top
        deadline = time.monotonic() + 60
        while (len(seen) < 3 or min(seen.values()) < STOPS) and time.monotonic() < deadline:
            task, pid, top, esp = next_entry()
            if pid not in seen and len(seen) == 3:
                raise RspError("an entry from process %d" % pid)
            seen[pid] = seen.get(pid, 0) + 1
            tasks[pid] = task
            tops.setdefault(pid, set()).add(top)
            frame = r.read(top - 20, 20)
            frames.setdefault(pid, set()).add(frame[:8] + frame[12:])   # eip cs, esp ss (eflags varies)
            inside.append((pid, top, esp, struct.unpack("<5I", frame)))
            if pid == 0:
                shell = top
            elif shell is not None:
                saved = r.read(tasks[0] + opt["task_registers"] + REGISTERS_IP, 20)
                kept.append(r.read(shell - 20, 20) == saved)
        res.add("all_tasks_seen", len(seen) == 3 and min(seen.values()) >= STOPS and 0 in seen,
                "entries per process %s" % seen)
        # The three slot numbers in order: the first process (0), the one it started, the last one
        ids = sorted(seen)
        if len(ids) != 3:
            raise RspError("entries from processes %s, expected three" % ids)
        a, b, c = ids

        one = [sorted(tops.get(p, [0])) for p in ids]
        res.add("one_top_each", all(len(t) == 1 for t in one), "esp0 values %s" % one)
        t0, t1, t2 = (t[0] for t in one)
        slot = (t1 - t2) // (c - b) if c > b else 0
        print("  esp0 of processes %d, %d, %d: %#x %#x %#x (slot %#x)" % (a, b, c, t0, t1, t2, slot), flush=True)
        top = config["RORTHOX_KERNEL_TSS_STACK_TOP"]
        res.add("first_top_unchanged", a == 0 and t0 == top, "esp0 of process %d %#x" % (a, t0))
        res.add("slots_apart", slot >= MIN_SLOT and slot % 16 == 0 and all(t == top - p * slot for p, t in zip(ids, (t0, t1, t2))),
                "esp0 %#x %#x %#x of processes %s, slot %#x" % (t0, t1, t2, ids, slot))
        low = config["RORTHOX_KERNEL_TSS_STACK_TOP"] - config["RORTHOX_KERNEL_TSS_STACK_SIZE"]
        res.add("slots_in_region", t2 - slot >= low, "lowest slot starts at %#x, region at %#x" % (t2 - slot, low))

        bad = [(p, hex(esp)) for p, top, esp, f in inside
               if f[1] != config["USER_CODE_SEGMENT"] or f[4] != config["USER_DATA_SEGMENT"]]
        res.add("entry_frame_below_top", not bad, "frame at top - 20 is not a ring-3 entry: %s" % bad[:3])
        bad = [(p, hex(esp), hex(top)) for p, top, esp, f in inside if not top - slot <= esp <= top - 20]
        res.add("kernel_esp_in_own_slot", not bad, "kernel esp outside its slot (process, esp, top): %s" % bad[:3])
        res.add("frames_differ", len(frames) == 3 and not (frames[a] & frames[b] or frames[a] & frames[c] or frames[b] & frames[c]),
                "the three processes enter with %s" % frames)
        res.add("first_frame_kept", len(kept) >= 2 and all(kept),
                "the first process's frame was overwritten by another task's entry (%d of %d)" %
                (kept.count(False), len(kept)))

        words = set()
        if slot >= MIN_SLOT:
            for t in (t0, t1, t2):
                words.add(r.read32(t - slot))
        res.add("guard_words", len(words) == 1 and 0 not in words, "lowest words of the slots %s" %
                sorted(hex(w) for w in words))

        # A task blocked in the disk wait: kernel_esp is where it resumes, on its own slot. task_schedule is
        # entered right after the blocking task has saved it; the waiter is the head of the ATA channel's wait
        # queue.
        blocked = None
        queue, schedule = symbols.get("ata_queue"), symbols.get("task_schedule")   # a kernel whose disk wait doesn't block has no queue
        if queue and schedule:
            r.add_breakpoint(schedule)
            limit = time.monotonic() + 30
            while blocked is None and time.monotonic() < limit:
                if r.cont(30) == schedule:
                    head = r.read32(queue + opt["wait_queue_head"])
                    if head and r.read32(head + opt["task_state"]) == BLOCKED:
                        blocked = head
            r.remove_breakpoint(schedule)
        if blocked is None:
            res.add("blocked_esp_in_own_slot", False, "no task was seen blocked on the disk wait")
        else:
            pid = r.read32(r.read32(blocked + opt["task_process"]) + opt["process_id"]) & 0xFFFF
            esp = r.read32(blocked + opt["task_kernel_esp"])
            top = dict(zip(ids, (t0, t1, t2))).get(pid, 0)
            res.add("blocked_esp_in_own_slot", top and top - slot <= esp < top,
                    "process %d blocked with saved esp %#x, its slot is [%#x, %#x)" % (pid, esp, top - slot, top))

        # Break the guard of the second process while its task sleeps; its next switch must panic.
        if slot < MIN_SLOT:
            raise RspError("no slot to break a guard in")
        victim = tasks[b]
        while time.monotonic() < deadline + 30:
            task, pid, top, esp = next_entry()
            if pid != b and r.read32(victim + opt["task_state"]) == SLEEPING:
                break
        else:
            raise RspError("the task of process %d was never seen asleep" % b)
        r.write32(t1 - slot, 0)
        res.add("guard_broken", r.read32(t1 - slot) == 0)
        # The task must not run on again: PANIC comes before another entry from that process.
        r.add_breakpoint(symbols["PANIC"])
        while True:
            if r.cont(30) == symbols["PANIC"]:
                res.add("panic_before_it_runs", True)
                break
            if current_pid()[1] == b:
                res.add("panic_before_it_runs", False, "process %d entered the kernel again on its broken stack" % b)
                break
    except (RspError, struct.error, KeyError) as e:
        res.add("session", False, str(e))
    try:
        r.detach()
    except Exception:
        pass
    sys.exit(1 if any(line.startswith("FAIL") for line in res.lines) else 0)


main()
