"""Debugger and monitor side of debug-launch.sh.

debug_launch.py boot <gdb socket> <kernel_main> <results>
    QEMU from scripts/debug-qemu.sh waits at reset. Check that, then set a software breakpoint
    (Z0, what gdb's "break" sends) at kernel_main before the kernel is loaded and run to it,
    and check that QEMU runs under TCG. Detach: the guest boots on.
debug_launch.py keys <monitor socket> <text>
    Type <text> and Enter on the PS/2 keyboard through the QEMU monitor.
debug_launch.py replay <gdb socket> <results>
    QEMU replays a recording and waits at its start. The gdbstub must offer reverse execution:
    three steps forward, one back lands where the second step did. Detach: the replay runs to
    its end.
"""

import socket
import sys
import time

from rsp import Results, Rsp, RspError

RESET_EIP = 0xFFF0

KEYS = {" ": "spc", ".": "dot", "-": "minus", "/": "slash", "_": "shift-minus"}


def boot(sock, kernel_main, result_path):
    res = Results(result_path)
    kernel_main = int(kernel_main, 16)
    try:
        r = Rsp(sock)
        res.add("stopped_at_reset", r.stop_reply[:3] in ("S05", "T05") and r.reg("eip") == RESET_EIP,
                "stop reply %r eip %#x" % (r.stop_reply, r.reg("eip")))
        res.add("tcg", "disabled" in r.monitor("info kvm"), "info kvm")
        # A software breakpoint set before the boot sector loads the kernel: under KVM it would be
        # a byte in guest memory that the load overwrites.
        r.expect_ok("Z0,%x,1" % kernel_main)
        eip = r.cont(60)
        res.add("breakpoint_hit", eip == kernel_main, "eip %#x, want %#x" % (eip, kernel_main))
        r.expect_ok("z0,%x,1" % kernel_main)
        r.detach()
    except (RspError, OSError) as e:
        res.add("session", False, str(e))
        return 1
    return 0


def keys(sock_path, text):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    deadline = time.monotonic() + 10
    while True:
        try:
            sock.connect(sock_path)
            break
        except OSError:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.1)
    for c in text:
        sock.sendall(("sendkey %s\n" % KEYS.get(c, c)).encode())
        time.sleep(0.05)
    sock.sendall(b"sendkey ret\n")
    time.sleep(0.2)
    sock.close()
    return 0


def replay(sock, result_path):
    res = Results(result_path)
    try:
        r = Rsp(sock)
        features = r.request("qSupported")
        res.add("reverse_offered", "ReverseStep+" in features.split(";"), features)
        eips = []
        for _ in range(3):
            r.step()
            eips.append(r.reg("eip"))
        if "ReverseStep+" not in features.split(";"):
            raise RspError("no reverse execution: not sending bs")
        r.reverse_step()
        back = r.reg("eip")
        res.add("reverse_step", back == eips[1], "eips %s, after one step back %#x" %
                (" ".join("%#x" % e for e in eips), back))
        r.detach()
    except (RspError, OSError) as e:
        res.add("session", False, str(e))
        return 1
    return 0


if __name__ == "__main__":
    command, args = sys.argv[1], sys.argv[2:]
    sys.exit({"boot": boot, "keys": keys, "replay": replay}[command](*args))
