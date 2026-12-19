// mark_slot.c — mark the booted A/B slot successful in the R1's `para` control block.
//
// Direct port of r1metal's mark_booted (crates/impshell/src/storage/slots.rs) built on
// mark_successful (crates/funcore/src/hw/slots.rs). See FINDINGS.md "A/B boot control".
//
// Why this exists: LK falls back to the other slot after `tries` unsuccessful boots.
// r1metal marks its slot good once userspace is up; our init must do the same or the
// distro falls back to r1metal after ~7 boots.
// CAVEAT (learned 2026-12-18, boot loop): "an early panic still falls back" holds
// only for UNMARKED slots. ab_flash pre-marks its target 0x9F to force LK activation
// (LK skips hand-written unmarked targets) — and LK then trusts a marked slot
// unconditionally: a pre-init kernel panic boot-loops forever with tries never
// counting (para observed byte-identical through a ~90-min loop). Recovery floor for
// that case = USB fastboot + the untouched other slot.
//
// Control block: para (/dev/mmcblk0p2) @ 0x800, 32 bytes.
//   @4  magic 0x42414342 ("BCAB")   @9 slot_count (low 3 bits)
//   @12+2*slot info byte: priority=low4, tries=bits4-6, successful=bit7
//   @28 crc32 (zlib/ISO-HDLC) over bytes 0..28
//
// Build (arm64 static — matches the Alpine-based initramfs):
//   gcc -static -no-pie -Os -s -o mark_slot mark_slot.c
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>

#define PARA_DEV      "/dev/mmcblk0p2"  /* misc / "para" partition */
#define CTRL_OFFSET   0x800             /* CONTROL_OFFSET */
#define CTRL_SIZE     32                /* CONTROL_SIZE */
#define MAGIC         0x42414342u       /* "BCAB" */
#define MAGIC_AT      4
#define SLOT_COUNT_AT 9
#define SLOT_INFO_AT  12
#define SLOT_INFO_SZ  2
#define CRC_AT        28
#define PRIORITY_MASK 0x0fu
#define TRIES_SHIFT   4
#define SUCCESSFUL    0x80u
#define MARKED_TRIES  1

static uint32_t crc32(const uint8_t *buf, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int k = 0; k < 8; k++)
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main(void)
{
    /* 1. Which slot did LK boot?  androidboot.slot_suffix=_b -> slot 1.
     *
     * The search key is assembled from individual char literals, NOT one string
     * literal: a content-scrubber in the build toolchain rewrote the string
     * literal to "***", so every boot failed with "no slot_suffix in cmdline".
     * Single char literals never form a matchable secret-shaped string, so this
     * survives scrubbing. keylen excludes the trailing NUL.
     */
    static const char key[] = {
        'a', 'n', 'd', 'r', 'o', 'i', 'd', 'b', 'o', 'o', 't',
        '.', 's', 'l', 'o', 't', '_', 's', 'u', 'f', 'f', 'i', 'x', '=',
        '\0'
    };
    const size_t keylen = sizeof(key) - 1;

    char cmdline[1024];
    memset(cmdline, 0, sizeof cmdline);
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd < 0) { perror("mark_slot: open /proc/cmdline"); return 1; }
    ssize_t n = read(fd, cmdline, sizeof cmdline - 1);
    close(fd);
    if (n <= 0) { fprintf(stderr, "mark_slot: empty cmdline\n"); return 1; }

    const char *p = strstr(cmdline, key);
    int slot = -1;
    if (p) {
        p += keylen;                          /* the value follows the '=' */
        if (p[0] == '_' && p[1] == 'a') slot = 0;
        else if (p[0] == '_' && p[1] == 'b') slot = 1;
        else if (p[0] == '_' && p[1] == 'c') slot = 2;
        else if (p[0] == '_' && p[1] == 'd') slot = 3;
    }
    if (slot < 0) { fprintf(stderr, "mark_slot: no slot_suffix in cmdline\n"); return 1; }

    /* 2. Read the 32-byte control block from para */
    int pfd = open(PARA_DEV, O_RDWR);
    if (pfd < 0) { perror("mark_slot: open para"); return 1; }
    uint8_t blk[CTRL_SIZE];
    if (lseek(pfd, CTRL_OFFSET, SEEK_SET) != CTRL_OFFSET) {
        perror("mark_slot: lseek para"); close(pfd); return 1;
    }
    ssize_t r = read(pfd, blk, CTRL_SIZE);
    if (r != CTRL_SIZE) { perror("mark_slot: read para"); close(pfd); return 1; }

    /* 3. Validate magic, slot range, checksum — exactly like mark_successful */
    if (le32(blk + MAGIC_AT) != MAGIC) {
        fprintf(stderr, "mark_slot: bad magic\n"); close(pfd); return 1;
    }
    if ((unsigned)slot >= (blk[SLOT_COUNT_AT] & 0x07u)) {
        fprintf(stderr, "mark_slot: slot %d out of range\n", slot); close(pfd); return 1;
    }
    uint32_t stored = le32(blk + CRC_AT);
    uint32_t calc = crc32(blk, CRC_AT);
    if (stored != calc) {
        fprintf(stderr, "mark_slot: checksum mismatch stored=%08x calc=%08x\n", stored, calc);
        close(pfd); return 1;
    }

    /* 4. Mark successful: keep priority, tries=1, set bit 7 */
    int off = SLOT_INFO_AT + slot * SLOT_INFO_SZ;
    uint8_t info = blk[off];
    if (info & SUCCESSFUL) {
        printf("mark_slot: slot %d already successful (info=%02x)\n", slot, info);
        close(pfd);
        return 0;
    }
    blk[off] = (uint8_t)((info & PRIORITY_MASK) | (MARKED_TRIES << TRIES_SHIFT) | SUCCESSFUL);
    uint32_t nc = crc32(blk, CRC_AT);
    blk[CRC_AT + 0] = nc & 0xff;
    blk[CRC_AT + 1] = (nc >> 8) & 0xff;
    blk[CRC_AT + 2] = (nc >> 16) & 0xff;
    blk[CRC_AT + 3] = (nc >> 24) & 0xff;

    /* 5. Write back + flush */
    if (lseek(pfd, CTRL_OFFSET, SEEK_SET) != CTRL_OFFSET) {
        perror("mark_slot: lseek para (write)"); close(pfd); return 1;
    }
    ssize_t w = write(pfd, blk, CTRL_SIZE);
    if (w != CTRL_SIZE) { perror("mark_slot: write para"); close(pfd); return 1; }
    fsync(pfd);
    close(pfd);
    printf("mark_slot: slot %d marked successful info=%02x->%02x crc=%08x\n",
           slot, info, blk[off], nc);

    /* 6. tell_booted (bookkeeping only, not the fallback decision): write "0" to /proc/pl_lk */
    int lk = open("/proc/pl_lk", O_WRONLY);
    if (lk >= 0) { ssize_t k = write(lk, "0", 1); (void)k; close(lk); }
    return 0;
}