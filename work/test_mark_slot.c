// test_mark_slot.c — native host-side check of the crc32 + marking math in mark_slot.c.
// Verifies against the LIVE control block read from the device and FINDINGS' expected
// marked values. Compile: cc -O2 -o test_mark_slot test_mark_slot.c && ./test_mark_slot
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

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

int main(void)
{
    /* Live para control block @0x800 as read from the device (slot b = 0x6f). */
    uint8_t blk[32] = {
        0x5f,0x62,0x00,0x6d, 0x42,0x43,0x41,0x42, 0x01,0x32,0x00,0x00,
        0x9e,0x00,0x6f,0x03, 0x00,0x00,0x00,0x10, 0x00,0x00,0x13,0x07,
        0x00,0x00,0x00,0x00, 0x89,0x5c,0x7d,0x46
    };
    int ok = 1;

    uint32_t c0 = crc32(blk, 28);
    printf("crc32(current[0:28]) = %08x  expect 467d5c89  %s\n", c0,
           (c0 == 0x467d5c89u) ? "OK" : (ok = 0, "FAIL"));

    /* Mark slot b (index 1 -> info byte @14): keep priority, tries=1, successful=1 */
    blk[14] = (uint8_t)((blk[14] & 0x0f) | (1 << 4) | 0x80);
    uint32_t c1 = crc32(blk, 28);
    printf("info 0x6f -> 0x%02x ; crc = %08x  expect 2f61002e  %s\n",
           blk[14], c1, (c1 == 0x2f61002eu) ? "OK" : (ok = 0, "FAIL"));
    printf("marked block = %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x"
           "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n",
           blk[0],blk[1],blk[2],blk[3],blk[4],blk[5],blk[6],blk[7],
           blk[8],blk[9],blk[10],blk[11],blk[12],blk[13],blk[14],blk[15],
           blk[16],blk[17],blk[18],blk[19],blk[20],blk[21],blk[22],blk[23],
           blk[24],blk[25],blk[26],blk[27],blk[28],blk[29],blk[30],blk[31]);

    printf(ok ? "\nALL OK\n" : "\nFAILED\n");
    return ok ? 0 : 1;
}