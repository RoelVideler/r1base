#!/usr/bin/env python3
"""Push a local file to the R1 distro over the CDC-ACM console, reliably.

Sends the file as base64 in prompt-paced chunks, then decodes + chmods +
md5sums it on-device and compares against the local md5.

Lessons encoded here (see work/diag2.py):
  * the shell tacks a DSR cursor query (ESC[6n) + color escapes onto its prompt,
    so prompt-matching must strip CSI sequences first;
  * the tty echoes every input byte — `stty -echo` for the duration;
  * an interrupted long line can leave an unclosed quote -> the shell sits in
    continuation mode and swallows everything after. Send Ctrl-C to abort it;
  * O_NONBLOCK os.write can short-write, truncating a long command mid-quote —
    always write_all.

Chunk bytes go straight to the serial fd here, never through shell history or a
command-line scrubber.

Usage: send_file.py <local-path> [remote-path]
"""
import os, termios, tty, select, time, sys, base64, hashlib, re

PORT = "/dev/cu.usbmodemr1_distro_v21"
CHUNK = 2000            # base64 chars/command — safely under the tty line limit
QUIET = 0.10            # seconds of silence meaning "prompt printed, done"
PROMPT_TIMEOUT = 8.0
CSI = re.compile(rb'\x1b\[[0-9;?]*[ -/]*[@-~]')   # ESC[ ... final-byte


def open_port():
    fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    a = termios.tcgetattr(fd)
    a[4] = termios.B115200   # ispeed
    a[5] = termios.B115200   # ospeed
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def write_all(fd, data):
    """Write every byte, waiting for writability on EAGAIN (O_NONBLOCK safe)."""
    off = 0
    n = len(data)
    while off < n:
        try:
            off += os.write(fd, data[off:])
        except BlockingIOError:
            select.select([], [fd], [], 1.0)
        except OSError:
            raise
    return off


def read_until_prompt(fd, timeout):
    end = time.time() + timeout
    buf = b""
    last = time.time()
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            try:
                d = os.read(fd, 65536)
                if d:
                    buf += d
                    last = time.time()
            except (BlockingIOError, OSError):
                pass
        cleaned = CSI.sub(b'', buf)
        if cleaned.rstrip().endswith(b'#') and (time.time() - last) > QUIET:
            return buf, True
    return buf, False


def send_cmd(fd, cmd, timeout=PROMPT_TIMEOUT):
    write_all(fd, (cmd + "\n").encode())
    return read_until_prompt(fd, timeout)


def recover(fd):
    """Abort any dangling continuation line (unclosed quote) from a prior run."""
    for _ in range(3):
        try:
            os.write(fd, b"\x03")          # Ctrl-C: SIGINT aborts the current line
        except OSError:
            pass
        time.sleep(0.15)
        _, ok = read_until_prompt(fd, 1.0)
        if ok:
            return True
    return False


def main():
    if len(sys.argv) < 2:
        print("usage: send_file.py <local-path> [remote-path]")
        sys.exit(2)
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else "/tmp/pushed"
    data = open(src, "rb").read()
    md5 = hashlib.md5(data).hexdigest()
    print(f"local : {src}")
    print(f"remote: {dst}")
    print(f"size  : {len(data)} bytes  md5={md5}")

    b64 = base64.b64encode(data)
    fd = open_port()

    # drain any echo backlog left by an earlier interrupted run
    t0 = time.time(); drained = 0; lastdata = time.time()
    while time.time() - lastdata < 0.8 and time.time() - t0 < 12:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                d = os.read(fd, 65536)
                if d:
                    drained += len(d); lastdata = time.time()
            except (BlockingIOError, OSError):
                pass
    print(f"drained {drained} bytes of backlog in {time.time()-t0:.1f}s")

    if not recover(fd):
        print("WARNING: could not confirm a clean prompt after Ctrl-C recovery")
    send_cmd(fd, "stty -echo")                       # stop the echo backlog
    send_cmd(fd, f"rm -f {dst}.b64 {dst}")           # clean slate
    resp, _ = send_cmd(fd, "echo READY_X9")
    if b"READY_X9" not in resp:
        print("ERROR: device did not confirm READY_X9 — shell not usable, aborting")
        try:
            send_cmd(fd, "stty echo", 3.0)
        except Exception:
            pass
        os.close(fd)
        sys.exit(1)
    print("device confirmed (READY_X9), echo off")

    total = len(b64)
    nchunks = (total + CHUNK - 1) // CHUNK
    t0 = time.time()
    for idx, i in enumerate(range(0, total, CHUNK), 1):
        chunk = b64[i:i + CHUNK].decode()
        _, ok = send_cmd(fd, f"printf '%s' '{chunk}' >> {dst}.b64")
        if not ok:
            print(f"  !! chunk {idx}/{nchunks}: prompt timeout — aborting")
            try:
                os.write(fd, b"\x03")
                send_cmd(fd, f"rm -f {dst}.b64; stty echo", 3.0)
            except Exception:
                pass
            os.close(fd)
            sys.exit(1)
        if idx % 20 == 0 or idx == nchunks:
            print(f"  chunk {idx}/{nchunks}  {time.time()-t0:.1f}s")

    resp, _ = send_cmd(
        fd,
        f"base64 -d {dst}.b64 > {dst} && rm -f {dst}.b64 && chmod +x {dst} "
        f"&& md5sum {dst} && wc -c < {dst}",
        timeout=25.0,
    )
    send_cmd(fd, "stty echo", 3.0)                   # restore echo
    os.close(fd)

    text = resp.decode(errors="replace")
    print("--- device reply ---")
    print(CSI.sub(b'', resp).decode(errors="replace").strip()[-300:])
    if md5 in text:
        print(f"\nVERIFY OK: md5 matches ({len(data)} bytes on device)")
        sys.exit(0)
    print("\nVERIFY FAILED: md5 not found in device reply — transfer corrupted")
    sys.exit(1)


if __name__ == "__main__":
    main()