/* btnw.c — Rabbit R1 resident button watcher (v4.13).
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
 * v4.13: vibration is suppressed while /tmp/reserve exists (reserve power mode —
 * the poller raises it below the battery threshold, where the degraded pack cannot
 * supply the motor's transient current). Buttons/wheel/touch still count and wake;
 * only the vibration pulse is gated.
 *
 * v4.14 (board b17): shutdown gesture — 5 deduped KEY_POWER presses within a
 * 3 s window power the device off cleanly (kmsg evidence, sync, RB_POWER_OFF).
 * The R1 has no other software path to "off"; the PMIC long-press is the
 * hardware fallback. See do_shutdown().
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
#include <sys/syscall.h>
#include <linux/input.h>
#include <linux/reboot.h>

#ifndef RB_POWER_OFF
#define RB_POWER_OFF LINUX_REBOOT_CMD_POWER_OFF
#endif

#define STATE_PATH   "/tmp/btn.state"
#define ACT_PATH     "/tmp/input.act"
#define VIB_BRIGHT   "/sys/class/leds/vibrator/brightness"
#define VIB_DURATION "/sys/class/leds/vibrator/duration"
#define VIB_ACTIVATE "/sys/class/leds/vibrator/activate"
#define PRESS_DEDUP_MS 100
#define VIB_LEVEL 200
#define VIB_MS    120
#define RESERVE_FLAG "/tmp/reserve"
#define SHUTDOWN_CLICKS    5
#define SHUTDOWN_WINDOW_MS 3000L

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

/* reserve power mode (v4.13): the poller creates /tmp/reserve below the battery
 * threshold; while it exists the vibration motor stays off (one of the transient
 * loads the degraded pack cannot supply). Presses still count and wake. */
static int in_reserve(void) {
    return access(RESERVE_FLAG, F_OK) == 0;
}

/* b17 shutdown gesture: deliberate 5-clicks-in-3-seconds -> clean power off.
 * Feedback + evidence first (the vibration is reserve-gated like every other
 * pulse), then sync() and RB_POWER_OFF via raw syscall (libc-independent).
 * If the kernel refuses POWER_OFF we try poweroff -f and then give up —
 * never reboot, never loop; the poller keeps btnw alive regardless. */
static void do_shutdown(void) {
    if (!in_reserve()) vibrate(255, 300);
    usleep(250 * 1000);                       /* let the pulse get going */
    FILE *km = fopen("/dev/kmsg", "w");
    if (km) {
        fputs("btnw: shutdown gesture (5 clicks / 3 s) - powering off\n", km);
        fclose(km);
    }
    sync();
    long rc = syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                      RB_POWER_OFF, NULL);
    if (rc != 0) {
        FILE *k2 = fopen("/dev/kmsg", "w");
        if (k2) { fprintf(k2, "btnw: RB_POWER_OFF refused rc=%ld - poweroff -f\n", rc); fclose(k2); }
        system("poweroff -f >/dev/null 2>&1");
    }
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
    long press_hist[SHUTDOWN_CLICKS];         /* shutdown gesture ring (b17) */
    long press_n = 0;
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
                            if (!in_reserve()) vibrate(VIB_LEVEL, VIB_MS);
                            /* b17 shutdown gesture: 5 presses within 3 s */
                            press_hist[press_n % SHUTDOWN_CLICKS] = t;
                            press_n++;
                            if (press_n >= SHUTDOWN_CLICKS &&
                                t - press_hist[(press_n - SHUTDOWN_CLICKS) % SHUTDOWN_CLICKS]
                                    <= SHUTDOWN_WINDOW_MS) {
                                do_shutdown();
                            }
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