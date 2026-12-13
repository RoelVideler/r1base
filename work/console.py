#!/usr/bin/env python3
"""Talk to the R1 distro's CDC-ACM console: read boot output, run a command."""
import os, termios, tty, select, time, sys

PORT = "/dev/cu.usbmodemr1_distro_v21"

fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
tty.setraw(fd)

def read_window(secs):
    end = time.time() + secs
    out = b""
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                out += os.read(fd, 65536)
            except (BlockingIOError, OSError):
                pass
    return out

def decode(b):
    return b.decode("utf-8", errors="replace")

# 1. drain whatever the console is emitting (kmsg tail / prompts)
time.sleep(0.3)
initial = read_window(0.3)
print("=== initial console output (%d bytes) ===" % len(initial))
print(decode(initial)[-2000:])

# 2. run a command through the shell
cmd = sys.argv[1] if len(sys.argv) > 1 else "echo R1_SHELL_OK uid=$(id -u); uname -a; cat /proc/version"
os.write(fd, (cmd + "\n").encode())
time.sleep(0.4)
resp = read_window(3.0)
print("\n=== sent: %r ===" % cmd)
print("=== response (%d bytes) ===" % len(resp))
print(decode(resp)[-3000:])

os.close(fd)