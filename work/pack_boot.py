#!/usr/bin/env python3
"""Pack a P0 boot.img for the Rabbit R1 (6.6 GKI), mirroring r1metal's BootImage.

Format: Android boot header v2, 1660-byte header, sections page-aligned after the
header in order kernel -> ramdisk -> second -> recovery_dtbo -> dtb, SHA1 id over
each section + its LE length. Ported 1:1 from
r1metal-rabbit-r1-source/crates/image/src/bootimg.rs (whose test suite proves
parse(stock).to_bytes() == stock byte-for-byte).

P0 = swap kernel (6.6 Image.gz) + ramdisk (initramfs.cpio.gz) into the STOCK
boot_a.bin header, keeping dtb / second / recovery_dtbo / addresses / cmdline.
Writes only this file; touches nothing on the device.
"""
import struct, hashlib, sys

MAGIC = b"ANDROID!"
HEADER_VERSION = 2
HEADER_SIZE = 1660
NAME_LEN = 16
CMDLINE_LEN = 512
ID_LEN = 32
EXTRA_CMDLINE_LEN = 1024


def page_aligned(length, page):
    return -(-length // page) * page  # div_ceil


def word(image, at):
    return struct.unpack_from("<I", image, at)[0]


class BootImage:
    def __init__(self):
        self.kernel = b""; self.ramdisk = b""; self.second = b""
        self.recovery_dtbo = b""; self.dtb = b""
        self.kernel_addr = self.ramdisk_addr = self.second_addr = 0
        self.tags_addr = 0; self.dtb_addr = 0; self.page_size = 0
        self.os_version = 0
        self.name = bytearray(NAME_LEN)
        self.cmdline = bytearray(CMDLINE_LEN)
        self.extra_cmdline = bytearray(EXTRA_CMDLINE_LEN)

    @classmethod
    def parse(cls, image):
        if len(image) < HEADER_SIZE or not image.startswith(MAGIC):
            raise ValueError("missing ANDROID! magic")
        f = lambda at: word(image, at)
        page_size, header_version, header_size = f(36), f(40), f(1644)
        if header_version != HEADER_VERSION:
            raise ValueError(f"boot header version {header_version}, only {HEADER_VERSION} supported")
        if header_size != HEADER_SIZE:
            raise ValueError(f"header size field is {header_size}, expected {HEADER_SIZE}")
        if page_size == 0 or (page_size & (page_size - 1)) != 0:
            raise ValueError(f"page size {page_size} is not a power of two")
        page = page_size
        state = {"off": page_aligned(HEADER_SIZE, page)}

        def section(size_at, what):
            size = f(size_at)
            end = state["off"] + size
            if end > len(image):
                raise ValueError(f"image ends inside the {what} section")
            data = image[state["off"]:end]
            state["off"] += page_aligned(size, page)
            return data

        bi = cls()
        bi.kernel = section(8, "kernel")
        bi.ramdisk = section(16, "ramdisk")
        bi.second = section(24, "second")
        bi.recovery_dtbo = section(1632, "recovery dtbo")
        bi.dtb = section(1648, "dtb")
        bi.kernel_addr = f(12); bi.ramdisk_addr = f(20); bi.second_addr = f(28)
        bi.tags_addr = f(32)
        bi.dtb_addr = f(1652) | (f(1656) << 32)
        bi.page_size = page_size
        bi.os_version = f(44)
        bi.name = bytearray(image[48:48 + NAME_LEN])
        bi.cmdline = bytearray(image[64:64 + CMDLINE_LEN])
        bi.extra_cmdline = bytearray(image[608:608 + EXTRA_CMDLINE_LEN])
        return bi

    def id(self):
        sha = hashlib.sha1()
        for part in (self.kernel, self.ramdisk, self.second, self.recovery_dtbo, self.dtb):
            sha.update(part)
            sha.update(struct.pack("<I", len(part)))
        digest = sha.digest()
        out = bytearray(ID_LEN)
        out[:len(digest)] = digest
        return bytes(out)

    def to_bytes(self):
        page = self.page_size
        if self.recovery_dtbo:
            recovery_dtbo_offset = (page_aligned(HEADER_SIZE, page)
                                    + page_aligned(len(self.kernel), page)
                                    + page_aligned(len(self.ramdisk), page)
                                    + page_aligned(len(self.second), page))
        else:
            recovery_dtbo_offset = 0
        out = bytearray()
        out += MAGIC
        out += struct.pack("<I", len(self.kernel))
        out += struct.pack("<I", self.kernel_addr)
        out += struct.pack("<I", len(self.ramdisk))
        out += struct.pack("<I", self.ramdisk_addr)
        out += struct.pack("<I", len(self.second))
        out += struct.pack("<I", self.second_addr)
        out += struct.pack("<I", self.tags_addr)
        out += struct.pack("<I", self.page_size)
        out += struct.pack("<I", HEADER_VERSION)
        out += struct.pack("<I", self.os_version)
        out += self.name
        out += self.cmdline
        out += self.id()
        out += self.extra_cmdline
        out += struct.pack("<I", len(self.recovery_dtbo))
        out += struct.pack("<Q", recovery_dtbo_offset)
        out += struct.pack("<I", HEADER_SIZE)
        out += struct.pack("<I", len(self.dtb))
        out += struct.pack("<Q", self.dtb_addr)
        assert len(out) == HEADER_SIZE, f"header is {len(out)}, expected {HEADER_SIZE}"
        for part in (b"", self.kernel, self.ramdisk, self.second, self.recovery_dtbo, self.dtb):
            out += part
            out += b"\x00" * (page_aligned(len(out), page) - len(out))
        return bytes(out)

    def cmdline_str(self):
        return self.cmdline.split(b"\x00", 1)[0].decode(errors="replace")


def main():
    STOCK = "STOCK_BACKUP_DIR/dump/boot_a.bin"
    KERNEL = "KERNEL_BUILD_DIR/Image.gz"
    RAMDISK = "PROJECT_DIR/r1-66/initramfs/initramfs.cpio.gz"
    OUT = "PROJECT_DIR/r1-66/bootimg/p1-boot.img"

    stock = open(STOCK, "rb").read()
    bi = BootImage.parse(stock)

    print("=== stock boot_a.bin parsed ===")
    print(f"  header_version=2 page_size={bi.page_size} os_version=0x{bi.os_version:08x}")
    print(f"  kernel: {len(bi.kernel):,} B @addr 0x{bi.kernel_addr:08x}  magic={bi.kernel[:4].hex()}")
    print(f"  ramdisk: {len(bi.ramdisk):,} B @addr 0x{bi.ramdisk_addr:08x} magic={bi.ramdisk[:4].hex()}")
    print(f"  second: {len(bi.second):,} B  recovery_dtbo: {len(bi.recovery_dtbo):,} B")
    print(f"  dtb: {len(bi.dtb):,} B @addr 0x{bi.dtb_addr:08x} magic={bi.dtb[:4].hex()}")
    print(f"  tags_addr=0x{bi.tags_addr:08x}")
    print(f"  cmdline: {bi.cmdline_str()!r}")

    # faithful-port self-test: must reproduce stock byte-for-byte
    rebuilt = bi.to_bytes()
    rt = (rebuilt == stock[:len(rebuilt)])
    print(f"\n=== round-trip self-test: parse(stock).to_bytes() == stock : {rt} ===")
    if not rt:
        print("  MISMATCH — port is not faithful; aborting.")
        sys.exit(1)

    # kernel-format consistency: stock kernel vs bundle Image.gz
    new_kernel = open(KERNEL, "rb").read()
    new_ramdisk = open(RAMDISK, "rb").read()
    print(f"\n=== kernel format check ===")
    gzip_magic = b"\x1f\x8b"
    stock_gzip = bi.kernel[:2] == gzip_magic
    bundle_gzip = new_kernel[:2] == gzip_magic
    print(f"  stock kernel magic : {bi.kernel[:2].hex()}  ({'gzip' if stock_gzip else 'NOT gzip'})")
    print(f"  bundle Image.gz    : {new_kernel[:2].hex()}  ({'gzip' if bundle_gzip else 'NOT gzip'})")
    if stock_gzip != bundle_gzip:
        print("  WARNING: stock and bundle kernel compression differ — LK may expect one format")

    # build P0: swap kernel + ramdisk + dtb, keep second/recovery_dtbo/addresses/cmdline
    DTB = "PROJECT_DIR/r1-66/work/stock-boot-dtb-17aa840-p2.dtb"
    bi.kernel = new_kernel
    bi.ramdisk = new_ramdisk
    bi.dtb = open(DTB, "rb").read()
    p0 = bi.to_bytes()

    # verify the output re-parses to what we put in
    chk = BootImage.parse(p0)
    assert chk.kernel == new_kernel and chk.ramdisk == new_ramdisk and chk.dtb == bi.dtb
    assert chk.kernel_addr == bi.kernel_addr and chk.ramdisk_addr == bi.ramdisk_addr
    assert chk.page_size == bi.page_size and chk.cmdline == bi.cmdline

    open(OUT, "wb").write(p0)
    print(f"\n=== P0 boot.img written ===")
    print(f"  {OUT}")
    print(f"  size: {len(p0):,} B ({len(p0)/1e6:.2f} MB)  [partition cap 33,554,432 B]")
    print(f"  kernel: {len(chk.kernel):,} B  ramdisk: {len(chk.ramdisk):,} B  dtb: {len(chk.dtb):,} B")
    print(f"  re-parse verification: OK")
    fits = len(p0) <= 33554432
    print(f"  fits 32 MB partition: {'YES' if fits else 'NO'}")


if __name__ == "__main__":
    main()