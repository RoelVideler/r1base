#!/usr/bin/env python3
"""Build a newc cpio initramfs for the Rabbit R1, matching r1metal's format exactly.

Why not macOS `cpio`: it works for files, but it (a) writes a leading `.` entry and
`./`-prefixed names, (b) cannot embed character device nodes without root mknod, and
(c) uses lowercase hex / real inodes. r1metal's crates/image/src/cpio.rs is the format
the kernel provably unpacks, so this mirrors it byte-for-byte:

  header = "070701" + 13 fields of 8 CAPITAL hex digits (110 bytes)
  fields = [ino, mode, uid=0, gid=0, nlink, mtime=0, filesize,
            devmajor=0, devminor=0, rdevmajor, rdevminor, namesize, check=0]
  then name + NUL, pad to 4; then data, pad to 4. nlink=2 for dirs else 1.
  TRAILER!!! (ino=0, mode=0) then pad whole archive to 512.

Device nodes (dev/console etc.) are added explicitly so /dev/console exists before
init runs — this is what r1metal does and it silences "unable to open an initial
console". Paths are bare (no "./"), no "." entry, parents before children.
"""
import os, stat, sys

MAGIC = b"070701"
ALIGN = 4
BLOCK = 512
S_IFDIR = 0o040000
S_IFREG = 0o100000
S_IFLNK = 0o120000
S_IFCHR = 0o020000

# dev nodes to embed: (path, perm, major, minor) — matches what init.sh mknods + r1metal.
DEVNODES = [
    ("dev/console",  0o600, 5, 1),
    ("dev/null",     0o666, 1, 3),
    ("dev/zero",     0o666, 1, 5),
    ("dev/kmsg",     0o444, 1, 11),
    ("dev/tty",      0o666, 5, 0),
    ("dev/random",   0o666, 1, 8),
    ("dev/urandom",  0o666, 1, 9),
    ("dev/watchdog", 0o600, 10, 130),
]


class Cpio:
    def __init__(self):
        self.out = bytearray()
        self.ino = 0

    def _pad(self, to):
        while len(self.out) % to:
            self.out.append(0)

    def _push(self, path, mode, data=b"", rdev=(0, 0)):
        self.ino += 1
        nlink = 2 if (mode & S_IFDIR) else 1
        namesize = len(path.encode()) + 1
        fields = [self.ino, mode, 0, 0, nlink, 0, len(data), 0, 0,
                  rdev[0], rdev[1], namesize, 0]
        self.out += MAGIC
        for f in fields:
            self.out += ("%08X" % f).encode()
        self.out += path.encode() + b"\x00"
        self._pad(ALIGN)
        self.out += data
        self._pad(ALIGN)

    def dir(self, path, perm=0o755):
        self._push(path, S_IFDIR | perm)

    def file(self, path, perm, data):
        self._push(path, S_IFREG | perm, data)

    def symlink(self, path, target):
        self._push(path, S_IFLNK | 0o777, target.encode())

    def chardev(self, path, perm, major, minor):
        self._push(path, S_IFCHR | perm, b"", (major, minor))

    def finish(self):
        # TRAILER!!! with ino=0, mode=0 (as r1metal's finish() does)
        namesize = len("TRAILER!!!") + 1
        fields = [0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, namesize, 0]
        self.out += MAGIC
        for f in fields:
            self.out += ("%08X" % f).encode()
        self.out += b"TRAILER!!!\x00"
        self._pad(ALIGN)
        self._pad(BLOCK)
        return bytes(self.out)


def collect(root):
    """Yield (kind, relpath, extra) parents-before-children, no '.' entry."""
    entries = []

    def rec(rel):
        full = os.path.join(root, rel) if rel else root
        if rel:
            if os.path.islink(full):
                entries.append(("symlink", rel, os.readlink(full)))
            elif os.path.isdir(full):
                entries.append(("dir", rel, None))
            elif os.path.isfile(full):
                entries.append(("file", rel, None))
            # fifos/sockets/etc. are skipped
        if os.path.isdir(full) and not os.path.islink(full):
            for child in sorted(os.listdir(full)):
                rec((rel + "/" + child) if rel else child)

    rec("")
    return entries


def build(root):
    c = Cpio()
    counts = {"dir": 0, "file": 0, "symlink": 0}
    for kind, rel, extra in collect(root):
        if kind == "dir":
            c.dir(rel, 0o755)
        elif kind == "symlink":
            c.symlink(rel, extra)
        else:
            full = os.path.join(root, rel)
            with open(full, "rb") as fh:
                data = fh.read()
            perm = stat.S_IMODE(os.stat(full).st_mode)
            c.file(rel, perm, data)
        counts[kind] += 1
    for path, perm, major, minor in DEVNODES:
        c.chardev(path, perm, major, minor)
    return c.finish(), counts


def verify(blob):
    """Walk the archive with r1metal's parsing logic; report key entries."""
    at = 0
    n = 0
    seen = {}
    while at < len(blob):
        if blob[at:at + 6] != MAGIC:
            return f"WALK BROKE at {at}: {blob[at:at+6]!r}"
        def fld(i):
            return int(blob[at + 6 + 8 * i: at + 6 + 8 * (i + 1)], 16)
        mode, filesize, namesize = fld(1), fld(6), fld(11)
        name = blob[at + 110: at + 110 + namesize - 1].decode(errors="replace")
        if name == "TRAILER!!!":
            return f"OK: {n} entries + TRAILER, walked cleanly to end"
        seen[name] = (oct(mode), filesize)
        n += 1
        at = ((at + 110 + namesize + 3) // 4 * 4) + filesize
        at = (at + 3) // 4 * 4
    return f"ran off end after {n} without TRAILER"


if __name__ == "__main__":
    root = sys.argv[1] if len(sys.argv) > 1 else \
        "initramfs/root"
    out = sys.argv[2] if len(sys.argv) > 2 else \
        "initramfs/initramfs.cpio"
    blob, counts = build(root)
    with open(out, "wb") as fh:
        fh.write(blob)
    print(f"built {out}: {len(blob):,} B")
    print(f"  dirs={counts['dir']} files={counts['file']} symlinks={counts['symlink']} "
          f"devnodes={len(DEVNODES)}")
    print(f"  verify: {verify(blob)}")
    # spot-check the entries that matter
    import subprocess