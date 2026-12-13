"""Joins stdin and stdout to a Unix socket, for gdb's "target remote | python3 unix_pipe.py <socket>".

gdb connects to TCP ports and serial devices only; the tests give each QEMU gdbstub a Unix socket of
its own, so that tests running at the same time don't share a port.
"""

import os
import select
import socket
import sys


def main(path):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.connect(path)
    while True:
        ready, _, _ = select.select([0, sock], [], [])
        if 0 in ready:
            data = os.read(0, 65536)
            if not data:
                return 0
            sock.sendall(data)
        if sock in ready:
            data = sock.recv(65536)
            if not data:
                return 0
            os.write(1, data)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
