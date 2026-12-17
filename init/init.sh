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
echo "v4.8" > /etc/r1distro-version 2>/dev/null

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

# 6f. auto-connect WiFi when wifi-join has saved a config
if [ -f "$R1D/wifi.conf" ]; then
    klog "wifi: auto-connecting from saved config"
    mkdir -p /var/run/wpa_supplicant
    /sbin/wpa_supplicant -B -Dnl80211 -iwlan0 -c"$R1D/wifi.conf" 2>/dev/null
    i=0
    while [ $i -lt 20 ]; do
        /sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null | grep -q 'wpa_state=COMPLETED' && break
        sleep 1; i=$((i + 1))
    done
    /sbin/udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 5 >/dev/null 2>&1
    WIP=$(/sbin/ip addr show wlan0 2>/dev/null | awk '/inet /{sub("/.*", "", $2); print $2; exit}')
    if [ -n "$WIP" ]; then
        klog "wifi: auto-connected, IPv4 $WIP"
        splash_slot 2 "wifi: connected"
    else
        klog "wifi: auto-connect failed — run wifi-join on the console"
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

# 6f3. WiFi watchdog (v4.4): with a saved config present, re-check association every 60 s
# and heal the link (supplicant restart + DHCP) instead of waiting for a reboot.
if [ -f "$R1D/wifi.conf" ]; then
    ( while true; do sleep 60
          /sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null | grep -q 'wpa_state=COMPLETED' && continue
          klog "wifi: association lost — restarting supplicant + DHCP"
          kill $(pidof wpa_supplicant) 2>/dev/null
          /sbin/wpa_supplicant -B -Dnl80211 -iwlan0 -c"$R1D/wifi.conf" >>"$WL" 2>&1
          sleep 8
          /sbin/udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 5 >/dev/null 2>&1
      done ) &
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

# 6g2. status poller (v4.8): DEBUG SCREEN — live telemetry every ~2.1 s.
# mic + accel/gyro + button/wheel from /sbin/mon (it holds the evdev fds open
# ~1.9 s of each cycle so presses are buffered, not missed, and each counted
# press fires a vibration pulse); everything else is /proc + sysfs in shell;
# one `splash multi` redraw. Gated on SPLASH; the boot never waits on it.
if [ "$SPLASH" = 1 ]; then
( prev_idle=0 prev_tot=0 wheel=0 presses=0 n=0 tcpu=""
  for z in /sys/class/thermal/thermal_zone*; do
      [ "$(cat "$z/type" 2>/dev/null)" = "mtktscpu" ] && tcpu="$z"
  done
  while true; do
      n=$((n+1))
      mo=$(/sbin/mon 1900 2>/dev/null)
      mic=$(printf '%s\n' "$mo" | awk '$1=="mic"{print $2}')
      acc=$(printf '%s\n' "$mo" | awk '$1=="acc"{print $2, $3, $4}')
      gyro=$(printf '%s\n' "$mo" | awk '$1=="gyro"{print $2, $3, $4}')
      bp=$(printf '%s\n' "$mo" | awk '$1=="btnpress"{print $2}')
      btn=$(printf '%s\n' "$mo" | awk '$1=="btn"{print $2}')
      wh=$(printf '%s\n' "$mo" | awk '$1=="wheel"{print $2}')
      presses=$((presses + ${bp:-0}))
      case "$wh" in
          +[0-9]*) wheel=$((wheel + ${wh#?})) ;;
          -[0-9]*) wheel=$((wheel - ${wh#?})) ;;
          *)       wheel=$((wheel + 0)) ;;
      esac
      case "$acc"  in ''|--*) sl8="acc: --"  ;; *) sl8="acc: $acc"  ;; esac
      case "$gyro" in ''|--*) sl9="gyro: --" ;; *) sl9="gyro: $gyro" ;; esac
      case "$mic"  in ''|*[!0-9]*) sl7="mic: ${mic:-?}" ;; *) sl7="mic: peak $mic" ;; esac
      # --- memory / cpu / temperature ---
      mem=$(awk '/^MemAvailable/{printf "%.1f", $2/1048576}' /proc/meminfo)
      memt=$(awk '/^MemTotal/{printf "%.1f", $2/1048576}' /proc/meminfo)
      cs=$(awk -v pi="$prev_idle" -v pt="$prev_tot" 'NR==1{i=$5+$6;t=$2+$3+$4+$5+$6+$7+$8+$9;p="--";if(pt>0&&t>=pt&&i>=pi){d=t-pt;di=i-pi;if(d>0)p=int((d-di)*100/d)}print p,i,t}' /proc/stat)
      set -- $cs; cpu=$1; prev_idle=$2; prev_tot=$3
      ld=$(cut -d" " -f1 /proc/loadavg)
      if [ -n "$tcpu" ]; then
          tp=$(awk '{printf "%.1f", $1/1000}' "$tcpu/temp" 2>/dev/null)
          sl6="cpu: ${cpu}% ld ${ld} ${tp}C"
      else
          sl6="cpu: ${cpu}% ld ${ld}"
      fi
      # --- battery + charger ---
      cap=$(cat /sys/class/power_supply/battery/capacity 2>/dev/null)
      uv=$(cat /sys/class/power_supply/battery/voltage_now 2>/dev/null)
      iu=$(cat /sys/class/power_supply/battery/current_now 2>/dev/null)
      bst=$(cat /sys/class/power_supply/battery/status 2>/dev/null)
      btp=$(cat /sys/class/power_supply/battery/temperature 2>/dev/null)
      bat=$(awk -v c="$cap" -v u="$uv" -v i="$iu" -v s="$bst" -v t="$btp" 'BEGIN{if(c==""){print "bat: --";exit} st=(s=="Charging")?"Chg":(s=="Discharging")?"Dis":(s=="Full")?"Full":(s=="Not charging")?"NChg":"?"; printf "bat: %s%% %.2fV %+.0fmA %s %sC",c,u/1000000,i/1000,st,t}')
      con=$(cat /sys/class/power_supply/mt6370_pmu_charger/online 2>/dev/null)
      cty=$(cat /sys/class/power_supply/mt6370_pmu_charger/type 2>/dev/null)
      # --- services ---
      if [ "$DATA_OK" = 1 ]; then sl0="storage: /data ok"; else sl0="storage: /data MISSING"; fi
      if pidof dropbear >/dev/null 2>&1; then sl1="ssh: up on :22"; else sl1="ssh: DOWN"; fi
      if /sbin/wpa_cli -p /var/run/wpa_supplicant status 2>/dev/null | grep -q "wpa_state=COMPLETED"; then sl2="wifi: connected"; else sl2="wifi: NO link"; fi
      if ip addr show tailscale0 2>/dev/null | grep -q "inet "; then sl3="tailnet: up"; elif [ "$n" -le 10 ]; then sl3="tailnet: starting"; else sl3="tailnet: down"; fi
      up=$(awk '{s=int($1); printf "%d:%02d", s/3600, (s%3600)/60}' /proc/uptime)
      if [ "$con" = 1 ]; then sl11="up: $up chg: $cty"; else sl11="up: $up chg: off"; fi
      /sbin/splash multi "$sl0" "$sl1" "$sl2" "$sl3" "$bat" "mem: ${mem}G/${memt}G" "$sl6" "$sl7" "$sl8" "$sl9" "btn: ${presses}x ${btn:-?} wh ${wheel}" "$sl11" 2>/dev/null
      sleep 0.1
  done ) &
fi

klog "networking stage complete"

# ---- 7. hold -------------------------------------------------------------------------
klog "init v4 holding: console + wifi + ssh"
while true; do sleep 30; done