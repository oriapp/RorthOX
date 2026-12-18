"""kernel-stacks.sh, debugger side: every task enters the kernel on a stack of its own.

kernel_stacks.py <socket> <map> <results> task_process=<offset> process_id=<offset> task_state=<offset>
                 task_kernel_esp=<offset>   (offsets in hex)

Three tasks (process ids 0, 1 and 2: programs/stktest) sleep in a loop. At every syscall entry
(isr80h_handler) the debugger reads the TSS esp0 and the CPU frame the entry left there, and it
checks, once every task has been seen four times:
  - the first process keeps the old stack top, and each next one lies a whole slot lower (same distance
    every time, the slots inside the TSS stack region); the slot size is what the first two differ by;
  - every entry's frame (eip cs eflags esp ss, user code and data selectors) lies right below that
    task's own top, and the kernel stack pointer is inside the task's own slot;
  - an entry of another task never changes the frame at the first process's top (the three tasks'
    frames differ, so a shared stack would show);
  - the lowest word of every slot holds the same non-zero guard word.
Then it waits for a stop at which a task is blocked on the disk wait (the last process reads its file on a
throttled drive: the wait queue of the ATA channel holds it) and checks that the stack pointer saved for it
lies inside its own slot, where it resumes.
Then, while the task of process 1 sleeps, it writes 0 over the lowest word of its slot and lets the guest
run: the next switch to that task must reach PANIC before the task enters the kernel again (the shell
script looks at the panic report on the debug log).
"""

import struct
import sys
import time

from rsp import Results, Rsp, RspError, kernel_stack_top, read_config, read_map

STOPS = 4           # entries seen of each task before judging
MIN_SLOT = 0x4000   # a slot must hold the deepest kernel path (about 7 KiB) several times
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
        seen = {0: 0, 1: 0, 2: 0}
        shell = None   # the first process's top and its last frame
        deadline = time.monotonic() + 60
        while min(seen.values()) < STOPS and time.monotonic() < deadline:
            task, pid, top, esp = next_entry()
            if pid not in seen:
                raise RspError("an entry from process %d" % pid)
            seen[pid] += 1
            tasks[pid] = task
            tops.setdefault(pid, set()).add(top)
            frame = r.read(top - 20, 20)
            frames.setdefault(pid, set()).add(frame[:8] + frame[12:])   # eip cs, esp ss (eflags varies)
            inside.append((pid, top, esp, struct.unpack("<5I", frame)))
            if pid == 0:
                shell = (top, frame)
            elif shell is not None:
                kept.append(r.read(shell[0] - 20, 20) == shell[1])
        res.add("all_tasks_seen", min(seen.values()) >= STOPS, "entries per process %s" % seen)

        one = [sorted(tops.get(p, [0])) for p in (0, 1, 2)]
        res.add("one_top_each", all(len(t) == 1 for t in one), "esp0 values %s" % one)
        t0, t1, t2 = (t[0] for t in one)
        slot = t0 - t1
        print("  esp0 of process 0, 1, 2: %#x %#x %#x (slot %#x)" % (t0, t1, t2, slot), flush=True)
        res.add("first_top_unchanged", t0 == config["RORTHOX_KERNEL_TSS_STACK_TOP"], "esp0 of process 0 %#x" % t0)
        res.add("slots_apart", slot >= MIN_SLOT and slot % 16 == 0 and t1 - t2 == slot,
                "esp0 %#x %#x %#x, slot %#x" % (t0, t1, t2, slot))
        low = config["RORTHOX_KERNEL_TSS_STACK_TOP"] - config["RORTHOX_KERNEL_TSS_STACK_SIZE"]
        res.add("slots_in_region", t2 - slot >= low, "lowest slot starts at %#x, region at %#x" % (t2 - slot, low))

        bad = [(p, hex(esp)) for p, top, esp, f in inside
               if f[1] != config["USER_CODE_SEGMENT"] or f[4] != config["USER_DATA_SEGMENT"]]
        res.add("entry_frame_below_top", not bad, "frame at top - 20 is not a ring-3 entry: %s" % bad[:3])
        bad = [(p, hex(esp), hex(top)) for p, top, esp, f in inside if not top - slot <= esp <= top - 20]
        res.add("kernel_esp_in_own_slot", not bad, "kernel esp outside its slot (process, esp, top): %s" % bad[:3])
        res.add("frames_differ", len(frames) == 3 and not (frames[0] & frames[1] or frames[0] & frames[2] or frames[1] & frames[2]),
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
            top = (t0, t1, t2)[pid] if pid < 3 else 0
            res.add("blocked_esp_in_own_slot", top and top - slot <= esp < top,
                    "process %d blocked with saved esp %#x, its slot is [%#x, %#x)" % (pid, esp, top - slot, top))

        # Break the guard of process 1 while its task sleeps; its next switch must panic.
        if slot < MIN_SLOT:
            raise RspError("no slot to break a guard in")
        victim = tasks[1]
        while time.monotonic() < deadline + 30:
            task, pid, top, esp = next_entry()
            if pid != 1 and r.read32(victim + opt["task_state"]) == SLEEPING:
                break
        else:
            raise RspError("the task of process 1 was never seen asleep")
        r.write32(t1 - slot, 0)
        res.add("guard_broken", r.read32(t1 - slot) == 0)
        # The task must not run on again: PANIC comes before another entry from process 1.
        r.add_breakpoint(symbols["PANIC"])
        while True:
            if r.cont(30) == symbols["PANIC"]:
                res.add("panic_before_it_runs", True)
                break
            if current_pid()[1] == 1:
                res.add("panic_before_it_runs", False, "process 1 entered the kernel again on its broken stack")
                break
    except (RspError, struct.error, KeyError) as e:
        res.add("session", False, str(e))
    try:
        r.detach()
    except Exception:
        pass
    sys.exit(1 if any(line.startswith("FAIL") for line in res.lines) else 0)


main()
