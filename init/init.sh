#!/bin/sh
# Rabbit R1 — distro console bring-up, init v2.
#
# Kernel layer: r1metal's proven 4.19.191-r1metal (kernel+dtb+cmdline byte-identical
# to their release boot.img; verified). ONLY the ramdisk is ours.
#
# v2 changes vs the p0 attempt that boot-looped silently:
#   - console gadget is brought up FIRST and everything is logged to /dev/kmsg,
#     so a panic is recoverable from pstore/ramoops even if the gadget dies.
#   - watchdog is fed hard (held fd, 5 s ping) so a healthy init is never reset.
#   - fewer moving parts; each step logs success/failure to kmsg.
#
# Goal of this stage: a CDC-ACM console on USB (1d6b:0104) + an interactive shell.
# Networking (wifi/ssh/tailscale) comes once we can SEE the box.

export PATH=/sbin:/bin:/usr/sbin:/usr/bin
export HOME=/root

# log to the kernel ring buffer (captured by pstore + streamed to the gadget later)
klog() { echo "[init] $*" > /dev/kmsg 2>/dev/null; }

# distro version marker — queryable over SSH: cat /etc/r1distro-version
echo "R1Base v4.14" > /etc/r1distro-version 2>/dev/null

# ---- 1. minimal pseudo-filesystems -------------------------------------------------
mount -t proc   proc   /proc          2>/dev/null
mount -t sysfs  sysfs  /sys           2>/dev/null
mount -t tmpfs  tmpfs  /tmp           2>/dev/null

# ---- 2. /dev (DEVTMPFS is OFF in this kernel: mknod the basics, then mdev) ----------
mkdir -p /dev/pts /dev/input /dev/shm 2>/dev/null
# v4.3: devpts must be mounted AFTER /dev/pts exists (dropbear PTYs for interactive SSH)
mount -t devpts devpts /dev/pts 2>/dev/null && klog "devpts mounted at /dev/pts (SSH PTY support)"
mknod -m 600 /dev/console  c 5 1   2>/dev/null
mknod -m 666 /dev/null     c 1 3   2>/dev/null
mknod -m 666 /dev/zero     c 1 5   2>/dev/null
mknod -m 444 /dev/kmsg     c 1 11  2>/dev/null
mknod -m 666 /dev/tty      c 5 0   2>/dev/null
mknod -m 666 /dev/random   c 1 8   2>/dev/null
mknod -m 666 /dev/urandom  c 1 9   2>/dev/null
mknod -m 600 /dev/watchdog c 10 130 2>/dev/null

MDEV=""
for c in /sbin/mdev /bin/mdev; do [ -x "$c" ] && MDEV="$c" && break; done
if [ -n "$MDEV" ]; then
    echo "$MDEV" > /proc/sys/kernel/hotplug 2>/dev/null
    "$MDEV" -s 2>/dev/null
    klog "mdev populated /dev"
else
    klog "WARNING: no mdev applet"
fi

# ---- 2b. startup screen (v4.5): panel boot status via the splash helper ------
# One-shot renderer (draws + exits; state in /tmp/splash.state). Never blocks
# or fails the boot: any error is logged to kmsg and the screen stays dark.
# Later stages report via splash_slot N "text":
#   0=storage  1=ssh  2=wifi  3=tailnet  4=battery
SPLASH=""
if [ ! -e /dev/fb0 ] && [ -e /sys/class/graphics/fb0/dev ]; then
    # mdev normally creates this node; fall back to mknod (sysfs dev is "major:minor")
    set -- $(cat /sys/class/graphics/fb0/dev 2>/dev/null)
    [ $# -eq 2 ] && mknod -m 666 /dev/fb0 c "$1" "$2" 2>/dev/null
fi
i=0
while [ ! -e /dev/fb0 ] && [ $i -lt 16 ]; do
    [ -n "$MDEV" ] && "$MDEV" -s 2>/dev/null
    sleep 0.25; i=$((i + 1))
done
if [ -x /sbin/splash ] && [ -e /dev/fb0 ]; then
    if /sbin/splash boot "$(cat /etc/r1distro-version 2>/dev/null)" 2>/tmp/splash.err; then
        SPLASH=1
        klog "splash: startup screen up (/dev/fb0, spleen-12x24)"
    else
        klog "WARNING: splash failed: $(cat /tmp/splash.err 2>/dev/null)"
    fi
else
    klog "splash: no /dev/fb0 or no /sbin/splash — booting without startup screen"
fi
splash_slot() { [ -n "$SPLASH" ] && /sbin/splash slot "$@" 2>/dev/null; }

klog "init v2 up: $(cat /proc/version 2>/dev/null | cut -c1-60)"

# ---- 3. feed the watchdog (held fd, ping every 5 s) ---------------------------------
# The bootloader leaves the hardware watchdog armed; r1metal pings it every 15.5 s.
# We hold the device open and ping faster, so a healthy init is never reset.
(
    i=0
    while [ ! -e /dev/watchdog ] && [ "$i" -lt 40 ]; do sleep 0.25; i=$((i + 1)); done
    if [ ! -e /dev/watchdog ]; then klog "watchdog: /dev/watchdog never appeared"; exit 0; fi
    if ! exec 3> /dev/watchdog 2>/dev/null; then klog "watchdog: open failed"; exit 0; fi
    klog "watchdog: feeding (timeout 20, ping 5s)"
    while true; do echo 20 >&3 2>/dev/null; sleep 5; done
) &

# ---- 4. CDC-ACM console gadget (1d6b:0104) — the observability channel --------------
CFG=""
for d in /sys/kernel/config /config; do
    mkdir -p "$d" 2>/dev/null
    if mount -t configfs configfs "$d" 2>/dev/null; then CFG="$d"; break; fi
done
[ -z "$CFG" ] && klog "configfs would not mount — gadget impossible"

udc=""
if [ -n "$CFG" ]; then
    i=0
    while [ "$i" -lt 120 ]; do
        udc=$(ls /sys/class/udc 2>/dev/null | head -n 1)
        [ -n "$udc" ] && break
        sleep 0.25; i=$((i + 1))
    done
fi

if [ -n "$udc" ]; then
    G="$CFG/usb_gadget/r1"
    mkdir -p "$G/strings/0x409" "$G/functions" "$G/configs/c.1" 2>/dev/null
    echo 0x1d6b            > "$G/idVendor"                    2>/dev/null
    echo 0x0104            > "$G/idProduct"                   2>/dev/null
    echo "r1-distro-v2"    > "$G/strings/0x409/serialnumber"  2>/dev/null
    echo "Rabbit"          > "$G/strings/0x409/manufacturer"  2>/dev/null
    echo "r1 distro console" > "$G/strings/0x409/product"     2>/dev/null
    mkdir -p "$G/functions/acm.usb0" 2>/dev/null
    ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/acm.usb0" 2>/dev/null
    if echo "$udc" > "$G/UDC" 2> /tmp/udc.err; then
        klog "gadget bound to $udc"
    else
        klog "gadget bind FAILED (udc=$udc): $(cat /tmp/udc.err 2>/dev/null)"
    fi
else
    klog "no UDC appeared within 30s (configfs=$CFG)"
fi

# ---- 5. ttyGS0: stream the kernel log + spawn a respawned shell ---------------------
i=0
while [ ! -e /dev/ttyGS0 ] && [ "$i" -lt 60 ]; do
    [ -n "$MDEV" ] && "$MDEV" -s 2>/dev/null
    if [ -e /sys/class/tty/ttyGS0/dev ]; then
        set -- $(cat /sys/class/tty/ttyGS0/dev 2>/dev/null)
        [ $# -eq 2 ] && mknod -m 666 /dev/ttyGS0 c "$1" "$2" 2>/dev/null
    fi
    sleep 0.25; i=$((i + 1))
done

if [ -e /dev/ttyGS0 ]; then
    klog "console up: shell on /dev/ttyGS0 (kernel log via dmesg on demand)"
    ( while true; do
          [ -e /dev/ttyGS0 ] || { sleep 1; continue; }
          /bin/sh -i </dev/ttyGS0 >/dev/ttyGS0 2>&1
          sleep 1
      done ) &
else
    klog "gadget state unresolved — /dev/ttyGS0 never appeared"
fi

# ---- 6. networking: persistence + WiFi + SSH (v4) -----------------------------------
R1D=/data/r1distro

# 6a. persistent storage (f2fs userdata). Without this nothing survives a reboot.
mkdir -p /data
if mount -t f2fs /dev/mmcblk0p45 /data 2>/dev/null; then
    DATA_OK=1
    klog "/data mounted (f2fs userdata)"
    mkdir -p "$R1D/dropbear" /root/.ssh
else
    DATA_OK=0
    klog "WARNING: could not mount /data (mmcblk0p45) — running WITHOUT persistence"
fi
splash_slot 0 "$([ "$DATA_OK" = 1 ] && echo 'storage: /data ok' || echo 'storage: /data MISSING')"

# 6a1b. power policy config (v4.12): screen dim/blank + CPU floors. Editable on
# device — the screen policy is re-read every poller cycle (live), the CPU floors
# apply at boot. Seeded once with defaults; user edits survive reboots (/data).
PCONF="$R1D/power.conf"
if [ "$DATA_OK" = 1 ] && [ ! -f "$PCONF" ]; then
    cat > "$PCONF" <<'PCEOF'
# /data/r1distro/power.conf — power policy (edit me).
# Screen: seconds of no local input (button/wheel/touch). 0 disables that stage.
# Any input wakes the screen (full brightness within ~200 ms).
screen_dim_after=180
screen_blank_after=600
screen_dim_level=45
# CPU frequency floors (kHz). These defaults ARE the OPP-table minima — the
# floors cannot go lower; ceilings are untouched by this file. Applied at boot.
cpu0_min_freq=900000
cpu4_min_freq=400000
# Reserve mode (v4.13, r1walkie 0.3): the pack's internal resistance is high
# enough that motor+CPU transients (>~600 mA) drag VBAT under the PMIC cutoff and
# hard-power-off. Below reserve_threshold% SOC the device sheds both motors
# (vibration + camera) and offlines the fast cluster cpu0-3, so it keeps notifying
# on the slow cores without collapsing VBAT. Exit at threshold+hysteresis.
# reserve_offline_fast=0 keeps cpu0-3 online (then set reserve_cpu4_max to cap the
# slow cluster instead). 0 disables a stage. Applied live by the poller.
reserve_threshold=50
reserve_hysteresis=5
reserve_offline_fast=1
reserve_cpu4_max=0
PCEOF
    klog "power: /data/r1distro/power.conf seeded with defaults"
fi
# apply CPU floors (kernel rejects out-of-range values; equal-to-current = no-op)
if [ -r "$PCONF" ]; then
    c0=""; c4=""
    while IFS='=' read -r k v || [ -n "$k" ]; do
        case "$k" in
            cpu0_min_freq) v=${v%%[!0-9]*}; [ -n "$v" ] && c0=$v ;;
            cpu4_min_freq) v=${v%%[!0-9]*}; [ -n "$v" ] && c4=$v ;;
        esac
    done < "$PCONF"
    [ -n "$c0" ] && echo "$c0" > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null
    [ -n "$c4" ] && echo "$c4" > /sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq 2>/dev/null
    klog "power: cpu floors applied (policy0=${c0:-keep} policy4=${c4:-keep})"
fi

# 6a3. Time state (v4.4): the kernel already seeded the clock from rtc0 (CONFIG_RTC_HCTOSYS,
# MT6397 PMIC RTC). Log what we got so boot skew is visible in kmsg even if NTP never runs;
# the one-shot NTP step follows in 6f2.
RTCD=$(cat /sys/class/rtc/rtc0/dev 2>/dev/null)
if [ ! -e /dev/rtc0 ] && [ -n "$RTCD" ]; then
    # mdev normally creates this node; fall back to manual mknod (sysfs dev is "major:minor")
    RTCMAJ=${RTCD%%:*}; RTCMIN=${RTCD##*:}
    mknod -m 660 /dev/rtc0 c "$RTCMAJ" "$RTCMIN" 2>/dev/null
fi
klog "time: sysdate=$(date -u '+%Y-%m-%d %H:%M:%S' 2>/dev/null || echo unknown) rtc=$( [ -e /dev/rtc0 ] && /sbin/hwclock -f /dev/rtc0 2>/dev/null || echo 'no rtc0' )"
YEAR=$(date +%Y 2>/dev/null)
if [ -z "$YEAR" ] || [ "$YEAR" -lt 2024 ]; then
    klog "WARNING: clock looks unset or stale (year ${YEAR:-?}) — 6f2 will try NTP once online"
fi

# 6a4. Persistent logging (v4.4): tail the kernel log + capture service stderr into
# /data/log with size-capped rotation (256 KB per file, one .1 generation). Degrades
# to /dev/null when /data is unavailable — boot never blocks on logging.
if [ "$DATA_OK" = "1" ]; then
    LOGDIR=/data/log
    mkdir -p "$LOGDIR" 2>/dev/null && klog "log: /data/log ready (kmsg tail, service stderr, 256 KB cap)"
fi
DL=${LOGDIR:+$LOGDIR/dropbear.log}; DL=${DL:-/dev/null}
TL=${LOGDIR:+$LOGDIR/tailscaled.log}; TL=${TL:-/dev/null}
WL=${LOGDIR:+$LOGDIR/wifi.log}; WL=${WL:-/dev/null}
if [ -n "$LOGDIR" ] && [ -d "$LOGDIR" ]; then
    # kmsg tail: cat streams the ring (replays from seq 0 once, then follows live) —
    # NB: the busybox `read` builtin FAILS (rc=1) on /dev/kmsg on this build; cat works.
    # No early dmesg snapshot needed: the replay covers everything from ring start.
    ( cat /dev/kmsg 2>/dev/null | while IFS= read -r line; do
          case "$line" in *statsParse*|*wlanPktTxDone*) continue ;; esac
          printf '%s\n' "$line" >> "${LOGDIR}/kmsg.log" 2>/dev/null || break
      done ) &
    ( while true; do sleep 300
          for f in "${LOGDIR}"/*.log; do
              [ -f "$f" ] || continue
              sz=$(wc -c < "$f" 2>/dev/null || echo 0)
              [ "$sz" -ge 262144 ] && mv -f "$f" "$f.1"
          done
      done ) &
fi

# 6a2. mark this boot's slot successful (r1metal's mark_booted). Without this LK falls
# back to the other slot after ~7 unsuccessful tries. This runs from init only, so an
# early kernel panic never reaches it and still falls back — the r1metal safety net on
# the other slot stays intact. Output is logged so the console/dmesg can confirm it.
if [ -x /sbin/mark_slot ]; then
    if MSOUT=$(/sbin/mark_slot 2>&1); then
        klog "slot: $MSOUT"
    else
        klog "WARNING: mark_slot failed: $MSOUT"
    fi
fi

# 6b. WiFi radio on (MediaTek gen4m, via the wifi_power ioctl helper)
if [ -x /sbin/wifi_power ]; then
    /sbin/wifi_power >/dev/null 2>&1 && klog "wifi: radio powered on" || klog "WARNING: wifi_power failed"
fi

# 6c. SSH host key — generated once, kept on /data so clients never see it change
BK="$R1D/dropbear/ssh_host_ed25519_key"
if [ ! -f "$BK" ]; then
    /usr/sbin/dropbearkey -t ed25519 -f "$BK" >/dev/null 2>&1
fi
if [ ! -f "$BK" ]; then
    BK="$R1D/dropbear/ssh_host_rsa_key"
    /usr/sbin/dropbearkey -t rsa -s 2048 -f "$BK" >/dev/null 2>&1
fi

# 6d. SSH login material the user may have staged on /data
if [ -f "$R1D/authorized_keys" ]; then
    cat "$R1D/authorized_keys" >> /root/.ssh/authorized_keys 2>/dev/null
    chmod 700 /root/.ssh 2>/dev/null
    chmod 600 /root/.ssh/authorized_keys 2>/dev/null
    klog "ssh: installed authorized_keys from /data"
fi
if [ -f "$R1D/rootpw" ]; then
    printf 'root:%s\n' "$(head -1 "$R1D/rootpw")" | chpasswd 2>/dev/null \
        && klog "ssh: root password applied from /data/rootpw"
fi

# 6e. start SSH — SUPERVISED (v4.4): dropbear -F stays in the wrapper's foreground, so a
# crash means an instant restart instead of dark-until-reboot. stderr -> /data/log when present.
if [ -f "$BK" ]; then
    ( while true; do
          /usr/sbin/dropbear -F -E -r "$BK" -p 22 >>"$DL" 2>&1
          klog "ssh: dropbear exited ($?) — restart in 5 s"
          sleep 5
      done ) &
    klog "ssh: dropbear supervised on :22 (foreground, auto-restart)"
    splash_slot 1 "ssh: up on :22"
else
    klog "WARNING: no SSH host key could be made — dropbear NOT started"
    splash_slot 1 "ssh: NO host key"
fi

# 6f. auto-connect WiFi when wifi-join has saved a config (v4.14: bring the
# interface up FIRST — v4.13 skipped it and could start the supplicant against
# a dead radio; 60 s bounded window; netmgr owns recovery from here on)
if [ -f "$R1D/wifi.conf" ]; then
    klog "wifi: auto-connecting from saved config"
    mkdir -p /var/run/wpa_supplicant
    /sbin/ip link set wlan0 up 2>/dev/null
    sleep 1
    /sbin/wpa_supplicant -B -Dnl80211 -iwlan0 -c"$R1D/wifi.conf" 2>/dev/null
    i=0
    while [ $i -lt 60 ]; do
        /sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null | grep -q 'wpa_state=COMPLETED' && break
        sleep 1; i=$((i + 1))
    done
    /sbin/udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 5 >/dev/null 2>&1
    WIP=$(/sbin/ip addr show wlan0 2>/dev/null | awk '/inet /{sub("/.*", "", $2); print $2; exit}')
    if [ -n "$WIP" ]; then
        klog "wifi: auto-connected, IPv4 $WIP"
        splash_slot 2 "wifi: connected"
    else
        klog "wifi: auto-connect did not complete within 60 s — netmgr will keep retrying"
        splash_slot 2 "wifi: NO link"
    fi
else
    klog "wifi: no saved config — run 'wifi-join' on the console to get online"
    splash_slot 2 "wifi: not configured"
fi

# 6f2. One-shot NTP step (v4.4) — runs BEFORE tailscaled (6g) so the tailnet node
# connects with a plausible clock. Non-fatal: any failure leaves the RTC-seeded clock.
# Bounded: 2 peers x timeout 6 s => at most ~12 s added to boot; ~0 s when peer 1 works.
if [ -n "$WIP" ]; then
    for NS in time.cloudflare.com pool.ntp.org; do
        if timeout 6 /usr/sbin/ntpd -nq -p "$NS" >/dev/null 2>&1; then
            klog "time: NTP stepped from $NS, now $(date -u '+%Y-%m-%d %H:%M:%S')"
            # keep the RTC current (CONFIG_RTC_SYSTOHC is off, so nothing else does this)
            /sbin/hwclock -w -f /dev/rtc0 2>/dev/null \
                && klog "time: RTC written back from system clock" \
                || klog "WARNING: hwclock -w failed (RTC not updated)"
            break
        fi
        klog "time: NTP peer $NS failed/unreachable"
    done
else
    klog "time: no IPv4 yet — skipping NTP (clock stays RTC-seeded)"
fi

# 6f3. WiFi recovery (v4.14): netmgr — the bounded recovery state machine that
# replaces the v4.4 watchdog, which froze twice on 2026-12-18 (unbounded udhcpc
# inside a subshell; supplicant restart with no interface reset wedged the radio
# into INTERFACE_DISABLED). netmgr: every call timeout-bounded, ladder L1-L3 +
# slow retry, NEVER reboots (user decision), hot-reloads /data/r1distro/net.conf,
# logs to /data/log/wifi.log + kmsg, state in /tmp/netmgr.state.
if [ -f "$R1D/wifi.conf" ]; then
    if [ -x /sbin/netmgr ]; then
        /bin/sh /sbin/netmgr >/dev/null 2>&1 &   # explicit interpreter: shebang exec is unreliable from userspace on this kernel (ENOEXEC on scripts; verified 2026-12-19)
        klog "netmgr: recovery state machine started"
    else
        klog "WARNING: /sbin/netmgr missing — hardened v4.4-style watchdog fallback"
        ( while true; do sleep 60
              /sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null | grep -q 'wpa_state=COMPLETED' && continue
              klog "wifi: association lost — full reset (interface down/up, fresh supplicant, bounded DHCP)"
              /sbin/ip link set wlan0 down 2>/dev/null; sleep 1
              /sbin/ip link set wlan0 up 2>/dev/null
              kill $(pidof wpa_supplicant) 2>/dev/null; sleep 1
              timeout 10 /sbin/wpa_supplicant -B -Dnl80211 -iwlan0 -c"$R1D/wifi.conf" >>"$WL" 2>&1
              sleep 8
              timeout 25 /sbin/udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 5 >/dev/null 2>&1
          done ) &
    fi
fi

# 6f4. charge ceiling (v4.14, r1walkie 0.4): keep a docked cell off the 4.40 V
# CV soak — park at charge_ceiling% (power.conf) while hosted on a computer.
# See /sbin/chglim for the mechanism and the kernel switch it drives.
if [ -x /sbin/chglim ]; then
    /bin/sh /sbin/chglim >/dev/null 2>&1 &   # explicit interpreter (see netmgr note above)
    klog "chglim: charge ceiling daemon started"
fi

# 6g. tailscaled autostart — SUPERVISED (v4.3->v4.4): the node key persists in --state on
# /data (no re-auth); the restart wrapper (10 s backoff) heals a tailscaled crash by itself.
if [ -x /data/tailscale/tailscaled ]; then
    ( while true; do
          /data/tailscale/tailscaled --state=/data/tailscale/tailscaled.state >>"$TL" 2>&1
          klog "tailscale: tailscaled exited ($?) — restart in 10 s"
          sleep 10
      done ) &
    klog "tailscale: tailscaled supervised (state on /data)"
    splash_slot 3 "tailnet: starting"
else
    klog "tailscale: /data/tailscale/tailscaled not found — skipping autostart"
    splash_slot 3 "tailnet: not installed"
fi

# 6g2. status poller (v4.9): DEBUG SCREEN at 5 Hz.
# Fast tier: `mon fast` reads ALL cheap telemetry in C as one pre-formatted
# line (no awk, no subshells) + one `splash multi` = two spawns per cycle.
# Slow tier (~1 Hz): mic measured in the background (a measurement takes
# ~300 ms), wifi state via wpa_cli (now showing the SSID). Buttons are btnw's
# job — a tiny resident watcher holding the evdev fds open forever (never
# misses a press, vibrates on press, publishes /tmp/btn.state); restarted
# here if it dies.
if [ "$SPLASH" = 1 ]; then
    /sbin/btnw >/dev/null 2>&1 &
    klog "btnw: button watcher started (press -> vibration)"
fi
if [ "$SPLASH" = 1 ]; then
( n=0 sl2="wifi: connected" last_bl=255 in_reserve=0 CAMM=/sys/devices/platform/step_motor_ms35774/orientation
  BL=/sys/class/leds/lcd-backlight/brightness
  BLMAX=255; read -r BLMAX < /sys/class/leds/lcd-backlight/max_brightness 2>/dev/null
  while true; do
      n=$((n+1))
      echo "$n" > /tmp/poll.cycle 2>/dev/null
      # ---- screen power policy (v4.12, r1walkie 0.2): dim/blank on idle ----
      # Activity = any button/wheel/touch (btnw stamps /tmp/input.act, monotonic s).
      # Config is re-read every cycle (live edits); blank pauses telemetry+render
      # (standby = zero spawns) but keeps this loop + the btnw liveness check alive
      # — btnw is the wake source. Any input restores full brightness next cycle.
      dim_a=180 blk_a=600 dim_l=45
      rsv_th=50 rsv_hyst=5 rsv_off=1 rsv_c4max=0
      if [ -r "$PCONF" ]; then
          while IFS='=' read -r k v || [ -n "$k" ]; do
              case "$k" in
                  screen_dim_after)   v=${v%%[!0-9]*}; [ -n "$v" ] && dim_a=$v ;;
                  screen_blank_after) v=${v%%[!0-9]*}; [ -n "$v" ] && blk_a=$v ;;
                  screen_dim_level)   v=${v%%[!0-9]*}; [ -n "$v" ] && dim_l=$v ;;
                  reserve_threshold)    v=${v%%[!0-9]*}; [ -n "$v" ] && rsv_th=$v ;;
                  reserve_hysteresis)   v=${v%%[!0-9]*}; [ -n "$v" ] && rsv_hyst=$v ;;
                  reserve_offline_fast) v=${v%%[!0-9]*}; [ -n "$v" ] && rsv_off=$v ;;
                  reserve_cpu4_max)     v=${v%%[!0-9]*}; [ -n "$v" ] && rsv_c4max=$v ;;
              esac
          done < "$PCONF"
      fi
      # ---- reserve power mode (v4.13, r1walkie 0.3) ----
      # High-IR pack browns the PMIC under motor+CPU transients. Below
      # reserve_threshold% SOC: drop to the slow cluster, shed both motors, raise
      # /tmp/reserve (btnw skips vibration). Still notifies (wifi/tailscale/screen).
      # Hysteresis (exit = threshold+hysteresis) prevents flapping at the boundary.
      rsv_exit=$((rsv_th + rsv_hyst))
      soc=$(cat /sys/class/power_supply/battery/capacity 2>/dev/null)
      case "$soc" in ''|*[!0-9]*) soc=100 ;; esac
      if [ "$in_reserve" = 0 ] && [ "$soc" -le "$rsv_th" ]; then
          in_reserve=1
          if [ "$rsv_off" != 0 ]; then
              for c in 0 1 2 3; do echo 0 > /sys/devices/system/cpu/cpu$c/online 2>/dev/null; done
          fi
          [ "$rsv_c4max" != 0 ] && echo "$rsv_c4max" > /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 2>/dev/null
          echo 90 > "$CAMM" 2>/dev/null
          : > /tmp/reserve
          klog "reserve: ENTERED soc=${soc}% (<=${rsv_th}) slow-cores-only, motors off"
      elif [ "$in_reserve" = 1 ] && [ "$soc" -ge "$rsv_exit" ]; then
          in_reserve=0
          if [ "$rsv_off" != 0 ]; then
              for c in 0 1 2 3; do echo 1 > /sys/devices/system/cpu/cpu$c/online 2>/dev/null; done
          fi
          [ "$rsv_c4max" != 0 ] && echo 1600000 > /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 2>/dev/null
          rm -f /tmp/reserve
          klog "reserve: EXITED soc=${soc}% (>=${rsv_exit}) fast-cluster restored"
      fi
      read -r up_s _ < /proc/uptime 2>/dev/null || up_s=0
      up_s=${up_s%%.*}; [ -n "$up_s" ] || up_s=0
      act=""; read -r act < /tmp/input.act 2>/dev/null
      case "$act" in ''|*[!0-9]*) act=$up_s ;; esac    # missing/garbage = activity now
      idle_s=$((up_s - act)); [ "$idle_s" -ge 0 ] || idle_s=0
      if [ "$blk_a" -gt 0 ] && [ "$idle_s" -ge "$blk_a" ]; then want=0
      elif [ "$dim_a" -gt 0 ] && [ "$idle_s" -ge "$dim_a" ]; then want=$dim_l
      else want=$BLMAX; fi
      if [ "$want" != "$last_bl" ]; then
          if echo "$want" > "$BL" 2>/dev/null; then
              last_bl=$want
              if [ "$want" = 0 ]; then klog "screen: blanked (idle ${idle_s}s)"
              else klog "screen: backlight -> $want (idle ${idle_s}s)"; fi
          fi
      fi
      # btnw liveness — must survive blanking (it is the wake source)
      if [ $((n % 25)) -eq 1 ]; then
          pidof btnw >/dev/null 2>&1 || { /sbin/btnw >/dev/null 2>&1 & klog "btnw: restarted"; }
      fi
      # netmgr/chglim liveness (v4.14): both run as /bin/sh scripts, so pidof
      # cannot see them (comm=sh) — probe via their pidfiles. A stale pidfile
      # self-heals: the fresh instance takes over (its guard checks /proc).
      if [ $((n % 50)) -eq 2 ]; then
          for df in /tmp/netmgr.pid /tmp/chglim.pid; do
              [ -r "$df" ] || continue
              p=$(cat "$df" 2>/dev/null)
              case "$p" in ''|*[!0-9]*) continue ;; esac
              kill -0 "$p" 2>/dev/null && continue
              case "$df" in
                  *netmgr*) /bin/sh /sbin/netmgr >/dev/null 2>&1 & klog "netmgr: restarted by poller" ;;
                  *chglim*) /bin/sh /sbin/chglim >/dev/null 2>&1 & klog "chglim: restarted by poller" ;;
              esac
          done
      fi
      # ---- telemetry + render (paused while blanked) ----
      if [ "$want" != 0 ]; then
          if [ $((n % 5)) -eq 1 ]; then
              ( /sbin/mon mic > /tmp/mon.mic.tmp 2>/dev/null && mv /tmp/mon.mic.tmp /tmp/mon.mic ) &
              ws=$(/sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null)
              if printf '%s\n' "$ws" | grep -q "wpa_state=COMPLETED"; then
                  wssid=$(printf '%s\n' "$ws" | awk -F'"' '/^ssid=/{print $2; exit}')
                  [ -z "$wssid" ] && wssid=$(printf '%s\n' "$ws" | sed -n 's/^ssid=//p' | head -1)
                  if [ -n "$wssid" ]; then sl2="wifi: $wssid"; else sl2="wifi: connected"; fi
              else
                  sl2="wifi: NO link"
              fi
          fi
          set -- $(/sbin/mon fast 2>/dev/null)
          [ $# -ge 18 ] || set -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- --
          mic=$1 acc=$2 gyro=$3 bat=$4 batv=$5 batma=$6 batst=$7 batc=$8 chg=$9 mem=${10} memt=${11} cpu=${12} ld=${13} tp=${14} up=${15} stor=${16} sshst=${17} tsst=${18}
          [ "$stor" = ok ] && sl0="storage: /data ok" || sl0="storage: /data MISSING"
          [ "$sshst" = up ] && sl1="ssh: up on :22" || sl1="ssh: DOWN"
          case "$tsst" in
              up)   sl3="tailnet: up" ;;
              nuri) sl3="tailnet: no route" ;;   # v4.14: tailscale0 has an address but the underlay is gone
              *)    if [ "$n" -le 10 ]; then sl3="tailnet: starting"; else sl3="tailnet: down"; fi ;;
          esac
          sl4="bat: $bat $batv $batma $batst $batc"
          sl5="mem: ${mem}G/${memt}G"
          [ "$tp" = "--" ] && sl6="cpu: ${cpu}% ld ${ld}" || sl6="cpu: ${cpu}% ld ${ld} ${tp}C"
          case "$mic" in
              ''|--|busy|err) if [ -n "$mic" ]; then sl7="mic: $mic"; else sl7="mic: --"; fi ;;
              *) sl7="mic: peak $mic" ;;
          esac
          case "$acc"  in --*) sl8="acc: --"  ;; *) sl8="acc: ${acc//:/ }"  ;; esac
          case "$gyro" in --*) sl9="gyro: --" ;; *) sl9="gyro: ${gyro//:/ }" ;; esac
          read bpress bheld bwh < /tmp/btn.state 2>/dev/null || { bpress=0 bheld=up bwh=0; }
          sl10="btn: ${bpress}x ${bheld} wh ${bwh}"
          [ "$chg" = off ] && sl11="up: $up chg: off" || sl11="up: $up chg: $chg"
          /sbin/splash multi "$sl0" "$sl1" "$sl2" "$sl3" "$sl4" "$sl5" "$sl6" "$sl7" "$sl8" "$sl9" "$sl10" "$sl11" 2>/dev/null
      fi
      sleep 0.15
  done ) &
fi

# ---- 6h. pstore preservation (v4.14): ramoops params have been on the kernel
# cmdline since stock, but nothing ever mounted pstore — panic/brown-out
# post-mortems were impossible (verified 2026-12-18: console-ramoops-0 sat
# unread in RAM). Mount it, copy any records to /data/log/pstore stamped with
# this boot's uptime, and leave the originals for the kernel to reuse.
# Non-fatal on kernels without CONFIG_PSTORE.
mkdir -p /sys/fs/pstore /data/log/pstore
if mount -t pstore pstore /sys/fs/pstore 2>/dev/null; then
    pstore_n=0
    for rec in /sys/fs/pstore/*; do
        [ -e "$rec" ] || continue
        up_tag=$(cut -d. -f1 /proc/uptime 2>/dev/null)
        cp "$rec" "/data/log/pstore/$(basename "$rec").boot${up_tag}" 2>/dev/null && pstore_n=$((pstore_n + 1))
    done
    sync 2>/dev/null
    klog "pstore: mounted, ${pstore_n} record(s) preserved to /data/log/pstore"
else
    klog "pstore: mount failed (kernel without CONFIG_PSTORE?)"
fi

klog "networking stage complete"

# ---- 7. hold -------------------------------------------------------------------------
klog "init v4 holding: console + wifi + ssh"
while true; do sleep 30; done