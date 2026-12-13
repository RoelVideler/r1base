/*
 * wifi_power.c — power on the MediaTek gen4m WiFi radio on the Rabbit R1.
 *
 * Faithful port of r1metal's proven WMT bring-up
 * (crates/impshell/src/wifi/radio/driver.rs + crates/funcore/src/wifi/wmt.rs).
 *
 * Sequence:
 *   1. start_drivers(): ioctl handshake on /dev/wmtdetect
 *        HARDWARE_INIT -> ASK_CHIP -> NAME_CHIP -> CLEAN_UP -> START_DRIVERS
 *      which makes the kernel create /dev/stpwmt + /dev/wmtWifi.
 *   2. ask the driver to restore its saved calibration (best effort).
 *   3. configure(): on /dev/stpwmt push the ROM patches (mcu/bt/wifi) and the
 *      classic MCU patch, parsed from the firmware headers in /vendor/firmware.
 *   4. power_on(): write "1" to /dev/wmtWifi and answer the driver's questions
 *      on /dev/stpwmt with "ok" until the write completes.
 *
 * After a successful run wlan0 should be registered. Factory NVRAM calibration
 * is intentionally skipped (r1metal: "the radio works all the same" without it).
 *
 * Build (aarch64 musl static):  see work/build-wifi-power.sh
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/select.h>

#define DETECT "/dev/wmtdetect"
#define DRIVER "/dev/stpwmt"
#define POWER  "/dev/wmtWifi"
#define FWDIR  "/vendor/firmware"
#define CALIB  "/sys/module/wmt_drv/parameters/restore_calibration"

/* wmtdetect ioctls: type 'w' (0x77), 4-byte arg */
#define I_RD(nr) _IOC(_IOC_READ,  'w', (nr), 4)
#define I_WR(nr) _IOC(_IOC_WRITE, 'w', (nr), 4)
/* stpwmt ioctls: type 0xA0; 4-byte arg, or pointer arg */
#define P_WR(nr) _IOC(_IOC_WRITE, 0xA0, (nr), 4)
#define P_PT(nr) _IOC(_IOC_WRITE, 0xA0, (nr), sizeof(void *))

#define HARDWARE_INIT   I_RD(10)
#define ASK_CHIP        I_RD(3)
#define NAME_CHIP       I_WR(1)
#define CLEAN_UP        I_RD(5)
#define START_DRIVERS   I_RD(4)
#define SET_INTERFACE   P_WR(5)
#define SET_ROM_PATCH   P_PT(31)
#define SET_PATCH_COUNT P_WR(14)
#define SET_PATCH       P_PT(15)

/* Pin every ioctl to the value r1metal uses (verified from its unit test). */
_Static_assert(HARDWARE_INIT   == 0x8004770A, "HARDWARE_INIT");
_Static_assert(ASK_CHIP        == 0x80047703, "ASK_CHIP");
_Static_assert(NAME_CHIP       == 0x40047701, "NAME_CHIP");
_Static_assert(CLEAN_UP        == 0x80047705, "CLEAN_UP");
_Static_assert(START_DRIVERS   == 0x80047704, "START_DRIVERS");
_Static_assert(SET_INTERFACE   == 0x4004A005, "SET_INTERFACE");
_Static_assert(SET_ROM_PATCH   == 0x4008A01F, "SET_ROM_PATCH");
_Static_assert(SET_PATCH_COUNT == 0x4004A00E, "SET_PATCH_COUNT");
_Static_assert(SET_PATCH       == 0x4008A00F, "SET_PATCH");

#define INTERFACE         0x23
#define ROM_HEAD_BYTES    48
#define PATCH_HEAD_BYTES  28
#define NAME_BYTES        256

struct Record {
    uint32_t number;        /* offset 0  */
    uint8_t  address[4];    /* offset 4  */
    uint8_t  name[NAME_BYTES]; /* offset 8 */
};
_Static_assert(sizeof(struct Record) == 264, "Record size");
_Static_assert(__builtin_offsetof(struct Record, address) == 4, "address off");
_Static_assert(__builtin_offsetof(struct Record, name) == 8, "name off");

static const char *ROM_PATCHES[3] = {
    "soc1_0_ram_mcu_1_1_hdr.bin",
    "soc1_0_ram_bt_1_1_hdr.bin",
    "soc1_0_ram_wifi_1_1_hdr.bin",
};
static const char *CLASSIC_PATCH = "soc1_0_patch_mcu_1_1_hdr.bin";
#define PATCHES 1u

static void coldplug(void) {
    /* busybox mdev rescans sysfs and creates any new /dev nodes. */
    if (system("mdev -s >/dev/null 2>&1") != 0)
        (void)system("/sbin/mdev -s >/dev/null 2>&1");
}

static int path_exists(const char *p) { return access(p, F_OK) == 0; }

/* Read the first `bytes` of FWDIR/name. 0 on success. */
static int read_head(const char *name, void *buf, size_t bytes) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", FWDIR, name);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror(path); return -1; }
    size_t got = 0;
    while (got < bytes) {
        ssize_t n = read(fd, (char *)buf + got, bytes - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != bytes) { fprintf(stderr, "%s: short head (%zu of %zu)\n", name, got, bytes); return -1; }
    return 0;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int start_drivers(void) {
    int fd = open(DETECT, O_RDWR);
    if (fd < 0) { perror(DETECT " (is mtk_wcn_detect loaded?)"); return -1; }

    if (ioctl(fd, HARDWARE_INIT, 0) < 0) perror("HARDWARE_INIT");
    int chip = ioctl(fd, ASK_CHIP, 0);
    if (chip < 0) { perror("ASK_CHIP"); close(fd); return -1; }
    printf("wmtdetect: chip id %#x\n", chip);

    if (ioctl(fd, NAME_CHIP, chip) < 0) perror("NAME_CHIP");
    if (ioctl(fd, CLEAN_UP, 0) < 0)     perror("CLEAN_UP");
    int r = ioctl(fd, START_DRIVERS, chip);
    if (r < 0) perror("START_DRIVERS (result ignored, r1metal does the same)");
    close(fd);

    /* The nodes take a moment; rescan until they show up (<=5 s). */
    for (int i = 0; i < 50; i++) {
        coldplug();
        if (path_exists(DRIVER) && path_exists(POWER)) {
            printf("drivers started for chip %#x\n", chip);
            return 0;
        }
        usleep(100 * 1000);
    }
    fprintf(stderr, "drivers did not start: %s / %s never appeared\n", DRIVER, POWER);
    return -1;
}

static int configure(void) {
    int fd = open(DRIVER, O_RDWR);
    if (fd < 0) { perror(DRIVER " open"); return -1; }

    if (ioctl(fd, SET_INTERFACE, INTERFACE) < 0) perror("SET_INTERFACE");

    for (int i = 0; i < 3; i++) {
        uint8_t head[ROM_HEAD_BYTES];
        if (read_head(ROM_PATCHES[i], head, sizeof(head)) < 0) { close(fd); return -1; }
        struct Record rec;
        memset(&rec, 0, sizeof(rec));
        rec.number = be32(head + 28);              /* KIND_AT */
        rec.address[0] = 0;
        rec.address[1] = head[25];
        rec.address[2] = head[26];
        rec.address[3] = head[27];
        strncpy((char *)rec.name, ROM_PATCHES[i], NAME_BYTES - 1);
        if (ioctl(fd, SET_ROM_PATCH, &rec) < 0)
            fprintf(stderr, "SET_ROM_PATCH(%s) failed: %s\n", ROM_PATCHES[i], strerror(errno));
        printf("rom patch %-32s number=%u address=%02x%02x%02x%02x\n",
               ROM_PATCHES[i], rec.number, rec.address[0], rec.address[1],
               rec.address[2], rec.address[3]);
    }

    uint8_t head[PATCH_HEAD_BYTES];
    if (read_head(CLASSIC_PATCH, head, sizeof(head)) < 0) { close(fd); return -1; }
    uint8_t counts = head[24];
    uint32_t count = counts >> 4, number = counts & 0xF;
    if (count != PATCHES || number != PATCHES)
        fprintf(stderr, "%s: unexpected count/number (%u/%u), continuing\n",
                CLASSIC_PATCH, count, number);
    struct Record rec;
    memset(&rec, 0, sizeof(rec));
    rec.number = number;
    rec.address[0] = 0;
    rec.address[1] = head[25];
    rec.address[2] = head[26];
    rec.address[3] = head[27];
    strncpy((char *)rec.name, CLASSIC_PATCH, NAME_BYTES - 1);
    if (ioctl(fd, SET_PATCH_COUNT, PATCHES) < 0) perror("SET_PATCH_COUNT");
    if (ioctl(fd, SET_PATCH, &rec) < 0)          perror("SET_PATCH");
    printf("classic patch %-28s number=%u address=%02x%02x%02x%02x\n",
           CLASSIC_PATCH, rec.number, rec.address[0], rec.address[1],
           rec.address[2], rec.address[3]);
    return fd;
}

static int power_on(int drv) {
    /* The ON write can block while the core boots; answer its questions meanwhile. */
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return -1; }
    if (pid == 0) {
        int pw = open(POWER, O_WRONLY);
        if (pw < 0) { perror(POWER " open (child)"); _exit(1); }
        ssize_t w = write(pw, "1", 1);
        close(pw);
        _exit(w == 1 ? 0 : 1);
    }

    int status = 0, child_done = 0;
    while (!child_done) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(drv, &rfds);
        struct timeval tv = { 0, 50 * 1000 };
        int r = select(drv + 1, &rfds, NULL, NULL, &tv);
        if (r > 0 && FD_ISSET(drv, &rfds)) {
            char q[256];
            ssize_t n = read(drv, q, sizeof(q) - 1);
            if (n > 0) {
                q[n] = '\0';
                printf("driver asks: %s\n", q);
                if (write(drv, "ok", 2) != 2) perror("write ok");
            } else if (n == 0) {
                /* driver closed its side */
            }
        }
        pid_t d = waitpid(pid, &status, WNOHANG);
        if (d == pid || d < 0) child_done = 1;
    }

    /* Best-effort: answer any final question still pending. */
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(drv, &rfds);
    struct timeval tv0 = { 0, 0 };
    if (select(drv + 1, &rfds, NULL, NULL, &tv0) > 0 && FD_ISSET(drv, &rfds)) {
        char q[256];
        ssize_t n = read(drv, q, sizeof(q) - 1);
        if (n > 0) { q[n] = '\0'; printf("final question: %s\n", q); (void)!write(drv, "ok", 2); }
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        printf("radio powered on\n");
        return 0;
    }
    fprintf(stderr, "power-on write failed (status=%d)\n", status);
    return -1;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("wifi_power: MediaTek gen4m bring-up\n");

    if (start_drivers() < 0) return 1;

    int cal = open(CALIB, O_WRONLY);
    if (cal >= 0) {
        if (write(cal, "1", 1) != 1) { /* ignore */ }
        close(cal);
        printf("calibration: driver will restore saved settings\n");
    } else {
        fprintf(stderr, "note: %s unavailable -> full calibration each power-on\n", CALIB);
    }

    int drv = configure();
    if (drv < 0) return 1;

    int rc = power_on(drv);
    close(drv);

    coldplug();
    for (int i = 0; i < 30; i++) {
        if (path_exists("/sys/class/net/wlan0")) {
            printf("SUCCESS: wlan0 is present\n");
            return 0;
        }
        usleep(100 * 1000);
    }
    fprintf(stderr, "WARNING: finished but wlan0 not found in /sys/class/net\n");
    return rc;
}