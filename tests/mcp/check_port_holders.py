#!/usr/bin/env python3
"""Checks which processes hold the MCP server's listening socket (Linux, /proc).

The listening socket must belong to the application only. If it is inherited by the processes the app starts
(WebKit helpers, the cloud-camera helper, shell commands), the port stays busy after the server stops or the
app closes, and connections to it hang.

usage: check_port_holders.py --port N --pid APP_PID       -> PASS if only APP_PID holds it
       check_port_holders.py --port N --free               -> PASS if nothing listens and the port can be bound
"""
import argparse
import os
import socket
import sys


def listening_inodes(port):
    out = set()
    for table in ("/proc/net/tcp", "/proc/net/tcp6"):
        try:
            lines = open(table).read().splitlines()[1:]
        except OSError:
            continue
        for line in lines:
            f = line.split()
            local, state, inode = f[1], f[3], f[9]
            if state == "0A" and int(local.split(":")[1], 16) == port:
                out.add(inode)
    return out


def holders(inodes):
    found = {}
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            for fd in os.listdir(f"/proc/{pid}/fd"):
                try:
                    target = os.readlink(f"/proc/{pid}/fd/{fd}")
                except OSError:
                    continue
                if target.startswith("socket:[") and target[8:-1] in inodes:
                    found[int(pid)] = open(f"/proc/{pid}/comm").read().strip()
        except OSError:
            continue
    return found


def descendants(pid):
    children = {}
    for p in filter(str.isdigit, os.listdir("/proc")):
        try:
            ppid = int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1])
            children.setdefault(ppid, []).append(int(p))
        except (OSError, IndexError, ValueError):
            pass
    out, todo = [], [pid]
    while todo:
        for c in children.get(todo.pop(), []):
            out.append(c)
            todo.append(c)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--pid", type=int)
    ap.add_argument("--free", action="store_true")
    a = ap.parse_args()
    inodes = listening_inodes(a.port)
    if a.free:
        h = holders(inodes)
        # Listen like the server does (SO_REUSEADDR: connections of the closed app may linger in TIME_WAIT, which
        # does not prevent a new listener; another listening socket does).
        try:
            s = socket.socket()
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("127.0.0.1", a.port))
            s.listen(1)
            s.close()
            bindable = True
        except OSError as e:
            bindable = str(e)
        ok = not inodes and bindable is True
        print(("PASS" if ok else "FAIL") + f" port {a.port} free after the app closed (nothing listens, a new server can listen)"
              + ("" if ok else f"  -- listening sockets={sorted(inodes)} held by {h}, listen: {bindable}"))
        return 0 if ok else 1
    h = holders(inodes)
    kids = descendants(a.pid)
    names = {}
    for k in kids:
        try:
            names[k] = open(f"/proc/{k}/comm").read().strip()
        except OSError:
            pass
    ok = bool(inodes) and set(h) == {a.pid}
    print(("PASS" if ok else "FAIL") + f" listening socket of port {a.port} held only by the app (not by its {len(names)} child processes)"
          + f"  -- holders={h} children={sorted(set(names.values()))}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
