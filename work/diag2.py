#!/usr/bin/env python3
"""Diagnose console behavior: baud, echo on/off, prompt format, timing."""
import os, termios, tty, select, time

PORT = "/dev/cu.usbmodemr1_distro_v21"
fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
tty.setraw(fd)
a = termios.tcgetattr(fd)
a[4] = termios.B115200  # ispeed
a[5] = termios.B115200  # ospeed
termios.tcsetattr(fd, termios.TCSANOW, a)

def rd(secs):
    end = time.time() + secs
    out = b""
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            try:
                d = os.read(fd, 65536)
                if d:
                    out += d
            except (BlockingIOError, OSError):
                pass
    return out

def send(cmd, wait=1.2):
    t = time.time()
    os.write(fd, (cmd + "\n").encode())
    r = rd(wait)
    print(f"  [{time.time()-t:.2f}s] sent {cmd!r:45} -> {len(r)} bytes: {r[:160]!r}")
    return r

time.sleep(0.3)
print("initial drain:", len(rd(0.5)), "bytes")
print("-- with echo ON --")
send("echo PING_ON")
send("printf '%s' 'QUICK' >> /tmp/diag.b64")
print("-- disable echo --")
send("stty -echo")
send("echo PING_OFF")
send("printf '%s' 'QUICK2' >> /tmp/diag.b64")
r = send("cat /tmp/diag.b64; echo; ls -la /tmp/diag.b64")
print("-- restore echo + cleanup --")
send("stty echo")
send("rm -f /tmp/diag.b64")
os.close(fd)