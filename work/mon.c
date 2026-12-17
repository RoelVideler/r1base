/* mon.c — Rabbit R1 base debug monitor (v4.8).
 *
 * One-shot sampler for the debug screen: mic peak, accelerometer, gyroscope,
 * button presses + held state, wheel edges. Prints key-value lines, exits.
 * Called every ~2 s by the init status poller; no residency.
 *
 * Usage:  mon [watch_ms] [vib_ms] [vib_level]
 *   watch_ms   how long (after the measurements) to watch the input devices
 *              for button/wheel edges (default 0 = peek-only behaviour)
 *   vib_ms     vibration pulse length on a button press, ms (default 120)
 *   vib_level  vibration brightness 0..255 (default 200)
 *
 * Output lines:
 *   mic <peak|busy|err>     peak |sample| over ~85 ms, 48 kHz mono S16 from
 *                           pcmC0D1c; mic path ON only for the measurement
 *   acc <x> <y> <z>         accelerometer, mm/s² (r1metal's hub protocol:
 *                           accbatch + accactive, 36-byte records; sensor
 *                           switched OFF again before we exit)
 *   gyro <x> <y> <z>        gyroscope, raw hub words (same protocol)
 *   btnpress <n>            KEY_POWER press edges seen this run (duplicate
 *                           reporters mtk-kpd + mtk-pmic-keys deduped, 100 ms)
 *   btn <down|up>           KEY_POWER held RIGHT NOW (EVIOCGKEY at exit)
 *   wheel <±n>              KEY_UP/KEY_DOWN press edges this run (och1970)
 *
 * Button reliability: the evdev fds are opened FIRST and held for the whole
 * run (~1.9 s of a ~2.1 s cycle), so the kernel buffers presses even while we
 * measure; the watch phase then drains and polls them. A counted press also
 * fires a vibration pulse (LED-class vibrator: brightness = level, duration).
 *
 * Mic sequence + capture params and the sensor-hub protocol are r1metal's
 * on-hardware-verified ones (card.rs:20-27, pcm.rs, input/hub.rs, tilt.rs,
 * inventory §2). ALSA ioctl structs are ported from their repr(C) definitions
 * and pinned with _Static_assert against the sizes their tests assert.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <linux/input.h>

/* ---------- ALSA control interface (mixer.rs port) ---------- */
#define NAME_BYTES 44
typedef struct {
    unsigned int  number;
    int           interface;
    unsigned int  device, subdevice;
    unsigned char name[NAME_BYTES];
    unsigned int  index;
} ctl_id;                                     /* 64 B */

typedef struct {
    unsigned int  offset, space, used, count;
    ctl_id       *ids;
    unsigned char reserved[50];
} ctl_list;                                   /* 80 B */

typedef struct {
    ctl_id        id;
    int           kind;
    unsigned int  access, count;
    int           owner;
    unsigned char value[128];
    unsigned short dimensions[4];
    unsigned char reserved[56];
} ctl_info;                                   /* 272 B */

typedef struct {
    ctl_id        id;
    unsigned int  indirect;
    long long     values[128];
    long long     stamp[2];
    unsigned char reserved[112];
} ctl_value;                                  /* 1224 B */

_Static_assert(sizeof(ctl_id)   == 64,   "ctl_id");
_Static_assert(sizeof(ctl_list) == 80,   "ctl_list");
_Static_assert(sizeof(ctl_info) == 272,  "ctl_info");
_Static_assert(sizeof(ctl_value) == 1224, "ctl_value");

#define CTL_LIST  _IOWR('U', 0x10, ctl_list)
#define CTL_INFO  _IOWR('U', 0x11, ctl_info)
#define CTL_WRITE _IOWR('U', 0x13, ctl_value)
_Static_assert(CTL_LIST  == 0xC0505510, "CTL_LIST");
_Static_assert(CTL_INFO  == 0xC1105511, "CTL_INFO");
_Static_assert(CTL_WRITE == 0xC4C85513, "CTL_WRITE");

#define ENUMERATED 3

static int ctl_fd = -1;
static ctl_id ids[512];
static int n_ids = 0;

static int ctl_open(void) {
    ctl_fd = open("/dev/snd/controlC0", O_RDWR);
    if (ctl_fd < 0) return -1;
    ctl_list l;
    memset(&l, 0, sizeof l);
    if (ioctl(ctl_fd, CTL_LIST, &l) < 0) return -1;
    if (l.count > 512) l.count = 512;
    l.space = l.count;
    l.ids = ids;
    if (ioctl(ctl_fd, CTL_LIST, &l) < 0) return -1;
    n_ids = (int)l.used;
    return 0;
}

static void ctl_close(void) { if (ctl_fd >= 0) { close(ctl_fd); ctl_fd = -1; } }

static int find_ctl(const char *name) {
    for (int i = 0; i < n_ids; i++)
        if (!strncmp((char *)ids[i].name, name, NAME_BYTES)) return i;
    return -1;
}

/* Query one item of a control. The item number goes in value bytes 4..8; the
 * reply carries the item count at byte 0 (when querying item 0) and the item
 * name at bytes 8..72. (mixer.rs ITEM_AT / card.rs NAME_AT.) */
static int ctl_describe(int idx, unsigned int item, unsigned char *desc) {
    ctl_info in;
    memset(&in, 0, sizeof in);
    in.id = ids[idx];
    memcpy(&in.value[4], &item, 4);
    if (ioctl(ctl_fd, CTL_INFO, &in) < 0) return -1;
    memcpy(desc, in.value, 128);
    return in.kind;
}

static int ctl_set_enum(const char *ctrl, const char *want) {
    int idx = find_ctl(ctrl);
    if (idx < 0) return -1;
    unsigned char d[128];
    if (ctl_describe(idx, 0, d) != ENUMERATED) return -2;
    unsigned int count;
    memcpy(&count, d, 4);
    for (unsigned int it = 0; it < count && it < 64; it++) {
        if (ctl_describe(idx, it, d) != ENUMERATED) break;
        if (!strncmp((char *)&d[8], want, NAME_BYTES)) {
            ctl_value v;
            memset(&v, 0, sizeof v);
            v.id = ids[idx];
            v.values[0] = (long long)it;   /* 64-bit; upper half stays zeroed */
            return ioctl(ctl_fd, CTL_WRITE, &v) < 0 ? -3 : 0;
        }
    }
    return -4;
}

typedef struct { const char *ctrl, *value; } ctl_pair;

static const ctl_pair MIC_ON[] = {
    {"Audio_MIC1_Mode_Select",   "DCCMODE"},
    {"Audio_MicSource1_Setting", "ADC1"},
    {"Audio_PGA1_Setting",       "24Db"},
    {"Audio_ADC_1_Switch",       "On"},
    {"Audio_Preamp1_Switch",     "IN_ADC1"},
};
static const ctl_pair MIC_OFF[] = {
    {"Audio_Preamp1_Switch", "OPEN"},
    {"Audio_ADC_1_Switch",   "Off"},
};
#define N_ON  ((int)(sizeof MIC_ON  / sizeof MIC_ON[0]))
#define N_OFF ((int)(sizeof MIC_OFF / sizeof MIC_OFF[0]))

static void mic_set(const ctl_pair *seq, int n) {
    for (int i = 0; i < n; i++) ctl_set_enum(seq[i].ctrl, seq[i].value);
}

/* ---------- PCM capture (pcm.rs port): 48 kHz mono S16 ---------- */
typedef struct { unsigned int min, max, flags; } hw_interval;   /* 12 B */
typedef struct { unsigned int bits[8]; } hw_mask;               /* 32 B */
typedef struct {
    unsigned int      flags;
    hw_mask           masks[3];
    hw_mask           spare_masks[5];
    hw_interval       intervals[12];
    hw_interval       spare_intervals[9];
    unsigned int      rmask, cmask, info, significant_bits, rate_over, rate_under;
    unsigned long long fifo;
    unsigned char     reserved[64];
} hw_params;                                                    /* 608 B */

_Static_assert(sizeof(hw_params) == 608, "hw_params");
#define PCM_HW_PARAMS _IOWR('A', 0x11, hw_params)
_Static_assert(PCM_HW_PARAMS == 0xC2604111, "PCM_HW_PARAMS");
#define PCM_PREPARE _IO('A', 0x40)
#define PCM_START   _IO('A', 0x42)

#define INTEGER  0x4u
#define PERIOD   1024
#define NPERIODS 4          /* ~85 ms of measurement after the settle period */
#define RD_MS    600        /* per-read timeout so a silent mic can't hang us */

static int read_period(int fd, short *buf) {
    struct pollfd pfd = { fd, POLLIN, 0 };
    if (poll(&pfd, 1, RD_MS) <= 0) return -1;
    ssize_t got = read(fd, buf, PERIOD * 2);
    return got > 0 ? (int)got : -1;
}

static int mic_peak(int *peak_out) {
    if (ctl_open() < 0) return -1;
    mic_set(MIC_ON, N_ON);
    usleep(60000);                          /* DCCMODE settles in ~50 ms */

    int fd = open("/dev/snd/pcmC0D1c", O_RDWR);
    if (fd < 0) { mic_set(MIC_OFF, N_OFF); ctl_close(); return -2; }

    hw_params p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i < 12; i++) p.intervals[i].max = 0xFFFFFFFFu;
    p.rmask = 0xFFFFFFFFu;
    p.info  = 0xFFFFFFFFu;
    p.masks[0].bits[0] = 1u << 3;           /* ACCESS: RW_INTERLEAVED */
    p.masks[1].bits[0] = 1u << 2;           /* FORMAT: S16_LE */
    p.masks[2].bits[0] = 1u << 0;           /* SUBFORMAT: plain */
#define EXACT(v, x) do { p.intervals[v].min = p.intervals[v].max = (x); \
                         p.intervals[v].flags = INTEGER; } while (0)
    EXACT(0, 16);      /* sample bits */
    EXACT(1, 16);      /* frame bits */
    EXACT(2, 1);       /* channels: mono */
    EXACT(3, 48000);   /* rate */
    EXACT(5, PERIOD);  /* period size, frames */
    EXACT(7, 8);       /* periods */

    int rc = 0;
    short buf[PERIOD];
    if (ioctl(fd, PCM_HW_PARAMS, &p) < 0)      rc = -3;
    else if (ioctl(fd, PCM_PREPARE, 0) < 0)    rc = -4;
    else {
        ioctl(fd, PCM_START, 0);               /* best effort; capture also
                                                  auto-starts on first read */
        if (read_period(fd, buf) < 0) {        /* discard the settle period */
            rc = -6;
        } else {
            int peak = 0;
            for (int k = 0; k < NPERIODS; k++) {
                int got = read_period(fd, buf);
                if (got < 0) break;
                int ns = got / 2;
                for (int s = 0; s < ns; s++) {
                    int a = buf[s] < 0 ? -buf[s] : buf[s];
                    if (a > peak) peak = a;
                }
            }
            *peak_out = peak;
        }
    }
    close(fd);
    mic_set(MIC_OFF, N_OFF);
    ctl_close();
    return rc;
}

/* ---------- sensor hub: accelerometer + gyroscope (r1metal hub.rs/tilt.rs) --
 * Protocol: write "0,0,<period_ns>,0" to <dev>/batch, "1" to <dev>/active,
 * then read 36-byte records from the misc char device: i64 timestamp, byte 9
 * = record type (0 = data), i32 LE x/y/z at 12/16/20. Records survive across
 * off/on, so the queue is drained before switching on; we switch off again
 * before exiting (power). */
#define REC_BYTES 36
#define REC_ACT   9
#define REC_WORDS 12
#define HUB_PERIOD "0,0,20000000,0"          /* handle 0, latency 0, 20 ms, 0 */

typedef struct { const char *batch, *active, *node; } sensor_dev;

static const sensor_dev ACC  = { "/sys/class/sensor/m_acc_misc/accbatch",
                                 "/sys/class/sensor/m_acc_misc/accactive",
                                 "/dev/m_acc_misc" };
static const sensor_dev GYRO = { "/sys/class/sensor/m_gyro_misc/gyrobatch",
                                 "/sys/class/sensor/m_gyro_misc/gyroactive",
                                 "/dev/m_gyro_misc" };

static void sys_write_str(const char *path, const char *s) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fputs(s, fp);
    fclose(fp);
}

/* Returns 0 and fills xyz, or -1 when nothing readable arrived. */
static int sensor_sample(const sensor_dev *s, int xyz[3]) {
    int fd = open(s->node, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    char junk[REC_BYTES * 16];                       /* stale records: drop */
    while (read(fd, junk, sizeof junk) > 0) { /* keep draining until empty */ }
    sys_write_str(s->batch, HUB_PERIOD);
    sys_write_str(s->active, "1");
    int got = -1;
    for (int t = 0; t < 10 && got < 0; t++) {
        usleep(15000);
        unsigned char rec[REC_BYTES];
        if (read(fd, rec, REC_BYTES) == REC_BYTES && rec[REC_ACT] == 0) {
            memcpy(&xyz[0], rec + REC_WORDS,      4);
            memcpy(&xyz[1], rec + REC_WORDS + 4,  4);
            memcpy(&xyz[2], rec + REC_WORDS + 8,  4);
            got = 0;
        }
    }
    sys_write_str(s->active, "0");                   /* off — don't leave on */
    close(fd);
    return got;
}

/* ---------- vibrator (LED class: brightness = level, duration = ms) -------- */
static void vib_write(const char *path, const char *val) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fputs(val, fp);
    fclose(fp);
}
static void vibrate(int level, int ms) {
    char b[16], d[16];
    snprintf(b, sizeof b, "%d", level);
    snprintf(d, sizeof d, "%d", ms);
    vib_write("/sys/class/leds/vibrator/brightness", b);
    vib_write("/sys/class/leds/vibrator/duration", d);
    vib_write("/sys/class/leds/vibrator/activate", "1");
}

/* ---------- buttons + wheel (evdev) ---------- */
#define KEYBITS ((int)(sizeof(unsigned long) * 8))
static int key_down(const unsigned long *bits, int key) {
    return (int)((bits[key / KEYBITS] >> (key % KEYBITS)) & 1UL);
}

static int btn_fds[4], n_btn = 0;
static int wheel_fd = -1;

static void scan_input(void) {
    for (int i = 0; i < 8 && (n_btn < 4 || wheel_fd < 0); i++) {
        char path[32], name[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        memset(name, 0, sizeof name);
        if (ioctl(fd, EVIOCGNAME(sizeof name), name) < 0) { close(fd); continue; }
        if (strstr(name, "kpd") || strstr(name, "pmic-keys")) {
            if (n_btn < 4) btn_fds[n_btn++] = fd; else close(fd);
        } else if (strstr(name, "och1970")) {
            if (wheel_fd < 0) wheel_fd = fd; else close(fd);
        } else {
            close(fd);
        }
    }
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Drain + poll every input fd until `until_ms`. Press edges are counted (the
 * two KEY_POWER reporters are deduped with a 100 ms window) and each counted
 * press fires a vibration pulse. Wheel edges accumulate signed. */
static void watch_input(long until_ms, int vib_ms, int vib_level,
                        int *presses, int *wheel) {
    struct pollfd pfd[8];
    int nf = 0;
    for (int i = 0; i < n_btn; i++)  { pfd[nf].fd = btn_fds[i]; pfd[nf].events = POLLIN; nf++; }
    if (wheel_fd >= 0)               { pfd[nf].fd = wheel_fd;   pfd[nf].events = POLLIN; nf++; }
    long last_press = -1000;
    struct input_event ev;
    while (nf > 0) {
        long remain = until_ms - now_ms();
        if (remain <= 0) break;
        if (poll(pfd, nf, (int)remain) <= 0) break;
        for (int i = 0; i < nf; i++) {
            if (!(pfd[i].revents & POLLIN)) continue;
            while (read(pfd[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY || ev.value != 1) continue;   /* press only */
                if (pfd[i].fd == wheel_fd) {
                    if (ev.code == KEY_UP)        (*wheel)++;
                    else if (ev.code == KEY_DOWN) (*wheel)--;
                } else if (ev.code == KEY_POWER) {
                    long t = now_ms();
                    if (t - last_press > 100) {          /* duplicate reporters */
                        last_press = t;
                        (*presses)++;
                        if (vib_ms > 0) vibrate(vib_level, vib_ms);
                    }
                }
            }
        }
    }
}

int main(int argc, char **argv) {
    int watch_ms = argc >= 2 ? atoi(argv[1]) : 0;
    int vib_ms   = argc >= 3 ? atoi(argv[2]) : 120;
    int vib_lvl  = argc >= 4 ? atoi(argv[3]) : 200;

    /* Open the input devices FIRST: the kernel buffers their events for as
     * long as we hold the fds, so presses during the measurements below are
     * kept, not lost. */
    scan_input();

    int peak = 0;
    int micr = mic_peak(&peak);

    int axyz[3] = {0, 0, 0}, gxyz[3] = {0, 0, 0};
    int accr = sensor_sample(&ACC, axyz);
    int gyror = sensor_sample(&GYRO, gxyz);

    int presses = 0, wheel = 0;
    if (watch_ms > 0)
        watch_input(now_ms() + watch_ms, vib_ms, vib_lvl, &presses, &wheel);

    int down = 0;
    unsigned long keys[64];                  /* 256 B on arm32 > KEY_MAX */
    for (int i = 0; i < n_btn; i++) {
        memset(keys, 0, sizeof keys);
        if (ioctl(btn_fds[i], EVIOCGKEY(sizeof keys), keys) == 0 &&
            key_down(keys, KEY_POWER)) down = 1;
    }
    for (int i = 0; i < n_btn; i++) close(btn_fds[i]);
    if (wheel_fd >= 0) close(wheel_fd);

    if (micr == 0)       printf("mic %d\n", peak);
    else if (micr == -2) printf("mic busy\n");
    else                 printf("mic err\n");
    if (accr == 0)       printf("acc %d %d %d\n", axyz[0], axyz[1], axyz[2]);
    else                 printf("acc --\n");
    if (gyror == 0)      printf("gyro %d %d %d\n", gxyz[0], gxyz[1], gxyz[2]);
    else                 printf("gyro --\n");
    printf("btnpress %d\n", presses);
    printf("btn %s\n", down ? "down" : "up");
    printf("wheel %+d\n", wheel);
    return 0;
}