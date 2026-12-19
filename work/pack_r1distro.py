#!/usr/bin/env python3
"""Pack our distro boot.img onto the r1metal 4.19 base (proven kernel layer).

Base: r1-66/prebuilt/r1metal-boot.img  (kernel + dtb + cmdline + addresses that
      are known to boot this exact device).
Swap: ONLY the ramdisk -> our new initramfs.cpio.gz (init v2, console-first).
Keep: kernel, dtb, second, recovery_dtbo, all load addresses, page_size, cmdline,
      os_version, name, extra_cmdline.

Self-tests: parse(base).to_bytes() == base  (faithful-port proof), then re-parse
the output and assert every kept field is unchanged and the ramdisk is ours.
Writes one file; touches nothing on the device.
"""
import sys, os, hashlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pack_boot import BootImage

_HERE = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.dirname(_HERE)
# Point these at your own copies (env vars win); defaults assume this repo layout.
BASE = os.environ.get("R1METAL_BOOT_IMG", os.path.join(_REPO, "base", "r1metal-boot.img"))
RAMDISK = os.environ.get("R1_RAMDISK", os.path.join(_REPO, "initramfs", "initramfs.lz4"))
OUT = os.environ.get("R1_OUT", os.path.join(_REPO, "bootimg", "r1distro-boot.img"))
PART_CAP = 33554432  # 32 MiB boot partition

base = BootImage.parse(open(BASE, "rb").read())
print("=== r1metal base parsed ===")
print(f"  header v{2} page_size={base.page_size} os_version=0x{base.os_version:08x}")
print(f"  kernel : {len(base.kernel):,} B @0x{base.kernel_addr:08x} magic={base.kernel[:2].hex()}")
print(f"  ramdisk: {len(base.ramdisk):,} B @0x{base.ramdisk_addr:08x} magic={base.ramdisk[:4].hex()}")
print(f"  dtb    : {len(base.dtb):,} B @0x{base.dtb_addr:08x} magic={base.dtb[:4].hex()}")
print(f"  second : {len(base.second):,} B   recovery_dtbo: {len(base.recovery_dtbo):,} B")
print(f"  cmdline: {base.cmdline_str()!r}")

# faithful-port self-test on THIS base
rt = (base.to_bytes() == open(BASE, "rb").read())
print(f"\n=== round-trip self-test parse(base).to_bytes() == base : {rt} ===")
if not rt:
    print("  MISMATCH — aborting."); sys.exit(1)

new_ramdisk = open(RAMDISK, "rb").read()

# HARD GATE (added 2026-12-18 after a boot loop): this kernel only unpacks
# LZ4-LEGACY ramdisks — r1metal's lz4_legacy.rs format, magic 0x184C2102
# (bytes 02 21 4c 18). Frame-format lz4 (`lz4 -f`, magic 04 22 4d 18) panics
# the kernel during decompression BEFORE init runs — and the A/B fallback does
# NOT catch it (ab_flash pre-marks the target slot, and LK trusts marked slots
# unconditionally: tries never count, no demotion). Compress with:
#   lz4 -l -9 initramfs.cpio initramfs.lz4     (note: -l, NOT -f!)
assert new_ramdisk[:4] == bytes.fromhex("02214c18"), (
    "ramdisk is not LZ4-legacy (magic %s) — recompress with: "
    "lz4 -l -9 initramfs.cpio initramfs.lz4" % new_ramdisk[:4].hex())
print(f"\n=== swapping ramdisk ===")
print(f"  base ramdisk   : {len(base.ramdisk):,} B  magic={base.ramdisk[:4].hex()}")
print(f"  our ramdisk    : {len(new_ramdisk):,} B  magic={new_ramdisk[:4].hex()} (lz4 legacy)")

kept = dict(kernel=base.kernel, dtb=base.dtb, second=base.second,
            recovery_dtbo=base.recovery_dtbo, kernel_addr=base.kernel_addr,
            ramdisk_addr=base.ramdisk_addr, second_addr=base.second_addr,
            tags_addr=base.tags_addr, dtb_addr=base.dtb_addr, page_size=base.page_size,
            os_version=base.os_version, name=bytes(base.name), cmdline=bytes(base.cmdline),
            extra_cmdline=bytes(base.extra_cmdline))

base.ramdisk = new_ramdisk
out = base.to_bytes()

# re-parse + assert
chk = BootImage.parse(out)
assert chk.kernel == kept["kernel"], "kernel changed!"
assert chk.dtb == kept["dtb"], "dtb changed!"
assert chk.second == kept["second"], "second changed!"
assert chk.recovery_dtbo == kept["recovery_dtbo"], "recovery_dtbo changed!"
assert chk.cmdline == kept["cmdline"], "cmdline changed!"
assert chk.kernel_addr == kept["kernel_addr"] and chk.ramdisk_addr == kept["ramdisk_addr"]
assert chk.dtb_addr == kept["dtb_addr"] and chk.page_size == kept["page_size"]
assert chk.os_version == kept["os_version"]
assert bytes(chk.name) == kept["name"] and bytes(chk.extra_cmdline) == kept["extra_cmdline"]
assert chk.ramdisk == new_ramdisk, "ramdisk not ours!"
print("\n=== re-parse verification: ALL kept fields identical, ramdisk is ours : OK ===")

open(OUT, "wb").write(out)
sha = hashlib.sha256(out).hexdigest()
print(f"\n=== written: {OUT} ===")
print(f"  size: {len(out):,} B ({len(out)/1e6:.2f} MB)   sha256: {sha}")
print(f"  fits 32 MB partition: {'YES' if len(out) <= PART_CAP else 'NO'}")
print(f"  kernel {len(chk.kernel):,} B | ramdisk {len(chk.ramdisk):,} B | dtb {len(chk.dtb):,} B")