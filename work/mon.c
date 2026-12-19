/* mon.c — Rabbit R1 base debug monitor (v4.9).
 *
 * Two modes, both one-shot (no residency — the button watcher is btnw):
 *
 *   mon fast    the 5 Hz path: reads everything the debug screen shows that
 *               is cheap to read — mic (from the file the slow tier wrote),
 *               accelerometer/gyroscope (latest hub records; the sensors are
 *               switched on once and left to the hub's 20 ms stream),
 *               battery/charger, memory, CPU% (delta vs /tmp/mon.cpu), load,
 *               CPU temperature, uptime, /data mount, dropbear, tailscale0 —
 *               all pre-formatted as ONE space-separated line for the
 *               poller's `set --`. No subshells, no awk: two process spawns
 *               per screen cycle (mon + splash) instead of ~15.
 *
 *   mon mic     the slow tier (~1 Hz, run in the background by the poller):
 *               one mic peak measurement (48 kHz mono S16 from pcmC0D1c,
 *               r1metal's verified control sequence), prints "N"|"busy"|"err".
 *               A measurement physically takes ~300 ms, so the mic cannot run
 *               at 5 Hz; 1 Hz is plenty for a level display.
 *
 * Field order (mon fast), 18 tokens:
 *   mic acc gyro bat batV batmA batSt batC chg mem memt cpu ld tp up stor ssh ts
 * acc/gyro are "x:y:z" (mm/s² / raw hub words) or "--"; cpu/tp may be "--".
 *
 * Sensor note: the hub streams at 20 ms once batched+activated (r1metal's
 * protocol); we drain the queue each cycle and keep the newest data record
 * (action byte 0). At rest the gyro emits zero-marker records (action 4) ->
 * "--", which is honest. The sensors stay on until reboot (/tmp/mon.sensor
 * flag); the hub's own polling threads kept the accelerometer on anyway.
 *
 * The mic sequence and capture params are r1metal's on-hardware-verified
 * ones (card.rs:20-27, pcm.rs, input/hub.rs, inventory §2). ALSA ioctl
 * structs are ported from their repr(C) definitions and pinned with
 * _Static_assert against the sizes their tests assert.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>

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

/* ---------- sensor hub: accelerometer + gyroscope (r1metal hub.rs) --------
 * Protocol: write "0,0,<period_ns>,0" to <dev>/batch, "1" to <dev>/active;
 * the hub then streams 36-byte records: i64 timestamp, byte 9 = action
 * (0 = data), i32 LE x/y/z at 12/16/20. We switch the sensors on once (the
 * poller's first fast cycle; a /tmp flag marks it) and drain the queue every
 * cycle, keeping the newest data record. */
#define REC_BYTES 36
#define REC_ACT   9
#define REC_WORDS 12
#define HUB_PERIOD "0,0,20000000,0"          /* handle 0, latency 0, 20 ms, 0 */

static void sys_write_str(const char *path, const char *s) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fputs(s, fp);
    fclose(fp);
}

/* Newest data record in the queue, or -1 when none arrived. */
static int sensor_drain_latest(const char *node, int xyz[3]) {
    int fd = open(node, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    int got = -1;
    unsigned char rec[REC_BYTES];
    for (int i = 0; i < 64; i++) {
        if (read(fd, rec, REC_BYTES) != REC_BYTES) break;
        if (rec[REC_ACT] == 0) {
            memcpy(&xyz[0], rec + REC_WORDS,      4);
            memcpy(&xyz[1], rec + REC_WORDS + 4,  4);
            memcpy(&xyz[2], rec + REC_WORDS + 8,  4);
            got = 0;
        }
    }
    close(fd);
    return got;
}

static int read_first_int(const char *path, long long *out) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = fscanf(f, "%lld", out) == 1;
    fclose(f);
    return ok;
}

/* ---------- the 5 Hz telemetry line ---------- */
static void do_fast(void) {
    char mic[16] = "--",  acc[32] = "--",  gyro[32] = "--";
    char bat[8]  = "--",  batv[12] = "--", batma[12] = "--";
    char batst[16] = "?", batc[8]  = "--", chg[12]   = "off";
    char mem[8]  = "--",  memt[8]  = "--", cpu[4]    = "--";
    char ld[12]  = "--",  tp[8]    = "--", up[12]    = "--";
    char stor[8] = "MISSING", ssh[5] = "DOWN", ts[5] = "down";
    FILE *f;
    char line[160];
    long long v;

    /* mic: the slow tier's latest result */
    f = fopen("/tmp/mon.mic", "r");
    if (f) { if (fgets(mic, sizeof mic, f)) mic[strcspn(mic, "\r\n")] = 0; fclose(f); }

    /* sensors: on once, then drain the hub's 20 ms stream */
    if (access("/tmp/mon.sensor", F_OK) != 0) {
        sys_write_str("/sys/class/sensor/m_acc_misc/accbatch",  HUB_PERIOD);
        sys_write_str("/sys/class/sensor/m_acc_misc/accactive", "1");
        sys_write_str("/sys/class/sensor/m_gyro_misc/gyrobatch",  HUB_PERIOD);
        sys_write_str("/sys/class/sensor/m_gyro_misc/gyroactive", "1");
        f = fopen("/tmp/mon.sensor", "w");
        if (f) fclose(f);
    }
    int axyz[3], gxyz[3];
    if (sensor_drain_latest("/dev/m_acc_misc", axyz) == 0)
        snprintf(acc, sizeof acc, "%d:%d:%d", axyz[0], axyz[1], axyz[2]);
    if (sensor_drain_latest("/dev/m_gyro_misc", gxyz) == 0)
        snprintf(gyro, sizeof gyro, "%d:%d:%d", gxyz[0], gxyz[1], gxyz[2]);

    /* battery + charger */
    if (read_first_int("/sys/class/power_supply/battery/capacity", &v))
        snprintf(bat, sizeof bat, "%lld%%", v);
    if (read_first_int("/sys/class/power_supply/battery/voltage_now", &v))
        snprintf(batv, sizeof batv, "%.2fV", v / 1000000.0);
    if (read_first_int("/sys/class/power_supply/battery/current_now", &v))
        snprintf(batma, sizeof batma, "%+.0fmA", v / 1000.0);
    f = fopen("/sys/class/power_supply/battery/status", "r");
    if (f) {
        if (fgets(batst, sizeof batst, f)) {
            batst[strcspn(batst, "\r\n")] = 0;
            if (!strcmp(batst, "Charging"))         strcpy(batst, "Chg");
            else if (!strcmp(batst, "Discharging")) strcpy(batst, "Dis");
            else if (!strcmp(batst, "Full"))        strcpy(batst, "Full");
            else if (!strcmp(batst, "Not charging")) strcpy(batst, "NChg");
            else if (!batst[0])                     strcpy(batst, "?");
        }
        fclose(f);
    }
    if (read_first_int("/sys/class/power_supply/battery/temperature", &v))
        snprintf(batc, sizeof batc, "%lldC", v);
    if (read_first_int("/sys/class/power_supply/mt6370_pmu_charger/online", &v) && v == 1) {
        f = fopen("/sys/class/power_supply/mt6370_pmu_charger/type", "r");
        if (f) { if (fgets(chg, sizeof chg, f)) chg[strcspn(chg, "\r\n")] = 0;
                 else strcpy(chg, "on"); fclose(f); }
        else strcpy(chg, "on");
    }

    /* memory */
    f = fopen("/proc/meminfo", "r");
    while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "MemAvailable:", 13)) {
            long long kb; if (sscanf(line + 13, "%lld", &kb) == 1)
                snprintf(mem, sizeof mem, "%.1f", kb / 1048576.0);
        } else if (!strncmp(line, "MemTotal:", 9)) {
            long long kb; if (sscanf(line + 9, "%lld", &kb) == 1)
                snprintf(memt, sizeof memt, "%.1f", kb / 1048576.0);
        }
    }
    if (f) fclose(f);

    /* cpu%: delta vs the previous cycle (/tmp/mon.cpu) */
    {
        long long pi = 0, pt = 0;
        f = fopen("/tmp/mon.cpu", "r");
        if (f) { if (fscanf(f, "%lld %lld", &pi, &pt) != 2) pi = pt = 0; fclose(f); }
        long long idle = -1, tot = -1;
        f = fopen("/proc/stat", "r");
        if (f && fgets(line, sizeof line, f)) {
            long long u, n, s, i, io, irq, sq, stl;
            int nf = sscanf(line + 3, "%lld %lld %lld %lld %lld %lld %lld %lld",
                            &u, &n, &s, &i, &io, &irq, &sq, &stl);
            if (nf >= 4) {
                idle = i + (nf >= 5 ? io : 0);
                tot  = u + n + s + idle               /* idle already holds i+io —
                      * do NOT add i again (double-count inflates tot by idle
                      * and makes cpu% read ~2x busy on an idle device) */
                       + (nf >= 6 ? irq : 0) + (nf >= 7 ? sq : 0)
                       + (nf >= 8 ? stl : 0);
                if (pt > 0 && tot >= pt && idle >= pi) {
                    long long d = tot - pt, di = idle - pi;
                    if (d > 0) snprintf(cpu, sizeof cpu, "%d", (int)((d - di) * 100 / d));
                }
            }
        }
        if (f) fclose(f);                     /* single close of /proc/stat */
        if (idle >= 0) {                      /* delta state for next cycle */
            f = fopen("/tmp/mon.cpu", "w");
            if (f) { fprintf(f, "%lld %lld\n", idle, tot); fclose(f); }
        }
    }

    /* load average */
    f = fopen("/proc/loadavg", "r");
    if (f) { if (fgets(line, sizeof line, f)) sscanf(line, "%11s", ld); fclose(f); }

    /* CPU temperature (zone found by type name) */
    for (int z = 0; z < 32; z++) {
        char p[80], ty[32];
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", z);
        f = fopen(p, "r");
        if (!f) continue;
        int ok = 0;
        if (fgets(ty, sizeof ty, f)) { ty[strcspn(ty, "\r\n")] = 0; ok = !strcmp(ty, "mtktscpu"); }
        fclose(f);
        if (ok) {
            snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", z);
            f = fopen(p, "r");
            if (f) { long long t; if (fscanf(f, "%lld", &t) == 1)
                         snprintf(tp, sizeof tp, "%.1f", t / 1000.0); fclose(f); }
            break;
        }
    }

    /* uptime */
    f = fopen("/proc/uptime", "r");
    if (f) { double s; if (fscanf(f, "%lf", &s) == 1)
                 snprintf(up, sizeof up, "%d:%02d", (int)s / 3600, ((int)s % 3600) / 60);
             fclose(f); }

    /* /data mounted? */
    f = fopen("/proc/mounts", "r");
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, " /data ")) { strcpy(stor, "ok"); break; }
    if (f) fclose(f);

    /* dropbear alive? */
    DIR *dp = opendir("/proc");
    struct dirent *de;
    while (dp && (de = readdir(dp))) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char p[64], cm[32];
        snprintf(p, sizeof p, "/proc/%s/comm", de->d_name);
        f = fopen(p, "r");
        if (!f) continue;
        if (fgets(cm, sizeof cm, f)) {
            cm[strcspn(cm, "\r\n")] = 0;
            if (!strcmp(cm, "dropbear")) strcpy(ssh, "up");
        }
        fclose(f);
    }
    if (dp) closedir(dp);

    /* tailscale0 address AND an underlay default route? (v4.14 honest line:
       tailscale0 keeps its IPv4 when the underlay dies — that used to read
       "up"; nuri = has an address but no default route, down = no address) */
    struct ifaddrs *ifa = NULL, *cur;
    int ts_ip = 0, underlay = 0;
    if (getifaddrs(&ifa) == 0) {
        for (cur = ifa; cur; cur = cur->ifa_next)
            if (cur->ifa_addr && cur->ifa_addr->sa_family == AF_INET &&
                cur->ifa_name && !strcmp(cur->ifa_name, "tailscale0")) {
                ts_ip = 1;
                break;
            }
        freeifaddrs(ifa);
    }
    {
        char rl[256];
        f = fopen("/proc/net/route", "r");
        if (f) {
            if (fgets(rl, sizeof rl, f)) { } /* header */
            while (fgets(rl, sizeof rl, f)) {
                char ifn[32], dst[16];
                if (sscanf(rl, "%31s %15s", ifn, dst) == 2 &&
                    !strcmp(dst, "00000000") && strcmp(ifn, "tailscale0")) {
                    underlay = 1;
                    break;
                }
            }
            fclose(f);
        }
    }
    if (ts_ip && underlay)   strcpy(ts, "up");
    else if (ts_ip)          strcpy(ts, "nuri");
    else                     strcpy(ts, "down");

    printf("%s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s\n",
           mic, acc, gyro, bat, batv, batma, batst, batc, chg,
           mem, memt, cpu, ld, tp, up, stor, ssh, ts);
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "mic")) {
        int peak = 0;
        int r = mic_peak(&peak);
        if (r == 0)       printf("%d\n", peak);
        else if (r == -2) printf("busy\n");
        else              printf("err\n");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "fast")) {
        do_fast();
        return 0;
    }
    fprintf(stderr, "usage: mon fast | mon mic\n");
    return 0;
}