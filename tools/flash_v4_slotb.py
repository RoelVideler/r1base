#!/usr/bin/env python3
"""Flash r1distro v4 into slot b, keeping r1metal on slot a as the fallback.

Sequence:
  1. make sure the device is reachable; if v3 is running (USB console present)
     send `reboot` over the console so it passes through the preloader.
  2. catch the preloader on /dev/cu.usbmodem*, wait for READY, send FASTBOOT —
     this makes LK present fastboot (PID 0x201c).
  3. sanity-read getvar current-slot / slot-count / unlocked (log only).
  4. fastboot -s <serial> flash boot_b <v4-boot.img>   (require OKAY else abort)
  5. fastboot -s <serial> set_active b   (bootloader-native; r1metal's own
     fastboot.rs documents set_active as granting the chosen slot a fresh
     boot-attempt counter while leaving the other slot untouched, so r1metal
     stays the fallback)
  6. fastboot -s <serial> reboot  -> v4 boots, its init runs mark_slot which
     marks slot b successful so the try-counter can never fall back again.

Serial I/O uses raw CDC-ACM fds + termios (same approach as console.py /
send_file.py), so no pyserial is required.

Usage:
  python3 tools/flash_v4_slotb.py            # full flash
  python3 tools/flash_v4_slotb.py --dry-run  # reboot+catch+getvar only, no writes
"""
import glob, time, subprocess, sys, os, shutil, tty, termios, select

SERIAL          = "YOUR_R1_SERIAL"
V4_IMG          = "bootimg/r1distro-v4-boot.img"
V3_CONSOLE      = "/dev/cu.usbmodemr1_distro_v21"
PORT_GLOB       = "/dev/cu.usbmodem*"
READY           = b"READY"
FASTBOOT_CMD    = b"FASTBOOT"
DEADLINE_S      = 120     # max wall-clock to get fastboot after the reboot
READY_TIMEOUT_S = 2.5     # preloader READY window is ~2.5s after power-on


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


# ---- raw CDC-ACM serial (no pyserial; matches console.py / send_file.py) ----

def open_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    a = termios.tcgetattr(fd)
    a[4] = termios.B115200   # ispeed
    a[5] = termios.B115200   # ospeed
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def write_all(fd, data):
    """Write every byte, waiting for writability on EAGAIN (O_NONBLOCK safe)."""
    off = 0
    while off < len(data):
        try:
            off += os.write(fd, data[off:])
        except BlockingIOError:
            select.select([], [fd], [], 1.0)
    return off


def read_some(fd, timeout=0.2, want=None, buf=None):
    """Read up to `timeout`s; stop early once `want` appears in the buffer."""
    out = bytearray() if buf is None else buf
    end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                c = os.read(fd, 4096)
                if c:
                    out.extend(c)
                    if want is not None and want in out:
                        break
            except (BlockingIOError, OSError):
                pass
    return bytes(out)


def send_reboot_to_v3():
    if not os.path.exists(V3_CONSOLE):
        log("v3 console not present - device is off / in fastboot / preloader; just waiting")
        return
    try:
        fd = open_port(V3_CONSOLE)
        read_some(fd, 0.3)                    # drain pending output
        write_all(fd, b"reboot\n")
        time.sleep(0.6)
        os.close(fd)
        log("sent `reboot` to v3 - waiting for it to pass through the preloader")
    except Exception as e:
        log(f"could not drive v3 console ({e}) - still waiting for preloader/fastboot")


def catch_preloader():
    ports = sorted(p for p in glob.glob(PORT_GLOB) if p != V3_CONSOLE)
    if not ports:
        return False
    port = ports[0]
    try:
        fd = open_port(port)
    except Exception as e:
        log(f"  preloader error on {port}: {e}")
        return False
    heard = read_some(fd, READY_TIMEOUT_S, want=READY, buf=bytearray())
    ready = READY in heard
    log(f"  preloader {port}: ready={ready} heard={heard[:48]!r}")
    try:
        write_all(fd, FASTBOOT_CMD)
        ack = read_some(fd, 0.4)
        if ack:
            log(f"  preloader ack={ack!r}")
    except Exception as e:
        log(f"  preloader write error: {e}")
    try:
        os.close(fd)
    except Exception:
        pass
    for _ in range(24):
        time.sleep(0.5)
        if fastboot_present():
            return True
    return False


def acquire():
    t_end = time.time() + DEADLINE_S
    attempts = 0
    while time.time() < t_end:
        # check the time-sensitive preloader port first
        pre = [p for p in glob.glob(PORT_GLOB) if p != V3_CONSOLE]
        if pre:
            attempts += 1
            log(f"preloader detected (attempt {attempts}) - catching it")
            if catch_preloader():
                log("acquired fastboot via preloader catch")
                return True
        if fastboot_present():
            log("fastboot window present")
            return True
        time.sleep(0.05)
    return False


def main():
    dry = "--dry-run" in sys.argv
    if not shutil.which("fastboot"):
        log("FATAL: fastboot not on PATH")
        sys.exit(1)
    if not os.path.exists(V4_IMG):
        log(f"FATAL: image not found: {V4_IMG}")
        sys.exit(1)
    log("ARMED: v4 -> slot b; r1metal on slot a stays as fallback.")
    log(f"  image: {os.path.basename(V4_IMG)}  {os.path.getsize(V4_IMG):,} B")

    if not fastboot_present():
        send_reboot_to_v3()

    if not acquire():
        log("TIMEOUT: never acquired fastboot - device untouched (boots v3, or fell back to r1metal)")
        sys.exit(3)

    for var in ("current-slot", "slot-count", "unlocked"):
        o, _ = fb("getvar", var)
        log(f"  getvar {var}: {o}")

    if dry:
        log("DRY RUN complete: fastboot acquired + sanity reads done; device left in fastboot (nothing written)")
        sys.exit(0)

    o, rc = fb("flash", "boot_b", V4_IMG, timeout=180)
    log(f"  flash boot_b rc={rc}: {o[:300]!r}")
    if rc != 0 or "OKAY" not in o:
        log("ABORT: flash boot_b not confirmed OKAY - not rebooting; device left in fastboot")
        sys.exit(2)

    o, rc = fb("set_active", "b")
    log(f"  set_active b rc={rc}: {o[:200]!r}")
    if rc != 0 or "FAIL" in o.upper():
        log("ABORT: set_active b failed - not rebooting; device left in fastboot")
        sys.exit(2)

    o, rc = fb("reboot")
    log(f"  reboot rc={rc}: {o[:120]!r}")
    log("DONE: v4 on slot b (active, fresh tries); rebooting into v4. Fallback = r1metal slot a.")
    sys.exit(0)


if __name__ == "__main__":
    main()