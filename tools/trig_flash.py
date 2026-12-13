#!/usr/bin/env python3
"""Get the R1 into LK fastboot from a running v3, then flash r1distro v4 to slot b.

Unlike the cold-boot preloader-catch method, this uses the software path r1metal
itself uses: run /tmp/reboot_bootloader on the device, which calls
    reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader")
The 4.19 kernel hands the "bootloader" mode to LK, which comes up in fastboot
(USB 0e8d:201c) by itself — boot.md: "r1 leaves the preloader alone on the way."
So we only need to wait for the fastboot USB device, not catch a serial window.

Sequence:
  1. send /tmp/reboot_bootloader over the v3 console (fire-and-forget)
  2. poll `fastboot devices` until the R1 appears (or timeout -> warm rebooted)
  3. getvar current-slot / slot-count / unlocked (sanity, logged)
  4. fastboot flash boot_b <v4>   (require OKAY else abort, do NOT reboot)
  5. fastboot set_active b        (fresh tries on b; slot a/r1metal untouched)
  6. fastboot reboot              -> v4 boots, its init mark_slot marks b good

Safety: verifies the v4 image sha256 before writing; aborts without rebooting if
any write is not confirmed. r1metal on slot a remains the fallback throughout.

Usage:
  python3 tools/trig_flash.py             # trigger + flash
  python3 tools/trig_flash.py --no-flash  # trigger + getvar only (leave in fastboot)
"""
import hashlib, time, subprocess, sys, os, tty, termios, select

SERIAL      = "YOUR_R1_SERIAL"
V3_CONSOLE  = "/dev/cu.usbmodemr1_distro_v21"
V4_IMG      = "bootimg/r1distro-v4.2-boot.img"
V4_SHA256   = "5f03f19148fd7221bd15ce5e81feea29e90bbfa7a41509e6c42d3ec745aa9f5f"
TRIGGER_BIN = "/tmp/reboot_bootloader"
FB_WAIT_S   = 90


def log(m):
    sys.stdout.write(f"[{time.strftime('%H:%M:%S')}] {m}\n")
    sys.stdout.flush()


def sh(args, timeout=60):
    try:
        r = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
        return (r.stdout + r.stderr).strip(), r.returncode
    except subprocess.TimeoutExpired:
        return "TIMEOUT", -1
    except Exception as e:
        return f"ERR:{e}", -1


def fastboot_present():
    out, _ = sh(["fastboot", "devices"], timeout=10)
    return SERIAL in out


def fb(*args, timeout=120):
    return sh(["fastboot", "-s", SERIAL] + list(args), timeout=timeout)


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


# ---- raw CDC-ACM (no pyserial; matches console.py / send_file.py) ----

def open_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    a = termios.tcgetattr(fd)
    a[4] = termios.B115200
    a[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def write_all(fd, data):
    off = 0
    while off < len(data):
        try:
            off += os.write(fd, data[off:])
        except BlockingIOError:
            select.select([], [fd], [], 1.0)
    return off


def trigger():
    """Send the reboot-into-bootloader command over the v3 console."""
    if not os.path.exists(V3_CONSOLE):
        log("v3 console not present - device may already be off / in fastboot")
        return False
    try:
        fd = open_port(V3_CONSOLE)
        end = time.time() + 0.3
        while time.time() < end:                       # drain
            r, _, _ = select.select([fd], [], [], 0.1)
            if r:
                try:
                    os.read(fd, 4096)
                except (BlockingIOError, OSError):
                    pass
        write_all(fd, (TRIGGER_BIN + "\n").encode())
        time.sleep(0.5)
        os.close(fd)
        log(f"sent `{TRIGGER_BIN}` to v3 - device should reboot into LK fastboot")
        return True
    except Exception as e:
        log(f"could not drive v3 console ({e})")
        return False


def wait_fastboot(secs):
    t_end = time.time() + secs
    while time.time() < t_end:
        if fastboot_present():
            log("LK fastboot appeared (0e8d:201c)")
            return True
        time.sleep(0.5)
    return False


def main():
    no_flash = "--no-flash" in sys.argv

    if not os.path.exists(V4_IMG):
        log(f"FATAL: image not found: {V4_IMG}")
        sys.exit(1)
    actual = sha256_of(V4_IMG)
    if actual != V4_SHA256:
        log(f"FATAL: v4 image sha256 mismatch!\n  expected {V4_SHA256}\n  actual   {actual}")
        sys.exit(1)
    log(f"v4 image verified: sha256 {actual[:16]}…  {os.path.getsize(V4_IMG):,} B")

    if fastboot_present():
        log("already in fastboot - skipping trigger")
    else:
        trigger()
        if not wait_fastboot(FB_WAIT_S):
            log(f"TIMEOUT: no fastboot within {FB_WAIT_S}s - the kernel likely ignored "
                f"RESTART2 and the device warm-rebooted (back to v3, or fell back to r1metal). "
                f"Nothing was written.")
            sys.exit(3)

    for var in ("current-slot", "slot-count", "unlocked"):
        o, _ = fb("getvar", var)
        log(f"  getvar {var}: {o}")

    if no_flash:
        log("NO-FLASH: device left in fastboot (nothing written)")
        sys.exit(0)

    o, rc = fb("flash", "boot_b", V4_IMG, timeout=180)
    log(f"  flash boot_b rc={rc}: {o[:300]!r}")
    if rc != 0 or "OKAY" not in o:
        log("ABORT: flash boot_b not confirmed OKAY - NOT rebooting; device left in fastboot")
        sys.exit(2)

    o, rc = fb("set_active", "b")
    log(f"  set_active b rc={rc}: {o[:200]!r}")
    if rc != 0 or "FAIL" in o.upper():
        log("ABORT: set_active b failed - NOT rebooting; device left in fastboot")
        sys.exit(2)

    o, rc = fb("reboot")
    log(f"  reboot rc={rc}: {o[:120]!r}")
    log("DONE: v4 written to slot b + activated; rebooting into v4. Fallback = r1metal slot a.")
    sys.exit(0)


if __name__ == "__main__":
    main()