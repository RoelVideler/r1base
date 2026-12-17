/* mon.c — Rabbit R1 base debug monitor (v4.7).
 *
 * One-shot: sample the mic, read button/wheel state, print key=value lines,
 * exit. Called every ~2 s by the init status poller; no residency.
 *
 * Output:
 *   mic <peak|busy|err>    peak |sample| (0..32767) over ~85 ms of 48 kHz
 *                          mono S16 from pcmC0D1c; the mic path is switched
 *                          ON only for the measurement and OFF again after.
 *   btn <down|up>          KEY_POWER held right now (EVIOCGKEY; the two
 *                          duplicate reporters mtk-kpd + mtk-pmic-keys merged)
 *   wheel <+n|-n|0>        KEY_UP/KEY_DOWN press edges seen in this window
 *                          (och1970); the poller accumulates them.
 *
 * The mic control sequence and capture parameters are r1metal's
 * on-hardware-verified ones (funcore card.rs:20-27, impshell pcm.rs,
 * inventory §2). The ALSA ioctl structs are ported from their repr(C)
 * definitions and pinned with _Static_assert against the sizes their unit
 * tests assert, so an ABI mismatch fails the build, not the device.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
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
    int pr = poll(&pfd, 1, RD_MS);
    if (pr <= 0) return -1;                 /* timeout or error */
    ssize_t got = read(fd, buf, PERIOD * 2);
    return got > 0 ? (int)got : -1;
}

/* Returns 0 and sets *peak_out, or a negative error code. */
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

int main(void) {
    int peak = 0;
    int micr = mic_peak(&peak);

    scan_input();
    int down = 0;
    unsigned long keys[64];                  /* 256 B on arm32 > KEY_MAX */
    for (int i = 0; i < n_btn; i++) {
        memset(keys, 0, sizeof keys);
        if (ioctl(btn_fds[i], EVIOCGKEY(sizeof keys), keys) == 0 &&
            key_down(keys, KEY_POWER)) down = 1;
    }
    int wheel = 0;
    if (wheel_fd >= 0) {
        struct input_event ev;
        for (int k = 0; k < 32; k++) {
            if (read(wheel_fd, &ev, sizeof ev) != (ssize_t)sizeof ev) break;
            if (ev.type == EV_KEY && ev.value == 1) {
                if (ev.code == KEY_UP)        wheel++;
                else if (ev.code == KEY_DOWN) wheel--;
            }
        }
    }
    for (int i = 0; i < n_btn; i++) close(btn_fds[i]);
    if (wheel_fd >= 0) close(wheel_fd);

    if (micr == 0)       printf("mic %d\n", peak);
    else if (micr == -2) printf("mic busy\n");
    else                 printf("mic err\n");
    printf("btn %s\n", down ? "down" : "up");
    printf("wheel %+d\n", wheel);
    return 0;
}