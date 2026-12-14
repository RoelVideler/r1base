#!/usr/bin/env python3
"""
ab_flash.py — wireless A/B boot-slot flasher for the Rabbit R1 (over tailnet/SSH).

Flashes a boot image to the R1's INACTIVE boot slot, flips the A/B slot priority
in the `para` control block, and reboots into it — fully wireless, no USB. This
is the procedure proven on 2026-12-13 (v4.2@slot-b -> v4.3@slot-a), automated.

WHY A/B (and not an in-place overwrite):
  The eMMC hardware-write-protects the ACTIVE boot slot. `dd` to it is silently
  rejected (dmesg: "write protection violation"); `blockdev --setrw` only clears
  the SOFT flag and does NOT lift the hardware protection. The INACTIVE slot IS
  writable, and `para` (slot metadata) is always writable. So the safe wireless
  flow is: write the inactive slot -> flip boot priority to it -> reboot. The
  previous (active) slot stays intact as an automatic fallback, and USB fastboot
  remains the ultimate recovery floor.

Device facts (Rabbit R1, serial YOUR_R1_SERIAL):
  boot_a = /dev/mmcblk0p22      boot_b = /dev/mmcblk0p36
  para   = /dev/mmcblk0p2       slot control block lives at para + 0x800

Control-block layout (32 bytes @ para+0x800), per r1metal
crates/funcore/src/hw/slots.rs + crates/impshell/src/storage/slots.rs:
  [4:8]    magic "BCAB"   (le32 == 0x42414342)
  [9] & 7  slot_count
  [12]     slot a info byte:  prio = bits[0:4], tries = bits[4:7], successful = bit7
  [14]     slot b info byte   (same layout)
  [28:32]  crc32 of [0:28], little-endian   (standard zlib CRC-32, verified against
           both the live block and r1metal's own STOCK test vector)
Boot rule (refined empirically 2026-12-14): a MARKED (successful=1) target always
activates — proven in both wireless A/B directions. A manually-written UNMARKED
prio-15 target (0x0F) was SKIPPED in favour of the marked lower-priority slot, and
LK zeroed its info byte at boot (0x0F -> 0x00) while promoting the booted slot
(0x9E -> 0x9F). The "unmarked slots boot too" behaviour belongs to LK's own
set_active flow (USB), which leaves para state we don't replicate. Note:
bootreason=kernel_panic on the kernel cmdline is MTK's label for ANY forced/unclean
restart — verified NOT to imply an actual panic (a clean reboot -f on a healthy
device shows it too). Reboot MUST be `reboot -f` — a plain `reboot` is swallowed on
this device (the orderly-shutdown path hangs; uptime never resets).

Usage:
  python3 ab_flash.py IMAGE [--host IP] [--sha SHA256] [--slot a|b]
                       [--no-reboot] [--dry-run] [--backup] [--yes]

  IMAGE            local path to a packed boot.img (e.g. r1distro-v4.4-boot.img)
  --host IP        device tailnet address (default R1_TAILNET_IP)
  --sha SHA        expected sha256 of IMAGE (gate; computed locally if omitted)
  --slot X         force the target slot (default: the INACTIVE slot). Refuses to
                   run if X == the currently-running slot (that partition is WP-locked).
  --no-reboot      stage + switch, but do not reboot (activate manually later)
  --dry-run        run every read/check + print the plan; write NOTHING
  --backup         back up the target slot's current contents first (opt-in)
  --yes            skip the interactive confirmation prompt

Exit 0 = success (or dry-run OK). Non-zero = abort with the device left bootable.
"""

import argparse
import hashlib
import os
import subprocess
import sys
import time
import zlib

# ---- device geometry (Rabbit R1) -------------------------------------------
SLOT_PART = {"a": "/dev/mmcblk0p22", "b": "/dev/mmcblk0p36"}
PARA_PART = "/dev/mmcblk0p2"
CONTROL_OFFSET = 0x800   # control block start within para
CTRL_SKIP_SECTORS = CONTROL_OFFSET // 512        # = 4
CTRL_LEN = 32
MAGIC = b"BCAB"                      # control block [4:8]
ANDROID_MAGIC = "414e44524f494421"   # "ANDROID!" hex — first 8 bytes of a boot part
STAGE_PATH = "/data/r1distro/stage.img"
SWITCH_PATH = "/tmp/switch.bin"
BACKUP_DIR = "/data/r1distro/backups"
DEFAULT_HOST = "R1_TAILNET_IP"
MB = 1 << 20

# ssh flags: key auth (no password), no host-key prompt (stable key on /data),
# bounded connect. StrictHostKeyChecking=no is a deliberate trade for headless
# automation against a known local device; the host key lives on /data and is stable.
SSHOPTS = ["-o", "BatchMode=yes", "-o", "ConnectTimeout=8",
           "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null"]


def log(msg):
    print("[ab_flash] " + str(msg), flush=True)


def die(msg, code=1):
    print("[ab_flash] ERROR: " + str(msg), file=sys.stderr, flush=True)
    sys.exit(code)


def ssh(host, cmd, stdin_data=None, timeout=90):
    """Run `cmd` on the device via ssh; return CompletedProcess (bytes out/err)."""
    args = ["ssh", *SSHOPTS, "root@" + host, cmd]
    return subprocess.run(args, input=stdin_data, capture_output=True, timeout=timeout)


def ssh_txt(host, cmd, timeout=90):
    """Run `cmd`; return stripped stdout text."""
    return ssh(host, cmd, timeout=timeout).stdout.decode(errors="replace").strip()


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(MB), b""):
            h.update(chunk)
    return h.hexdigest()


def device_sha256(host, path):
    return ssh_txt(host, "sha256sum '%s' 2>/dev/null | cut -d' ' -f1" % path, timeout=180)


# ---- control block ----------------------------------------------------------
def read_control_block(host):
    """Return the 32-byte control block from para+0x800 as bytes, or None."""
    r = ssh(host, "dd if=%s bs=512 skip=%d count=1 2>/dev/null | head -c %d"
            % (PARA_PART, CTRL_SKIP_SECTORS, CTRL_LEN))
    if r.returncode != 0 or len(r.stdout) < CTRL_LEN:
        return None
    return r.stdout[:CTRL_LEN]


def parse_control_block(cb):
    """Parse the 32-byte block into a dict (magic/crc validity + per-slot fields)."""
    stored_crc = int.from_bytes(cb[28:32], "little")
    calc_crc = zlib.crc32(cb[0:28]) & 0xFFFFFFFF
    slots = {}
    for name, off in (("a", 12), ("b", 14)):
        v = cb[off]
        slots[name] = {"byte": v, "prio": v & 0xF, "tries": (v >> 4) & 0x7,
                       "ok": bool(v & 0x80)}
    return {
        "magic_ok": cb[4:8] == MAGIC,
        "crc_ok": stored_crc == calc_crc,
        "stored_crc": stored_crc,
        "calc_crc": calc_crc,
        "slot_count": cb[9] & 0x7,
        "slots": slots,
    }


def build_switch_block(cb, target):
    """Return (new_block, parsed) activating `target`.

    Marking (empirically corrected 2026-12-14, supersedes the ab-rollback-semantics
    recommendation): write the target MARKED — 0x9F (prio 15, tries 1, successful 1)
    + state byte 0x00. A fresh unmarked target (0x0F) is NOT selected by LK on this
    device: it booted the marked lower-priority slot instead and zeroed the unmarked
    info byte at boot. 0x9F is the pattern proven in both wireless activations and
    matches LK's own promotion of a booted slot. Trade-off: pre-init failures get no
    auto-rollback under the marked=trusted LK model — mitigated by read-back gates,
    an unchanged pre-init surface, and the USB/fastboot floor. The other (running,
    known-good) slot is forced prio 14 + successful 1. Recomputes crc32. Raises
    ValueError on bad magic or crc.
    """
    p = parse_control_block(cb)
    if not p["magic_ok"]:
        raise ValueError("control-block magic is not BCAB — wrong partition?")
    if not p["crc_ok"]:
        raise ValueError("control-block crc mismatch (stored %08x != calc %08x)"
                         % (p["stored_crc"], p["calc_crc"]))
    b = bytearray(cb)
    t_off, o_off = (12, 14) if target == "a" else (14, 12)
    b[t_off]     = 0x9F                      # target: prio 15, tries 1, successful (proven pattern)
    b[t_off + 1] = 0x00                      # clear any stale state byte (stock 0x00)
    b[o_off]     = (b[o_off] & 0x70) | 0x8E  # other: keep tries, successful=1, prio 14
    crc = zlib.crc32(bytes(b[0:28])) & 0xFFFFFFFF
    b[28:32] = crc.to_bytes(4, "little")
    return bytes(b), p


def hexdump32(b):
    return " ".join("%02x" % x for x in b)


# ---- partition sanity -------------------------------------------------------
def part_magic(host, part):
    return ssh_txt(host, "dd if=%s bs=8 count=1 2>/dev/null | od -A n -t x1 2>/dev/null | tr -d ' \\n'" % part)


def part_size(host, part):
    try:
        return int(ssh_txt(host, "blockdev --getsize64 %s 2>/dev/null" % part))
    except ValueError:
        return 0


# ---- main -------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description="Wireless A/B boot-slot flasher for Rabbit R1")
    ap.add_argument("image", help="local packed boot.img to flash")
    ap.add_argument("--host", default=DEFAULT_HOST, help="device tailnet address")
    ap.add_argument("--sha", help="expected sha256 of IMAGE (gate)")
    ap.add_argument("--slot", choices=["a", "b"], help="force target slot (default: inactive)")
    ap.add_argument("--no-reboot", action="store_true", help="stage+switch, do not reboot")
    ap.add_argument("--dry-run", action="store_true", help="checks + plan only; write nothing")
    ap.add_argument("--backup", action="store_true", help="back up target slot first")
    ap.add_argument("--yes", action="store_true", help="skip confirmation prompt")
    args = ap.parse_args()

    host, img = args.host, args.image
    log("=== ab_flash: wireless A/B boot-slot flash ===")

    # 0. image integrity ------------------------------------------------------
    if not os.path.isfile(img):
        die("image not found: " + img)
    img_size = os.path.getsize(img)
    img_sha = sha256_file(img)
    ceil_mib = (img_size + MB - 1) // MB
    log("image       : %s (%d bytes, %d MiB)" % (img, img_size, ceil_mib))
    log("local sha256: %s" % img_sha)
    if args.sha and args.sha.lower() != img_sha:
        die("--sha mismatch (want %s, image is %s) — nothing written" % (args.sha, img_sha))

    # 1. reachability ---------------------------------------------------------
    log("device      : root@%s" % host)
    r = ssh(host, "echo reachable", timeout=20)
    if r.returncode != 0 or b"reachable" not in r.stdout:
        die("device not reachable at %s — is it up and on the tailnet?" % host)
    log("device      : reachable")

    # 2. active slot ----------------------------------------------------------
    cmd_slot = ssh_txt(host, "grep -o 'androidboot.slot_suffix=_[ab]' /proc/cmdline 2>/dev/null")
    active = cmd_slot[-1] if cmd_slot else None
    if active not in ("a", "b"):
        die("could not determine active slot from /proc/cmdline (got '%s')" % cmd_slot)
    log("active slot : %s  (running now — its partition is WP-locked, never written)" % active)

    # 3. control block --------------------------------------------------------
    cb = read_control_block(host)
    if cb is None:
        die("could not read the 32-byte control block from %s+0x800" % PARA_PART)
    p = parse_control_block(cb)
    log("ctrl block  : %s" % hexdump32(cb))
    log("              magic=%s crc=%s (stored %08x / calc %08x) slot_count=%d"
        % ("OK" if p["magic_ok"] else "BAD", "OK" if p["crc_ok"] else "BAD",
           p["stored_crc"], p["calc_crc"], p["slot_count"]))
    for s in ("a", "b"):
        d = p["slots"][s]
        log("              slot %s: info=%02x prio=%d tries=%d successful=%s"
            % (s, d["byte"], d["prio"], d["tries"], d["ok"]))
    if not p["magic_ok"] or not p["crc_ok"]:
        die("control block failed validation — refusing to touch para")

    # 4. target slot ----------------------------------------------------------
    if args.slot:
        target = args.slot
        if target == active:
            die("--slot %s equals the ACTIVE slot; its partition is write-protected. "
                "Pick the other slot." % target)
    else:
        target = "b" if active == "a" else "a"
    tpart = SLOT_PART[target]
    log("target slot : %s  ->  %s  (inactive; safe to write)" % (target, tpart))

    # 5. partition sanity -----------------------------------------------------
    pm = part_magic(host, tpart)
    ps = part_size(host, tpart)
    log("target part : magic=%s size=%d bytes" % (pm or "(none)", ps))
    if pm != ANDROID_MAGIC:
        die("%s does not have ANDROID! boot magic (got %r) — wrong partition, refusing"
            % (tpart, pm))
    if ps and ps < img_size:
        die("target partition too small (%d < image %d) — refusing" % (ps, img_size))

    # 6. build the switch block ----------------------------------------------
    try:
        switch_block, _ = build_switch_block(cb, target)
    except ValueError as e:
        die(str(e))
    sw_sha = sha256_bytes(switch_block)
    log("switch block: %s" % hexdump32(switch_block))
    log("              sha256=%s  (activates slot %s, keeps the other as fallback)"
        % (sw_sha, target))

    # 7. dry-run stop ---------------------------------------------------------
    if args.dry_run:
        log("--- DRY RUN: nothing written. Plan would be: ---")
        log("  1. stage image -> %s (verify sha)" % STAGE_PATH)
        if args.backup:
            log("  2. back up %s -> %s/<slot>.<ts>.img" % (tpart, BACKUP_DIR))
        log("  3. blockdev --setrw %s ; dd image -> %s ; sync ; read-back sha verify" % (tpart, tpart))
        log("  4. write switch block -> %s+0x800 ; sync ; read-back sha verify" % PARA_PART)
        log("  5. %s" % ("reboot -f, poll for recovery, verify slot==%s" % target
                         if not args.no_reboot else "NO REBOOT (--no-reboot); activate manually"))
        log("=== DRY-RUN OK ===")
        return

    # 8. confirmation ---------------------------------------------------------
    if not args.yes:
        if not sys.stdin.isatty():
            die("non-interactive session: re-run with --yes to confirm")
        ans = input("[ab_flash] Write to slot %s (%s), flip boot priority, %s. Proceed? [y/N] "
                    % (target, tpart, "reboot into it" if not args.no_reboot else "leave staged"))
        if ans.strip().lower() not in ("y", "yes"):
            die("aborted by user")

    # 9. stage image ----------------------------------------------------------
    log("staging image -> %s ..." % STAGE_PATH)
    with open(img, "rb") as f:
        r = ssh(host, "cat > '%s'" % STAGE_PATH, stdin_data=f.read(), timeout=300)
    if r.returncode != 0:
        die("staging failed (rc=%d): %s" % (r.returncode, r.stderr.decode(errors='replace')[:200]))
    staged_sha = device_sha256(host, STAGE_PATH)
    if staged_sha != img_sha:
        die("staged image sha mismatch (device %s != local %s) — nothing flashed"
            % (staged_sha, img_sha))
    log("staged sha256 verified: %s" % staged_sha)

    # 10. optional backup of the target slot ---------------------------------
    if args.backup:
        ts = time.strftime("%Y%m%dT%H%M%S", time.gmtime())
        bak = "%s/%s.%s.img" % (BACKUP_DIR, os.path.basename(tpart), ts)
        log("backing up %s -> %s" % (tpart, bak))
        ssh(host, "mkdir -p %s; dd if=%s bs=1M count=%d 2>/dev/null | head -c %d > '%s'; sync"
            % (BACKUP_DIR, tpart, ceil_mib, img_size, bak), timeout=180)
        bsha = device_sha256(host, bak)
        log("backup sha256: %s" % bsha)

    # 11. write the inactive slot + verify -----------------------------------
    log("writing image -> %s (blockdev --setrw + dd + sync) ..." % tpart)
    r = ssh(host, "blockdev --setrw %s; dd if='%s' of=%s bs=1M 2>&1; sync"
            % (tpart, STAGE_PATH, tpart), timeout=180)
    rb_sha = ssh_txt(host, "dd if=%s bs=1M count=%d 2>/dev/null | head -c %d | sha256sum | cut -d' ' -f1"
                     % (tpart, ceil_mib, img_size), timeout=180)
    if rb_sha != img_sha:
        die("READ-BACK MISMATCH after write (device %s != image %s). "
            "para NOT switched, no reboot — device still boots slot %s."
            % (rb_sha, img_sha, active))
    log("read-back sha256 verified: %s  ✓ slot %s now holds the new image" % (rb_sha, target))

    # 12. switch para + verify ------------------------------------------------
    log("switching boot priority -> slot %s (para+0x800) ..." % target)
    r = ssh(host, "cat > '%s'" % SWITCH_PATH, stdin_data=switch_block)
    if r.returncode != 0:
        die("failed to push switch block")
    dev_sw_sha = device_sha256(host, SWITCH_PATH)
    if dev_sw_sha != sw_sha:
        die("switch-block transfer mismatch (device %s != host %s)" % (dev_sw_sha, sw_sha))
    r = ssh(host, "dd if='%s' of=%s bs=1 seek=%d conv=notrunc 2>&1; sync"
            % (SWITCH_PATH, PARA_PART, CONTROL_OFFSET), timeout=60)
    rb_sw_sha = ssh_txt(host, "dd if=%s bs=512 skip=%d count=1 2>/dev/null | head -c %d | sha256sum | cut -d' ' -f1"
                        % (PARA_PART, CTRL_SKIP_SECTORS, CTRL_LEN), timeout=60)
    if rb_sw_sha != sw_sha:
        die("para read-back MISMATCH after switch (device %s != %s). "
            "Boot priority NOT changed — device still boots slot %s. Image is staged on %s."
            % (rb_sw_sha, sw_sha, active, tpart))
    log("para read-back verified: slot %s is now highest priority ✓" % target)

    # 13. reboot + recovery ---------------------------------------------------
    if args.no_reboot:
        log("=== STAGED (no reboot). Activate later with:  ssh root@%s 'reboot -f'  ===" % host)
        log("=== ab_flash: stage complete ===")
        return

    log("reboot -f ...")
    try:
        ssh(host, "sync; reboot -f", timeout=20)
    except Exception:
        pass  # connection drops as the device resets — expected
    log("waiting for device to come back on the tailnet ...")
    time.sleep(25)
    booted = None
    for i in range(1, 31):
        r = ssh(host, "echo up", timeout=15)
        if r.returncode == 0 and b"up" in r.stdout:
            slot = ssh_txt(host, "grep -o 'androidboot.slot_suffix=_[ab]' /proc/cmdline 2>/dev/null")[-1:]
            ver = ssh_txt(host, "cat /etc/r1distro-version 2>/dev/null") or "(none)"
            ts0 = ssh_txt(host, "cut -d. -f1 /proc/uptime")
            log("device back (poll %d): slot=%s version=%s uptime=%ss" % (i, slot or "?", ver, ts0))
            if slot == target:
                booted = target
                break
            else:
                die("device came back on slot %s, expected %s — investigate "
                    "(the other slot is the fallback; USB fastboot is the recovery floor)"
                    % (slot or "?", target))
        time.sleep(5)
    if booted != target:
        die("device did not return on the tailnet within ~%ds — check power/USB console" % (25 + 30 * 5))

    log("=== ab_flash SUCCESS: booted slot %s ===" % target)
    log("  version : %s" % (ssh_txt(host, "cat /etc/r1distro-version 2>/dev/null") or "(none)"))
    log("  slot    : %s" % ssh_txt(host, "grep -o 'androidboot.slot_suffix=_[ab]' /proc/cmdline 2>/dev/null"))
    log("  tailscale: %s" % (ssh_txt(host, "ip -4 addr show tailscale0 2>/dev/null | grep -o 'inet [0-9.]*' | head -1") or "(not up)"))


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        die("interrupted", 130)
    except subprocess.TimeoutExpired as e:
        die("ssh command timed out: %s" % e, 2)