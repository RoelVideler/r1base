#!/bin/sh
# dwell-watch — arm the F6 dwell test without babysitting: scan for the iPhone
# hotspot beacon every ~30 s for up to 2 h; the moment it is visible, run
# dwell-test.sh once and exit. Started detached on the device:
#   nohup sh /data/r1distro/dwell-watch.sh >/dev/null 2>&1 &
# (NOTE: nohup cannot exec scripts on this kernel — ENOEXEC — hence `sh`.)
# Caveat: scans run while ASSOCIATED to home WiFi are dwell-limited (ap9), so
# detection can take a while; ~5 % of historical scans saw the beacon, which
# over 240 scans makes detection likely but not guaranteed.
LOG=/data/log/dwell-watch.log
CTL=/var/run/wpa_supplicant
HS="YOUR_HOTSPOT_SSID"   # placeholder — set to your hotspot SSID
PIDF=/tmp/dwell-watch.pid

if [ -r "$PIDF" ]; then
    op=$(cat "$PIDF" 2>/dev/null)
    case "$op" in ''|*[!0-9]*) rm -f "$PIDF" ;;
        *) [ -d "/proc/$op" ] && exit 0; rm -f "$PIDF" ;;
    esac
fi
echo $$ > "$PIDF" 2>/dev/null

i=0
while [ $i -lt 240 ]; do   # 240 iterations x ~30 s = 2 h window
    /sbin/wpa_cli -p "$CTL" scan >/dev/null 2>&1
    sleep 6
    if /sbin/wpa_cli -p "$CTL" scan_results 2>/dev/null | grep -q "$HS"; then
        echo "$(date '+%F %T') hotspot visible — launching dwell-test.sh" >> "$LOG"
        sync 2>/dev/null
        sh /data/r1distro/dwell-test.sh >> "$LOG" 2>&1
        echo "$(date '+%F %T') dwell-test finished rc=$?" >> "$LOG"
        sync 2>/dev/null
        exit 0
    fi
    i=$((i + 1))
    sleep 24
done
echo "$(date '+%F %T') window expired — hotspot never appeared" >> "$LOG"
sync 2>/dev/null