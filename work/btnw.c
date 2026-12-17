/* btnw.c — Rabbit R1 resident button watcher (v4.12).
 *
 * Holds the evdev fds open forever, so the kernel buffers every input event
 * and no press is ever dropped (the old one-shot design lost presses that
 * landed between samples). On each counted KEY_POWER press it fires a
 * vibration pulse and publishes state for the debug screen:
 *
 *   /tmp/btn.state  =  "<count> <held|up> <wheel>"   (atomic tmp+rename)
 *
 * v4.12: also watches the touch panel (mtk-tpd) and stamps /tmp/input.act
 * (CLOCK_MONOTONIC seconds, atomic) on ANY event from ANY input device —
 * the poller's screen power policy (dim/blank on idle) reads it as the
 * last-user-activity timestamp. Buttons/wheel keep their own counting below;
 * touch only counts as activity. A restart re-stamps activity (screen wakes).
 *
 * The two duplicate KEY_POWER reporters (mtk-kpd, mtk-pmic-keys) are deduped
 * with a 100 ms window. Wheel = KEY_UP/KEY_DOWN press edges (och1970),
 * accumulated signed. A restart continues from the published state.
 *
 * Started by the init debug-screen poller and restarted if it dies (the poller
 * checks pidof btnw every ~5 s). When the r1walkie appliance arrives, the
 * appliance's own input handling replaces this.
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
#include <time.h>
#include <sys/ioctl.h>
#include <linux/input.h>

#define STATE_PATH   "/tmp/btn.state"
#define ACT_PATH     "/tmp/input.act"
#define VIB_BRIGHT   "/sys/class/leds/vibrator/brightness"
#define VIB_DURATION "/sys/class/leds/vibrator/duration"
#define VIB_ACTIVATE "/sys/class/leds/vibrator/activate"
#define PRESS_DEDUP_MS 100
#define VIB_LEVEL 200
#define VIB_MS    120

#define KEYBITS ((int)(sizeof(unsigned long) * 8))
static int key_down(const unsigned long *bits, int key) {
    return (int)((bits[key / KEYBITS] >> (key % KEYBITS)) & 1UL);
}

static int btn_fds[4], n_btn = 0;
static int wheel_fd = -1;
static int touch_fd = -1;

static void scan_input(void) {
    for (int i = 0; i < 8 && (n_btn < 4 || wheel_fd < 0 || touch_fd < 0); i++) {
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
        } else if (strstr(name, "tpd")) {
            if (touch_fd < 0) touch_fd = fd; else close(fd);
        } else {
            close(fd);
        }
    }
}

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
    vib_write(VIB_BRIGHT, b);
    vib_write(VIB_DURATION, d);
    vib_write(VIB_ACTIVATE, "1");
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* last-user-activity stamp for the screen power policy: monotonic seconds,
 * written atomically so the poller never sees a torn value */
static void note_activity(void) {
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s.tmp", ACT_PATH);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "%ld\n", (long)now_ms() / 1000L);
    fclose(fp);
    rename(tmp, ACT_PATH);
}

static void write_state(int count, int held, int wheel) {
    char tmp[64], val[64];
    snprintf(val, sizeof val, "%d %s %d\n", count, held ? "down" : "up", wheel);
    snprintf(tmp, sizeof tmp, "%s.tmp", STATE_PATH);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fputs(val, fp);
    fclose(fp);
    rename(tmp, STATE_PATH);
}

static void read_state(int *count, int *wheel) {
    FILE *fp = fopen(STATE_PATH, "r");
    if (!fp) return;
    char held[16] = "up";
    if (fscanf(fp, "%d %15s %d", count, held, wheel) == 3) {
        /* continue from the previous run's counters */
    }
    fclose(fp);
}

int main(void) {
    scan_input();
    int nf = n_btn + (wheel_fd >= 0 ? 1 : 0) + (touch_fd >= 0 ? 1 : 0);
    if (nf == 0) {
        fprintf(stderr, "btnw: no input devices found\n");
        return 1;                       /* the poller's liveness check retries */
    }
    struct pollfd pfd[8];
    int np = 0;
    for (int i = 0; i < n_btn; i++) { pfd[np].fd = btn_fds[i]; pfd[np].events = POLLIN; np++; }
    if (wheel_fd >= 0) { pfd[np].fd = wheel_fd; pfd[np].events = POLLIN; np++; }
    if (touch_fd >= 0) { pfd[np].fd = touch_fd; pfd[np].events = POLLIN; np++; }
    nf = np;

    int count = 0, wheel = 0, held = 0;
    read_state(&count, &wheel);         /* restarts continue the counters */
    write_state(count, held, wheel);
    note_activity();                    /* startup = activity (screen stays awake) */

    long last_press = -1000;
    unsigned long keys[64];
    for (;;) {
        int pr = poll(pfd, nf, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int touched = 0;
        for (int i = 0; i < nf; i++) {
            if (!(pfd[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(pfd[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                touched = 1;
                note_activity();        /* any event on any device = user activity */
                if (ev.type != EV_KEY) continue;
                if (ev.value == 1) {                       /* press */
                    if (ev.code == KEY_POWER) {
                        long t = now_ms();
                        if (t - last_press > PRESS_DEDUP_MS) {
                            last_press = t;
                            count++;
                            vibrate(VIB_LEVEL, VIB_MS);
                        }
                    } else if (ev.code == KEY_UP)   wheel++;
                    else if (ev.code == KEY_DOWN)   wheel--;
                } else if (ev.value == 0 && ev.code == KEY_POWER) {
                    /* release: held state re-checked via EVIOCGKEY below */
                }
            }
        }
        if (touched) {
            held = 0;
            for (int i = 0; i < n_btn; i++) {
                memset(keys, 0, sizeof keys);
                if (ioctl(btn_fds[i], EVIOCGKEY(sizeof keys), keys) == 0 &&
                    key_down(keys, KEY_POWER)) held = 1;
            }
            write_state(count, held, wheel);
        }
    }
    return 0;
}