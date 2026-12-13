#!/usr/bin/env python3
"""R1 4.19 P0: catch the preloader, trigger fastboot over serial, flash boot+dtbo, reboot.

The R1 does NOT enter fastboot from a button combo. The host must:
  1. wait for the device at the preloader stage (/dev/cu.usbmodem*, 0e8d:2000)
  2. open that cu.* port (asserts DTR/RTS) -> the preloader emits READY
  3. send the literal bytes FASTBOOT -> it acks TOOBTSAF and reboots into LK
     fastboot (0e8d:201c)
  4. flash boot_a + dtbo_a, confirm each with "Writing ... OKAY", then reboot.

Runs until success or deadline. Writes NOTHING until a fastboot window is
confirmed. If the device is already in fastboot it flashes immediately.
"""
import serial, glob, time, subprocess, sys, os, shutil

SERIAL = "YOUR_R1_SERIAL"
BOOT_IMG = "bootimg/p0-419.img"
DTBO_IMG = "r1metal-dtbo.img"
PORT_GLOB = "/dev/cu.usbmodem*"
BAUD = 115200
READY = b"READY"
FASTBOOT_CMD = b"FASTBOOT"
DEADLINE_S = 1800
READY_TIMEOUT_S = 2.5
POLL_S = 0.1

def log(msg):
    sys.stdout.write(f"[{time.strftime('%H:%M:%S')}] {msg}\n")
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

def trigger_fastboot():
    """One attempt: open the preloader port, send FASTBOOT. True if fastboot appeared."""
    ports = glob.glob(PORT_GLOB)
    if not ports:
        return False
    port = sorted(ports)[0]
    try:
        ser = serial.Serial(port, BAUD, timeout=0.25, writeTimeout=2)
        try:
            ser.dtr = True
            ser.rts = True
        except Exception:
            pass  # macOS may reject explicit DTR; the cu.* open asserts it anyway
        ser.reset_input_buffer()
        heard = bytearray()
        ready = False
        t0 = time.time()
        while time.time() - t0 < READY_TIMEOUT_S:
            chunk = ser.read(64)
            if chunk:
                heard.extend(chunk)
                if READY in heard:
                    ready = True
                    break
        log(f"  open {port} ready={ready} heard={bytes(heard[:80])!r}")
        ser.write(FASTBOOT_CMD)
        ser.flush()
        time.sleep(0.4)
        try:
            ack = ser.read(128)
            if ack:
                log(f"  ack={ack!r}")
        except Exception:
            pass
        ser.close()
    except Exception as e:
        log(f"  error on {port}: {e}")
        return False
    for _ in range(12):  # let the preloader reboot into LK fastboot
        time.sleep(0.5)
        if fastboot_present():
            return True
    return False

def flash_all():
    results = {}
    for part, img in (("boot", BOOT_IMG), ("dtbo", DTBO_IMG)):
        ok = False
        for target in (part, f"{part}_a"):
            o, rc = sh(["fastboot", "-s", SERIAL, "flash", target, img], timeout=120)
            log(f"  flash {target} rc={rc}: {o[:280]}")
            if f"Writing '{part}" in o and "OKAY" in o:
                ok = True
                break
        results[part] = ok
        if not ok:
            break
    return results.get("boot") and results.get("dtbo")

def finish():
    o, rc = sh(["fastboot", "-s", SERIAL, "reboot"], timeout=30)
    log(f"  reboot rc={rc}: {o[:120]}")
    log("FLASH COMPLETE - boot_a + dtbo_a written; rebooting into 4.19 P0")
    sys.exit(0)

def main():
    if not shutil.which("fastboot"):
        log("FATAL: fastboot not on PATH"); sys.exit(1)
    for p in (BOOT_IMG, DTBO_IMG):
        if not os.path.exists(p):
            log(f"FATAL: missing image: {p}"); sys.exit(1)
    log(f"ARMED - waiting up to {DEADLINE_S}s for the device (preloader or fastboot)")
    log(f"  boot <- {os.path.basename(BOOT_IMG)} ({os.path.getsize(BOOT_IMG)} B)")
    log(f"  dtbo <- {os.path.basename(DTBO_IMG)} ({os.path.getsize(DTBO_IMG)} B)")

    t_end = time.time() + DEADLINE_S
    attempts = 0
    while time.time() < t_end:
        if fastboot_present():
            log("fastboot window present - flashing")
            if flash_all():
                finish()
            log("FLASH INCOMPLETE - NOT rebooting; device untouched")
            sys.exit(2)
        if glob.glob(PORT_GLOB):
            attempts += 1
            log(f"preloader serial detected (attempt {attempts}) - sending FASTBOOT trigger")
            if trigger_fastboot():
                log("fastboot acquired via serial trigger")
                if flash_all():
                    finish()
                log("FLASH INCOMPLETE - NOT rebooting; device untouched")
                sys.exit(2)
        time.sleep(POLL_S)

    log(f"TIMEOUT - device never appeared within {DEADLINE_S}s")
    sys.exit(3)

if __name__ == "__main__":
    main()