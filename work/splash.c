/*
 * splash.c — startup/debug screen for the Rabbit R1 base (r1base v4.8+).
 *
 * Draws a boot-status screen on the panel via fbdev (/dev/fb0) and updates it
 * as init.sh stages complete. Deliberately a stateless one-shot renderer:
 * every invocation draws the whole screen and exits; slot texts persist in
 * /tmp/splash.state. No resident process, no tear — the boot never waits on it.
 *
 * Modes:
 *   splash boot [version]   backlight on, reset slots, draw the initial screen
 *   splash slot N TEXT...   set slot N (0..11), redraw
 *   splash multi T0 T1 ...  set slots 0..N-1 and redraw in one go (the
 *                           debug-screen poller uses this, one redraw/cycle)
 *   splash off              panel powerdown (FBIOBLANK 4) + backlight off
 *   splash shot [file]      dump the DISPLAYED page as PPM (P6) — the screenshot
 *                           mechanism; writes to `file` or stdout
 *
 * Panel geometry — r1metal's proven mtkfb constants (their fb.rs unit tests):
 *   480x640, 32 bpp, channels R@0/G@8/B@16 (read from the kernel at runtime,
 *   not assumed), 3-page ring (yres_virtual 1920, line_length 1920). We draw
 *   page 0 and pan to it once; the ring is irrelevant for a static screen.
 *
 * Font — Spleen 12x24, PSF2, loaded at runtime from /etc/spleen-12x24.psfu:
 *
 *   Copyright (c) 2018-2026, Frederic Cambus
 *   All rights reserved.
 *
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions are met:
 *
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *
 *   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 *   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS
 *   BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 *   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 *   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 *   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *   POSSIBILITY OF SUCH DAMAGE.
 *
 *   PSF2 layout (same parse as r1metal's gfx/font.rs): u32-LE header words —
 *   [2]=header_size [3]=flags [4]=glyph count [5]=glyph_bytes [6]=height
 *   [7]=width; bitmaps are `height` rows of ceil(width/8) bytes, MSB-first
 *   per row (PSF2 standard). With the unicode-table flag (bit 0) the table
 *   after the bitmaps maps codepoints to glyphs (entries 0xFF-terminated,
 *   single chars before 0xFE); without it, glyph index == codepoint.
 *
 * Failure policy: any problem (no /dev/fb0, no font, bad geometry, ioctl
 * error) prints to stderr and exits 0. init.sh logs that to kmsg; the boot
 * never blocks or fails because of the screen.
 *
 * Build (aarch64 static, matches the distro rootfs ABI) — see build-splash.sh:
 *   docker run --rm --platform linux/arm64 -v "$PWD":/work -w /work alpine:latest \
 *     sh -c 'apk add --no-cache gcc musl-dev linux-headers && \
 *            gcc -static -no-pie -Os -Wall -s -o splash splash.c'
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#define FB_DEVICE    "/dev/fb0"
#define FONT_PATH    "/etc/spleen-12x24.psfu"
#define STATE_PATH   "/tmp/splash.state"
#define BL_PATH      "/sys/class/leds/lcd-backlight/brightness"
#define BL_MAX_PATH  "/sys/class/leds/lcd-backlight/max_brightness"

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOPAN_DISPLAY     0x4606
#define FBIOBLANK           0x4611
#define FB_BLANK_UNBLANK    0
#define FB_BLANK_POWERDOWN  4

#define NSLOTS    12
#define SLOT_MAX  38          /* chars; 12 px font on 480 px = 40 cols, keep margin */
#define TITLE     "RABBIT R1"

/* kernel fb ABI — identical layout to r1metal's fb.rs (size-asserted below,
 * against their unit-tested 160/80 values) */
struct fbbitfield { uint32_t offset, length, msb_right; };
struct fbvarinfo {
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
    uint32_t bits_per_pixel, grayscale;
    struct fbbitfield red, green, blue, transp;
    uint32_t nonstd, activate, height, width, accel_flags, pixclock;
    uint32_t left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len, sync, vmode, rotate, colorspace;
    uint32_t reserved[4];
};
struct fbfixinfo {
    uint8_t  id[16];
    unsigned long smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    unsigned long mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities;
    uint16_t reserved[2];
};
_Static_assert(sizeof(struct fbvarinfo) == 160, "fb_var_screeninfo layout");
_Static_assert(sizeof(struct fbfixinfo) == 80, "fb_fix_screeninfo layout");

/* PSF2 font */
struct font {
    const uint8_t *data;
    uint32_t header_size, flags, count, glyph_bytes, height, width, row_bytes;
    uint32_t map[128];        /* ascii -> glyph index; UINT32_MAX = unmapped */
};

/* colors, packed at runtime from the kernel's channel offsets */
static uint32_t C_BG, C_FG, C_ACCENT, C_DIM;
static uint32_t roff, goff, boff;
static inline uint32_t pack(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)r << roff) | ((uint32_t)g << goff) | ((uint32_t)b << boff);
}

static void die(const char *msg) { fprintf(stderr, "splash: %s\n", msg); }

/* ---------------------------------------------------------------- font ---- */
static int font_load(struct font *f, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return -1; }
    static uint8_t buf[128 * 1024];
    size_t n = fread(buf, 1, sizeof buf, fp);
    fclose(fp);
    if (n < 32) { die("font file too small"); return -1; }
    /* magic 0x72 0xB5 0x4A 0x86 ("psfu"), u32-LE header */
    if (!(buf[0] == 0x72 && buf[1] == 0xB5 && buf[2] == 0x4A && buf[3] == 0x86)) {
        die("font: not PSF2/psfu"); return -1;
    }
#define FWORD(i) (uint32_t)(buf[(i) * 4] | buf[(i) * 4 + 1] << 8 | \
                            buf[(i) * 4 + 2] << 16 | (uint32_t)buf[(i) * 4 + 3] << 24)
    f->header_size = FWORD(2); f->flags = FWORD(3); f->count = FWORD(4);
    f->glyph_bytes = FWORD(5); f->height = FWORD(6);  f->width = FWORD(7);
#undef FWORD
    if (f->width == 0 || f->width > 32 || f->height == 0 || f->height > 64 ||
        f->count == 0 || f->count > 65535) { die("font: bogus header"); return -1; }
    f->row_bytes = (f->width + 7) / 8;
    if (f->glyph_bytes < f->row_bytes * f->height) { die("font: short glyphs"); return -1; }
    size_t table_at = (size_t)f->header_size + (size_t)f->count * f->glyph_bytes;
    if (table_at > n) { die("font: truncated"); return -1; }
    f->data = buf;
    for (int i = 0; i < 128; i++) f->map[i] = UINT32_MAX;
    if (f->flags & 1) {
        /* unicode table: entries 0xFF-terminated; single chars before 0xFE */
        size_t pos = table_at, gi = 0;
        while (gi < f->count && pos < n) {
            size_t end = pos;
            while (end < n && buf[end] != 0xFF) end++;
            size_t sing = pos;
            while (sing < end && buf[sing] != 0xFE) sing++;
            for (size_t j = pos; j < sing; j++) {
                unsigned char c = buf[j];
                /* ASCII bytes never occur inside UTF-8 multibyte sequences */
                if (c < 128 && f->map[c] == UINT32_MAX) f->map[c] = (uint32_t)gi;
            }
            pos = end + 1; gi++;
        }
    } else {
        for (unsigned c = 0; c < 128 && c < f->count; c++) f->map[c] = c;
    }
    return 0;
}

static uint32_t font_glyph(const struct font *f, unsigned char c) {
    if (c < 128 && f->map[c] != UINT32_MAX) return f->map[c];
    if (f->map['?'] != UINT32_MAX) return f->map['?'];
    return UINT32_MAX;
}

/* ------------------------------------------------------------------ fb ---- */
struct fbdev {
    int fd;
    void *map;
    void *draw;        /* page being drawn into (fb_open: = map; render: ring page 1) */
    size_t len;
    uint32_t w, h, line_bytes;
    struct fbvarinfo var;
};

static int fb_open(struct fbdev *d) {
    memset(d, 0, sizeof *d);
    d->fd = open(FB_DEVICE, O_RDWR);
    if (d->fd < 0) { perror(FB_DEVICE); return -1; }
    if (ioctl(d->fd, FBIOGET_VSCREENINFO, &d->var) < 0) { perror("FBIOGET_VSCREENINFO"); close(d->fd); return -1; }
    struct fbfixinfo fix;
    if (ioctl(d->fd, FBIOGET_FSCREENINFO, &fix) < 0) { perror("FBIOGET_FSCREENINFO"); close(d->fd); return -1; }
    if (d->var.bits_per_pixel != 32) { die("fb: not 32bpp"); close(d->fd); return -1; }
    if (d->var.red.offset != 0 || d->var.green.offset != 8 || d->var.blue.offset != 16 ||
        d->var.red.length != 8 || d->var.green.length != 8 || d->var.blue.length != 8) {
        die("fb: unexpected channel layout"); close(d->fd); return -1;
    }
    roff = 0; goff = 8; boff = 16;
    d->w = d->var.xres; d->h = d->var.yres; d->line_bytes = fix.line_length;
    d->len = fix.smem_len;
    if (d->w == 0 || d->h == 0 || d->line_bytes == 0 || d->len < (size_t)d->line_bytes * d->h) {
        die("fb: bogus geometry"); close(d->fd); return -1;
    }
    d->map = mmap(NULL, d->len, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, 0);
    if (d->map == MAP_FAILED) { perror("mmap fb"); close(d->fd); return -1; }
    d->draw = d->map;
    return 0;
}
static void fb_close(struct fbdev *d) {
    if (d->map && d->map != MAP_FAILED) munmap(d->map, d->len);
    if (d->fd >= 0) close(d->fd);
}

/* ---------------------------------------------------------------- draw ---- */
static void px(struct fbdev *d, uint32_t x, uint32_t y, uint32_t c) {
    if (x >= d->w || y >= d->h) return;
    ((uint32_t *)d->draw)[(size_t)y * d->line_bytes / 4 + x] = c;
}
static void rect(struct fbdev *d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t yy = y; yy < y + h && yy < d->h; yy++)
        for (uint32_t xx = x; xx < x + w && xx < d->w; xx++) px(d, xx, yy, c);
}
static uint32_t text_width(const struct font *f, const char *s, uint32_t scale) {
    return (uint32_t)strlen(s) * f->width * scale;
}
static void text(struct fbdev *d, const struct font *f, uint32_t x, uint32_t y,
                 const char *s, uint32_t scale, uint32_t c) {
    for (; *s; s++) {
        uint32_t g = font_glyph(f, (unsigned char)*s);
        if (g != UINT32_MAX) {
            const uint8_t *gl = f->data + f->header_size + (size_t)g * f->glyph_bytes;
            for (uint32_t row = 0; row < f->height; row++)
                for (uint32_t bit = 0; bit < f->width; bit++)
                    if (gl[(size_t)row * f->row_bytes + bit / 8] & (0x80 >> (bit % 8)))
                        rect(d, x + bit * scale, y + row * scale, scale, scale, c);
        }
        x += f->width * scale;
    }
}
static void text_c(struct fbdev *d, const struct font *f, uint32_t y,
                   const char *s, uint32_t scale, uint32_t c) {
    text(d, f, (d->w - text_width(f, s, scale)) / 2, y, s, scale, c);
}

/* --------------------------------------------------------------- state ---- */
static void state_load(char out[NSLOTS + 1][SLOT_MAX + 1]) {
    for (int i = 0; i <= NSLOTS; i++) out[i][0] = 0;
    FILE *fp = fopen(STATE_PATH, "r");
    if (!fp) return;
    for (int i = 0; i <= NSLOTS; i++)
        if (fgets(out[i], SLOT_MAX + 1, fp)) out[i][strcspn(out[i], "\r\n")] = 0;
    fclose(fp);
}
static void state_save(const char in[NSLOTS + 1][SLOT_MAX + 1]) {
    FILE *fp = fopen(STATE_PATH, "w");
    if (!fp) return;
    for (int i = 0; i <= NSLOTS; i++) fprintf(fp, "%s\n", in[i]);
    fclose(fp);
}

/* --------------------------------------------------------------- render --- */
/* Returns 0 when the screen was drawn; -1 when fb/font are unavailable. The
 * CALLER decides how to treat that — init.sh logs it and carries on, so a
 * dark screen can never fail or block the boot. */
static int render(const char *version, const char slots[NSLOTS][SLOT_MAX + 1]) {
    struct fbdev d;
    if (fb_open(&d) < 0) return -1;
    struct font f;
    if (font_load(&f, FONT_PATH) < 0) { fb_close(&d); return -1; }

    C_BG = pack(0x0E, 0x11, 0x16); C_FG = pack(0xE8, 0xE6, 0xE1);
    C_ACCENT = pack(0xFF, 0x7A, 0x1A); C_DIM = pack(0x5A, 0x62, 0x6E);

    /* Draw to the ring's SECOND page and pan to it: at a 5 Hz refresh the
     * displayed page must never be cleared-then-redrawn (that would flash).
     * Fall back to page 0 when the ring has no spare page. */
    size_t page_bytes = (size_t)d.line_bytes * d.h;
    uint32_t pan_y = 0;
    if (d.len >= page_bytes * 2) {
        d.draw = (uint8_t *)d.map + page_bytes;
        pan_y = d.h;
    }
    uint32_t page = (uint32_t)page_bytes;                   /* one visible page */
    memset(d.draw, 0, page);
    /* paint background (pixel 0 would be transparent-black; fill explicitly) */
    uint32_t *p = (uint32_t *)d.draw;
    for (size_t i = 0; i < page / 4; i++) p[i] = C_BG;

    rect(&d, 0, 0, d.w, 8, C_ACCENT);                        /* top bar */
    rect(&d, 0, d.h - 8, d.w, 8, C_ACCENT);                  /* bottom bar */

    text_c(&d, &f, 56, TITLE, 2, C_FG);                      /* 24x48 title */
    if (version && version[0]) text_c(&d, &f, 124, version, 1, C_DIM);
    rect(&d, 40, 164, d.w - 80, 2, C_ACCENT);                /* divider */

    uint32_t y = 192;
    for (int i = 0; i < NSLOTS; i++) {
        const char *s = slots[i];
        if (s && s[0]) text(&d, &f, 48, y, s, 1, C_FG);
        else           text(&d, &f, 48, y, "...", 1, C_DIM);
        y += 34;
    }

    /* flip to the page we just drew */
    d.var.xoffset = 0; d.var.yoffset = pan_y;
    if (ioctl(d.fd, FBIOPAN_DISPLAY, &d.var) < 0) perror("splash: FBIOPAN_DISPLAY");
    fb_close(&d);
    return 0;
}

/* ------------------------------------------------------------ backlight --- */
static void backlight_write(const char *path, const char *val) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;                                          /* missing sysfs: ignore */
    fprintf(fp, "%s", val);
    fclose(fp);
}
static void backlight(int on) {
    if (on) {
        char buf[16] = "255";
        FILE *fp = fopen(BL_MAX_PATH, "r");
        if (fp) { if (fgets(buf, sizeof buf, fp)) buf[strcspn(buf, "\r\n")] = 0; fclose(fp); }
        backlight_write(BL_PATH, buf);
    } else {
        backlight_write(BL_PATH, "0");
    }
}

/* ---------------------------------------------------------------- main ---- */
int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "boot")) {
        char state[NSLOTS + 1][SLOT_MAX + 1];
        state_load(state);
        snprintf(state[0], SLOT_MAX + 1, "%s", argc >= 3 ? argv[2] : "r1base");
        for (int i = 1; i <= NSLOTS; i++) state[i][0] = 0;
        state_save(state);
        backlight(1);
        return render(state[0], (const char (*)[SLOT_MAX + 1])state + 1) == 0 ? 0 : 1;
    }
    if (argc >= 3 && !strcmp(argv[1], "slot")) {
        long n = strtol(argv[2], NULL, 10);
        if (n < 0 || n > NSLOTS - 1) { die("slot: index 0..11"); return 0; }
        char text_buf[SLOT_MAX + 1];
        text_buf[0] = 0;
        for (int i = 3; i < argc; i++) {                      /* join argv[3..] */
            size_t l = strlen(text_buf);
            strncat(text_buf, i > 3 ? " " : "", SLOT_MAX - l);
            strncat(text_buf, argv[i], SLOT_MAX - strlen(text_buf) - 1);
            if (strlen(text_buf) >= SLOT_MAX) break;
        }
        text_buf[SLOT_MAX] = 0;
        char state[NSLOTS + 1][SLOT_MAX + 1];
        state_load(state);
        snprintf(state[1 + n], SLOT_MAX + 1, "%s", text_buf);
        state_save(state);
        return render(state[0], (const char (*)[SLOT_MAX + 1])state + 1) == 0 ? 0 : 1;
    }
    if (argc >= 3 && !strcmp(argv[1], "multi")) {
        char state[NSLOTS + 1][SLOT_MAX + 1];
        state_load(state);
        int count = argc - 2;
        if (count > NSLOTS) count = NSLOTS;
        for (int i = 0; i < count; i++)
            snprintf(state[1 + i], SLOT_MAX + 1, "%s", argv[2 + i]);
        state_save(state);
        return render(state[0], (const char (*)[SLOT_MAX + 1])state + 1) == 0 ? 0 : 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        backlight(0);
        struct fbdev d;
        if (fb_open(&d) == 0) {
            ioctl(d.fd, FBIOBLANK, FB_BLANK_POWERDOWN);
            fb_close(&d);
        }
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "shot")) {
        struct fbdev d;
        if (fb_open(&d) < 0) return 1;
        struct fbvarinfo var;                       /* the page actually on screen */
        if (ioctl(d.fd, FBIOGET_VSCREENINFO, &var) < 0) { fb_close(&d); return 1; }
        size_t off = (size_t)var.yoffset * d.line_bytes;
        if (off + (size_t)d.line_bytes * d.h > d.len) off = 0;
        const uint8_t *base = (const uint8_t *)d.map + off;
        FILE *out = stdout;
        if (argc >= 3) {
            out = fopen(argv[2], "wb");
            if (!out) { perror(argv[2]); fb_close(&d); return 1; }
        }
        fprintf(out, "P6\n%u %u\n255\n", d.w, d.h);
        for (uint32_t y = 0; y < d.h; y++) {
            const uint32_t *row = (const uint32_t *)(base + (size_t)y * d.line_bytes);
            for (uint32_t x = 0; x < d.w; x++) {
                uint32_t p = row[x];                /* fb_open validated R0/G8/B16 */
                fputc(p & 0xFF, out); fputc((p >> 8) & 0xFF, out); fputc((p >> 16) & 0xFF, out);
            }
        }
        if (out != stdout) fclose(out);
        fb_close(&d);
        return 0;
    }
    fprintf(stderr, "usage: splash boot [version] | splash slot N TEXT | splash multi T0..T11 | splash off | splash shot [file]\n");
    return 0;
}