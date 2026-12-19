#!/usr/bin/env python3
"""Marker-based console command runner for the R1 wired dev bench.

Usage: r1cons.py [timeout_secs] 'shell command'
Sends: echo __B<tag>__; <cmd> 2>&1; echo __E<tag>_rc$?
Reads until the end marker; prints output then [rc=N]. Prints TIMEOUT + raw
tail if the marker never appears (itself a useful diagnostic).
"""
import os, sys, time, tty, select, random, string, re

PORT = "/dev/cu.usbmodemr1_distro_v21"

def run(cmd, timeout=15.0):
    fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    tag = "".join(random.choices(string.ascii_uppercase, k=6))
    b, e = "__B%s__" % tag, "__E%s_rc" % tag
    full = "echo %s; %s 2>&1; echo %s$?\n" % (b, cmd, e)
    # The tty echoes the command line back, so plain substring matching hits
    # the echo. Real output: start marker alone on a line, end marker followed
    # by DIGITS (the echo shows the literal "$?").
    re_start = re.compile(re.escape(b) + r"[ \t]*\r?\n")
    re_end = re.compile(re.escape(e) + r"[ \t]*(\d+)")
    buf = b""
    end = time.time() + 0.3
    while time.time() < end:                      # drain stale output
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try: buf += os.read(fd, 65536)
            except OSError: pass
    os.write(fd, full.encode())
    deadline = time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try: buf += os.read(fd, 65536)
            except (BlockingIOError, OSError): pass
        s = buf.decode("utf-8", "replace")
        me = re_end.search(s)
        if me:
            ms = re_start.search(s)
            out = s[ms.end():me.start()] if ms else ""
            os.close(fd)
            return out.strip("\r\n"), me.group(1)
    os.close(fd)
    return buf.decode("utf-8", "replace")[-4000:], "TIMEOUT"

if __name__ == "__main__":
    args = sys.argv[1:]
    to = 15.0
    if args and args[0].replace(".", "").isdigit():
        to = float(args[0]); args = args[1:]
    if not args:
        print("usage: r1cons.py [timeout] 'cmd'"); sys.exit(2)
    out, rc = run(args[0], to)
    print(out)
    print("[rc=%s]" % rc)