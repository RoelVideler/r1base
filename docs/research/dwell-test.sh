#!/bin/sh
# dwell-test — F6: 45-minute hotspot association endurance (walkie-standby proof).
# Joins the iPhone hotspot, stays associated while sampling state every 30 s,
# pings the tailnet every 5 min, then restores the home network.
# Answers: does an associated R1 keep the iOS hotspot alive and itself stable
# for a walkie-length standby window? (research/r1base-dev-test-plan.md §7)
# Device-local script — placeholders: set HS to your hotspot SSID (on-device it
# also lives in wifi.conf) and STUDIO_IP to the tailnet address to ping.
HS="YOUR_HOTSPOT_SSID"
LOG=/data/log/dwell.log
CTL=/var/run/wpa_supplicant
MIN=45
STUDIO_IP=STUDIO_TAILNET_IP

wpa() { /sbin/wpa_cli -p "$CTL" "$@" 2>/dev/null; }
say() { echo "$(date '+%F %T') $1" >> "$LOG"; sync 2>/dev/null; }

# resolve network ids at runtime (ids shift whenever the config is rewritten)
hid=""; homeid=""
i=0
while [ $i -lt 20 ]; do
    hid=$(wpa list_networks | awk -F'\t' -v s="$HS" '$2==s {print $1; exit}')
    homeid=$(wpa list_networks | awk -F'\t' -v s="$HS" '$2!=s && NF>1 {print $1; exit}')
    [ -n "$hid" ] && [ -n "$homeid" ] && break
    sleep 1; i=$((i + 1))
done
if [ -z "$hid" ] || [ -z "$homeid" ]; then
    say "FAIL: could not resolve network ids (hid='$hid' homeid='$homeid')"
    exit 1
fi

say "JOIN: selecting hotspot (id $hid, home id $homeid, ${MIN} min planned)"
wpa select_network "$hid"
j=0; ok=""
while [ $j -lt 24 ]; do
    st=$(wpa status | grep -o "wpa_state=[A-Z_]*" | head -1)
    case "$st" in *COMPLETED*) ok=1; break ;; esac
    sleep 2; j=$((j + 1))
done
if [ -z "$ok" ]; then
    say "FAIL: no association within 48 s (state=${st:-none}) — restoring home"
    wpa select_network "$homeid"
    exit 1
fi
timeout 20 udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 3 >/dev/null 2>&1
say "JOINED: $(ip addr show wlan0 | grep -o 'inet [0-9.]*' | head -1) state=$st"

n=0; max=$((MIN * 2))
while [ $n -lt $max ]; do
    sig=$(wpa signal_poll | tr '\n' ' ')
    st=$(wpa status | grep -o "wpa_state=[A-Z_]*" | head -1)
    ssid=$(wpa status | awk -F'"' '/^ssid=/{print $2; exit}')
    ip4=$(ip addr show wlan0 | grep -o "inet [0-9.]*" | head -1)
    up=$(cut -d. -f1 /proc/uptime)
    tz=$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null)
    say "SAMPLE n=$n state=${st:-none} ssid=$ssid $sig ip=${ip4:-none} up=${up}s tz0=${tz}"
    if [ $((n % 10)) -eq 0 ]; then
        if ping -c 2 -W 2 "$STUDIO_IP" >/dev/null 2>&1; then say "PING_OK n=$n"; else say "PING_FAIL n=$n"; fi
    fi
    sleep 30; n=$((n + 1))
done

say "DWELL_DONE: ${MIN} min elapsed — restoring home (id $homeid)"
wpa select_network "$homeid"
k=0
while [ $k -lt 24 ]; do
    st=$(wpa status | grep -o "wpa_state=[A-Z_]*" | head -1)
    case "$st" in *COMPLETED*) break ;; esac
    sleep 2; k=$((k + 1))
done
timeout 20 udhcpc -i wlan0 -s /sbin/udhcpc_helper -q -n -t 3 >/dev/null 2>&1
say "RESTORED: $(ip addr show wlan0 | grep -o 'inet [0-9.]*' | head -1) state=$st ssid=$(wpa status | awk -F'\"' '/^ssid=/{print $2; exit}')"