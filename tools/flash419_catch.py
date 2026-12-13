#!/usr/bin/env python3
"""R1 4.19 P0 flash catcher.

Waits for a fastboot window, then flashes boot_a + dtbo_a and reboots.
Flashes ONLY when the device is actually in fastboot. Exits on:
  0 = flash complete + reboot issued
  2 = flash incomplete (boot and/or dtbo not confirmed) -> does NOT reboot
  3 = timeout, no fastboot window seen
  1 = fatal (fastboot or image missing)
"""
import subprocess, time, sys, os, shutil

SERIAL = "YOUR_R1_SERIAL"
BOOT_IMG = "bootimg/p0-419.img"
DTBO_IMG = "r1metal-dtbo.img"
WAIT_S = 1800          # generous: covers charging a dead battery
POLL_S = 1.0

def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)

def sh(args, timeout=60):
    try:
        r = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
        return (r.stdout + r.stderr).strip(), r.returncode
    except subprocess.TimeoutExpired:
        return "TIMEOUT", -1
    except Exception as e:
        return f"ERR:{e}", -1

def main():
    if not shutil.which("fastboot"):
        log("FATAL: fastboot not on PATH"); sys.exit(1)
    for p in (BOOT_IMG, DTBO_IMG):
        if not os.path.exists(p):
            log(f"FATAL: missing image: {p}"); sys.exit(1)

    log(f"ARMED - waiting up to {WAIT_S}s for a fastboot window (serial {SERIAL})")
    log(f"  boot <- {os.path.basename(BOOT_IMG)} ({os.path.getsize(BOOT_IMG)} B)")
    log(f"  dtbo <- {os.path.basename(DTBO_IMG)} ({os.path.getsize(DTBO_IMG)} B)")

    waited = 0.0
    while waited < WAIT_S:
        out, _ = sh(["fastboot", "devices"], timeout=10)
        if SERIAL in out:
            log(f"FASTBOOT WINDOW at +{waited:.0f}s - flashing now")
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
                if ok:
                    break
            if results.get("boot") and results.get("dtbo"):
                o, rc = sh(["fastboot", "-s", SERIAL, "reboot"], timeout=30)
                log(f"  reboot rc={rc}: {o[:120]}")
                log("FLASH COMPLETE - boot_a + dtbo_a written; rebooting into 4.19 P0")
                sys.exit(0)
            else:
                log(f"FLASH INCOMPLETE {results} - NOT rebooting; device left untouched")
                sys.exit(2)
        time.sleep(POLL_S)
        waited += POLL_S

    log(f"TIMEOUT - no fastboot window within {WAIT_S}s (device off/dead/unresponsive?)")
    sys.exit(3)

if __name__ == "__main__":
    main()