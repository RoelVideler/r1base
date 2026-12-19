# Rabbit R1 — Project Findings & State

_Updated 2026-12-19 (session 25: **v4.15 built/flashed — liveness probes + netmgr v1.5 in-image; liveness verified live (netmgr killed → poller restarted in 8 s); slots b=v4.15/a=v4.14.** Session 24: **the ghost route — default route vanished ~01:00, tailnet silently dead 7 h; the honest screen line caught it; netmgr v1.5 (route-aware health + DHCP repair + 6 h lease renewal) deployed, self-heal verified in 8 s.** Session 23: **v4.14 built/flashed/F1-F2 verified; chglim charge ceiling live; pstore preserved; nohup/timeout exec quirk root-caused; xray final tally; dwell armed.** Device: R1Base v4.14 (slot a) = r1walkie 0.4.**)_

**Project goal (user-stated, 2026-12-13):** the R1 becomes a **walkie-talkie terminal for Hermes Agent** —
voice I/O (mic / speaker / button / LED / screen) on the device; the brain (STT/TTS/LLM) stays on the Mac
via oMLX + the Hermes gateway over tailnet. Strategy: **strong clean base first** (this distro —
networking, remote access, updates), **appliance layer second**. r1metal's interface (simple, clean, great
keyboard) is the UX reference; its tight integration is explicitly NOT repeated — the device stays
general-purpose (tailscale & friends coexist with the appliance).
_Device: Rabbit R1, serial `YOUR_R1_SERIAL`, MT6765 (8× Cortex-A53, ~4 GB RAM)._

## TL;DR

**Our distro (now v4.15) is networked, on the tailnet, and wirelessly re-flashable — the R1 needs no USB
cable for day-to-day work *or* firmware updates.** It boots, auto-joins WiFi from `/data/r1distro/wifi.conf`,
takes a DHCP lease via the static `udhcpc_helper`, serves **dropbear on `0.0.0.0:22`** (interactive PTY
shells work — devpts baked in), and **tailscaled autostarts + keeps it on the tailnet as `r1` @
R1_TAILNET_IP** (state on `/data`). Kernel is still **4.19.191-r1metal**. **Wireless self-flash is proven —
via an A/B slot-switch, not an in-place write:** the eMMC hardware-write-protects the *active* boot slot
(dd to it is silently rejected), so the working loop is **write the INACTIVE slot → flip the `para`
control-block priority → `reboot -f`** (tool: `tools/ab_flash.py`). Proven 2026-12-13 in BOTH directions (v4.2@b→v4.3@a by hand, then
v4.3@a→v4.3@b via `ab_flash.py`; third wireless flash 2026-12-16: v4.4@b→v4.5@a), no USB. See session 5 below.
Filesystem is **F2FS** (no ext4 in the kernel). **v4.5 adds a startup screen**: the panel shows boot status
(title, version, storage/ssh/wifi/tailnet slots) via the static `splash` helper — failure-safe by design,
verified on device 2026-12-16 (backlight confirmed on by the PWM driver in kmsg); v4.6 keeps the
screen live (battery, tailnet up/down, wifi mirror) and adds on-device screenshots (`splash shot`);
v4.7 turns it into a live **debug screen** (10 telemetry lines incl. mic level and button, via the
`mon` helper). **Since then: v4.10–v4.13 added the R1Base screen prefix, camera-motor control, the CPU-telemetry fix, the screen power policy (r1walkie 0.2) and reserve mode (0.3); the v4.13 WiFi watchdog froze twice in one day — its bounded replacement (`netmgr`) is deployed live and ships in the upcoming v4.14, alongside the user-verified 5-click shutdown gesture (sessions 19–22).**

## Current verified state (v4.15, 2026-12-19)

_(v4.15 live from slot b since 2026-12-19 08:21; slot a = v4.14 fallback; rows below still describe the v4.13 verification state.)_

| Item | State |
|---|---|
| Firmware | kernel `4.19.191-r1metal` build #754 (clang 23.1.3); **slot _b_ = v4.13 (active), slot _a_ = v4.12 (fallback, n-1)** — active alternates per A/B flash |
| Bootloader | unlocked (`verifiedbootstate=orange`) |
| Slots | active _b_ (prio 15, marked `0x9F`) / fallback _a_ v4.12 (prio 14) — read `androidboot.slot_suffix` from `/proc/cmdline`. **Pre-marked targets are trusted unconditionally — A/B is NOT a safety net against pre-init image corruption** (lz4 incident, session 20); recovery floor = USB fastboot |
| Boot | v4.13 boots straight to network: auto-WiFi + SSH at boot, no USB needed; **startup screen on the panel from t≈0.75 s**; home auto-connect verified across multiple boots incl. hard power-cycles |
| Display | **debug screen live at 5 Hz ("R1Base v4.13"; r1walkie 0.3)** — 12 slots incl. battery (%, V, mA, °C), mic, IMU, buttons, WiFi/SSID, tailnet (⚠ the tailnet line lies when the underlay is gone — honest fix ships in v4.14); screen power policy dim 3 min / blank 10 min, wake on any input (`/data/r1distro/power.conf`, hot-reloaded); `splash shot` screenshots |
| Power | **reserve mode (v4.13)**: ≤50 % SOC → cpu0–3 offlined, vibration suppressed (`/tmp/reserve`), camera parked 90°; exit ≥55 %; four `reserve_*` knobs in power.conf; verified live. **Shutdown gesture (5 PTT clicks ≤3 s) user-verified 2026-12-18** — true power-off (RB_POWER_OFF accepted; VBUS re-ignition); code in repo btnw, ships in v4.14 |
| Console | live CDC-ACM gadget; root shell `uid=0`; marker-based runner `work/cons.py` |
| SSH | **dropbear on `0.0.0.0:22`**; ed25519 host key persists on `/data`; interactive shells work (devpts baked in) |
| Tailscale | **on tailnet as `r1` @ R1_TAILNET_IP** (tailscale0 /32); tailscaled 1.104.7 from `/data/tailscale/`, state on `/data`; supervised autostart; **re-establishes over a phone-hotspot underlay (verified: 0 % loss, RTT 64–418 ms relay-class)** |
| Time | RTC-seeded at boot + one-shot NTP (6f2) + `hwclock -w` write-back — verified since v4.4; RTC survives reboots |
| Logging | `/data/log`: kmsg tail + service stderr, 256 KB rotation — **kmsg capture unreliable (files can start mid-boot); netmgr writes dedicated `/data/log/wifi.log`** |
| Storage | `/data` = `mmcblk0p45` **f2fs rw** (~106 G free); **NOT NVRAM across hard power-cuts** — f2fs rolled back ~70 min of writes on 2026-12-18 (session 22); rule: `sync` after every config/tool write |
| WiFi | auto-joins "YOUR_SSID" at boot; **two networks configured** (home + "YOUR_HOTSPOT_SSID", distinct PSK hashes — identical hashes = the bug that cost the field test); `country=NL` set 2026-12-18 (regdomain; backup `wifi.conf.bak.pre-country`); `wifi-addnet` helper for single-network credential changes (hidden input, hash-only, syncs); **F5 hotspot join verified end-to-end** (session 22) |
| Network recovery | **v4.13's init.sh 6f3 watchdog is broken** (kill-without-reset + unbounded udhcpc → froze twice, sessions 21–22). Replacement `netmgr` (bounded ladder L1→L2→L3→exhausted-slow-retry, never reboots, SSID-change re-lease) **deployed live at `/data/r1distro/netmgr`, dormant since the 14:40 power cycle** — bakes into the v4.14 image |
| Self-flash | **proven via A/B switch** (latest: v4.13 → slot _b_, 2026-12-18, sha `e4612f97…`; the lz4-frame-format bootloop + fastboot recovery = session 20): write inactive → flip `para` priority (CRC-verified; target marked `0x9F`) → `reboot -f`. Tool `tools/ab_flash.py` |
| Recovery floor | stock `boot_a/dtbo_a/dtbo_b.bin` in `STOCK_BACKUP_DIR/dump/` (hash-verified) + USB fastboot (preloader → `FASTBOOT` bytes); the other slot (v4.12) on-device; **manual WiFi heal recipe via console** (session 21, proven 3×, ~15 s) |

## 2026-12-19 (session 25): v4.15 — the carried fixes ship in-image; liveness verified

Built (sha 892476f9…ef58c, 17,410,048 B), flashed slot b through the guarded flow (dry-run →
sha gate → read-back → switch → para verify), booted clean ~08:21. Content vs the v4.14 image:
the poller **liveness probes** (netmgr/chglim pidfile checks — pidof cannot see /bin/sh scripts)
and **netmgr v1.5** (route-aware health, bounded-DHCP route repair, 6-hourly lease renewal),
in-image instead of hot-swapped. The interim netmgr shim retired at this boot (verified gone).

**Liveness verified live:** killed netmgr at 08:22:35 → kmsg "netmgr: restarted by poller" at
08:22:43 (8 s) → new pid, state healthy. chglim HELD at 99 % across the flash cycle; auto-
connect via the 6f ip-link-up path; default route present; pstore preserving; honest tailnet
line `up`; gesture btnw in-image.

Slot map after this: **b = v4.15 (active), a = v4.14 (fallback)** — the fallback improved
rather than degraded (v4.12 was replaced by v4.14; v4.12 remains archived on the Mac).
The ghost-route gap is now closed natively: route loss → netmgr self-heal (~10 s); netmgr
death → poller resurrection (~8 s); lease lapse → 6-hourly renewal. Device and committed
source converge except the version bump + netmgr v1.5 in the clones (staged, uncommitted —
one sanitisation round + leak check + the user's go-ahead before push).

## 2026-12-19 (session 24): the ghost route — a silent 7-hour tailnet outage, caught by the honest screen line

Morning: the debug screen showed **tailnet: no route** — v4.14's honest indicator reporting a
real failure. USB-console diagnosis (tailnet SSH was dead): WiFi COMPLETED on the home SSID,
lease alive (R1_LAN_IP), tailscale0 still holding its address, netmgr "healthy" — but
**no default route**: `ip route show` carried only the LAN subnet plus tailscale0's peer
routes. Without it tailscaled cannot reach control/DERP, so the tailnet was silently dead.
tailscaled.log.1 corroborates the window: a storm of ~8,400 error lines/hour (map-update
"network is unreachable") from ~01:00 until the 07:56 repair, versus ~100/hour on the quiet
day before. dmesg shows zero WiFi link events and wifi.log zero netmgr actions in between —
**the deleter of the route is not provable retroactively** (no audit trail for `ip route
del`); it vanished between the 00:56 post-F2 verification and ~01:00.

Immediate fix: `ip route replace default via 192.168.1.1 dev wlan0` → tailnet instantly
healthy (SSH back at 07:57, screen `tailnet: up`, node online in tailscale status).

**netmgr v1.5** — the permanent fix for this failure class:
- the health check now requires COMPLETED **+ IPv4 + a default route** (`has_route` parses
  /proc/net/route; the old IPv4-alone check stayed blind for 7 hours);
- route loss → state `noroute <n>s` + a bounded udhcpc re-run every cycle until the route
  returns (udhcpc_helper's `addr replace`/`route replace` makes it idempotent), then
  RESTORED logged;
- **periodic lease renewal** (`renew_hours`, default 6): the one-shot boot udhcpc never
  renews and the home lease is 24 h — renewal keeps it from lapsing overnight.

Deployed at 08:03 to /data/r1distro/netmgr + hot-swap over the running /sbin copy. **The
flashed v4.14 image still carries v1 netmgr** — v1.5 plus the poller liveness probes bake
into the next image build.

**Self-heal verified live:** deliberate `ip route del default` at 08:03:28 → netmgr detected
8 s later, "NO DEFAULT ROUTE — repairing", udhcpc re-run, "DEFAULT ROUTE RESTORED" +
"RESTORED after 0s (route loss)" at 08:03:36 — tailnet ping 3–5 ms, zero human action. The
7-hour silent outage is now a ~10-second self-heal.

Ground rule 10 (dev-test plan): **has_ip ≠ reachable — network health checks must verify the
default route**, not just an address.

## 2026-12-19 (session 23): v4.14 = r1walkie 0.4 — built, flashed, F1/F2 verified; chglim charge ceiling; pstore alive; the nohup/timeout exec quirk

**v4.14 built + flashed (slot a, sha 729a5d67…0300ea, 17,408,000 B) + booted clean.** Integration: the 6f boot path brings wlan0 up first with a 60 s bounded window; the 6f3 freeze-prone watchdog is replaced by netmgr (bounded ladder, never reboots); the tailnet screen line is honest (mon reports `up` only with a tailscale0 address AND an underlay default route; `nuri`/`down` otherwise); pstore is mounted and records copied to /data/log/pstore every boot (console-ramoops-0.boot8 captured — the forensic gap open since stock is closed); netmgr/chglim launch via explicit /bin/sh. Queued for the next image build: poller liveness probes for netmgr/chglim via their pidfiles (pidof cannot see /bin/sh scripts — comm=sh).

**F1/F2 fault injection — both PASS on the image's own netmgr, no reboots** (full timelines in research/r1base-dev-test-plan.md §Results-log): F1 kill-suppliant healed in 35 s (L1 @20 s); F2 interface-down healed in ~45 s (L2 full reset @61 s, RESTORED @74 s). The v4.4 watchdog froze permanently on exactly these two inputs.

**Battery question (user): "4.4 V at 100 % — can we lower it?"** The 4.40 V CV is the MT6370's fixed profile: the charger sysfs `voltage_max` is vestigial (writes land as a boolean 1; pmu_charger's node is read-only) and only temperature-gated JEITA moves CV — too blunt to abuse safely. The right lever is never reaching the soak: r1metal's field-proven policy (charge to 80 % on computer power, hold, resume at −5) implemented as **chglim** (v4.14; power.conf keys charge_ceiling/charge_resume/charge_override/charge_enabled, hot-reloaded; transitions logged + synced). Kernel switch verified live: `echo "0 1" > /proc/mtk_battery_cmd/current_cmd` stops charging (status → Not charging), `0 0` resumes; persists across replug, resets on kernel restart. Verified: HELD at 99 % pre-flash and again by the image daemon post-boot. Wall chargers (UDC not configured) still charge to 100 %; override for field prep. Trade-off: a few % less usable capacity while docked-held, in exchange for the cell living at ~4.0 V instead of soaking at 4.4 V for hours; brown-out margin unaffected (the pack sags under load spikes, not at the ceiling).

**The nohup/timeout exec quirk (root-caused; explains an old incident):** busybox `nohup` and `timeout` cannot exec shell scripts on this kernel — ENOEXEC ("Exec format error") even for a valid `#!/bin/sh`, mode 755, on ramdisk or /data; bare `&` from ash and `sh script` work; ELF binaries are fine under timeout (so init.sh's `timeout 6 ntpd` etc. were always safe). Rule: launch scripts as `nohup sh script &`. Same root cause as the voltlog.sh "Exec format" workaround of Dec 17.

**xray final tally (ap9 data, 390 cycles 22:35–23:42):** 17 sightings (4.4 %), all ch 6 at −24…−29 dBm with two rotating BSSIDs — confined to one ~6-minute window (22:46:58–22:52:57; ≈46 % in-window detection), then ~50 min of total blindness. Synthesis: when the iPhone beaconss, the R1 sees it in roughly half the scans (R1-side dwell/scan-scheduling misses are real); after ~6 min idle the beacon itself stops (iOS hotspot timeout — "it times out after a while… can't prevent that"). Neither side is simply deaf. F6 dwell test armed via dwell-watch (2 h window from 01:10) — an associated client keeping the hotspot alive is the product-level answer.

**Device state after this session:** slot a = v4.14 (active), slot b = v4.12 (fallback); netmgr healthy in-image; chglim holding the docked cell at its ceiling; pstore preserving every boot; battery ~99 % on USB.

## 2026-12-18 (session 22): f2fs rollback, the hotspot mystery, gesture verified, netmgr v1, scan saturation

**f2fs rollback (the day's biggest surprise).** The field "restarts" were PMIC hard power-cuts; `/data`
lost ~70 minutes of writes to the last f2fs checkpoint: this morning's `wifi-addnet` credential fix
reverted on disk to the identical-hash bug, `roamtest.sh` + its log + pid vanished, wifi-addnet's
timestamped backup vanished. Boundary proven by a dropbear.log gap (last entry 08:23, next = the 09:56
boot); everything written before ~08:30 survived (power.conf 01:36, flash backups 00:46). Tooling root
cause: **no `sync` after writes.** Fixed: sync in wifi-addnet/wifi-join/roamtest; persistent
`/data/r1distro/wifi-addnet` copy (ramdisk-only deployments die on reboot); plan ground rule #8. User
re-added credentials 13:16 (backup + sync present ✓).

**Hotspot mystery — bench evidence + F5 end-to-end verification.** 13:21 scan: hotspot visible
(ch6/2437, −45 dBm, WPA2-PSK). 13:24: vanished while the supplicant actively scanned. 16:58–17:01:
blind. 17:02–03: visible again → **F5 test PASSED**: forced join → COMPLETED <15 s → DHCP
172.20.10.2/3600 → **tailnet ping to the Studio through the hotspot underlay: 3/3, 0 % loss, RTT
64–418 ms** (DERP-relay class — fine for notifications/PTT bursts, not bulk) → clean restore home.
iOS rotates the hotspot BSSID per session (harmless; matching is by SSID).
**User pushback accepted as working premise: the iPhone beacons continuously (Android + Tesla saw it
when the R1 didn't); stop attributing misses to the phone — R1-side reception is the investigation
subject.** xray logger (10 s scans): per-scan AP counts vary **9–18** with varying channel sets
(dwell-limited background scans while associated — normal in a dense area); sightings 22:46:58–
22:50:29 in bursts, blind 22:53–22:59+ (≥35 cycles); a 300-cycle run was in flight at handoff
(`/data/log/xray.log`). Scan levers: dwell-per-channel = firmware-fixed (no knob in wpa_supplicant
v2.12.2 + this driver); adjustable = country/regdomain (**`country=NL` applied 22:49**, backup
`.pre-country`, association recovered), bgscan cadence, disconnect → full-spectrum scans ⇒ **v4.14
target-search mode** (test plan §6).

**Shutdown gesture — implemented + USER-VERIFIED (project task board).** btnw ring buffer: 5 deduped
KEY_POWER presses within any 3 s → vibration feedback (reserve-gated) → kmsg line → `sync()` →
`RB_POWER_OFF` raw syscall (fallback `poweroff -f`; never reboot, never loop). User bench test
~14:38: kmsg line present, no "refused" line, device returned with `bootreason=usb` → **true
power-off** (MT6370 honours RB_POWER_OFF; VBUS re-ignition powers on). Hot-swap died with the power
cycle (ramdisk) — ships in v4.14. Negative test (4 clicks) not explicitly run.

**netmgr v1 — deployed (dormant at handoff).** Bounded recovery state machine replacing the frozen
6f3 watchdog: L1 supplicant restart / L2 interface reset (bounded wait + kill -9 fallback) / L3 radio
power-cycle (`/dev/wmtWifi` 0→1) / exhausted → slow-retry + loud logging, **never reboots** (user
decision); COMPLETED-without-IP → bounded udhcpc; SSID change → flush + re-lease (fixes the
stale-IP/tailnet-dark failure); every call `timeout`-bounded; hot-reload config
`/data/r1distro/net.conf` (bench-aggressive values in place; production defaults documented inside).
Ran healthy 13:37→14:40 power cycle. **F1/F2 fault-injection tests pending user approval** (a prior
attempt hit the consent gate — nothing run; gate timeout = stop, not retry).

**Also:** pstore/ramoops — the kernel cmdline HAS ramoops params (stock MTK inheritance:
`ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 …`) but our initramfs never mounts pstore →
panic/brown-out post-mortems currently impossible; v4.14 action: mount + copy records to /data.
Unattended DHCP lease change (~22:50, no visible udhcpc run — minor, unexplained).
`wpa_supplicant` (update_config=1) rewrote wifi.conf globals (`dik_cipher`/`dik` lines appeared) —
harmless; wifi-addnet preserves them.

## 2026-12-18 (session 21): field WiFi failure forensics — the watchdog freeze, manual heal, wifi-addnet

User took the R1 field-testing: never joined the iPhone hotspot, never rejoined home WiFi, two
restarts didn't help (car + Android + Tesla saw the hotspot fine). Tailnet dark ~34 min at first
check. USB-console forensics: uptime 22366 s; `wlan0 state DOWN`; `wpa_state=INTERFACE_DISABLED`;
**udhcpc (pid 2259) parent = 478 = the init.sh 6f3 watchdog subshell, frozen ~2 h on the unbounded
synchronous `udhcpc`** — the watchdog fired once and wedged; nothing retried afterwards, at home
included. Second defect: wifi.conf carried **identical PSK hashes** for both networks (WPA hashes
derive from password AND SSID → the hotspot entry could never authenticate). Third: the screen's
tailnet line lies (mon.c ~464-472: "up" whenever tailscale0 holds an AF_INET address, underlay or
not). **Manual heal recipe (proven 3×, ~15 s):** kill watchdog subshell + udhcpc + supplicant →
`ip link down/up` → fresh supplicant → COMPLETED in 6–8 s → `timeout 20 udhcpc` → lease → tailnet.
Built **`wifi-addnet`** (single-network replace by SSID, hidden PSK input, hash-only storage,
timestamped backup, live RECONFIGURE; contrast wifi-join = whole-config rewrite — never use it to
add a second network). awk replace logic fixture-tested (replace + append cases). roamtest 15 s
logger deployed for the field run. The watchdog fix itself = netmgr (session 22), ships in v4.14.

## 2026-12-18 (session 20): v4.13 = r1walkie 0.3 — reserve mode verified; the lz4 bootloop; A/B marking Model 1 proven

**Reserve mode (user spec: "cutting off the lower 50 % … no vibrate, no camera and only the slower
cores"):** enter ≤50 % SOC, exit ≥55 % (hysteresis knob); offlines cpu0–3; `/tmp/reserve` suppresses
vibration (btnw gates); camera parks 90°; four `reserve_*` knobs in power.conf, hot-reloaded.
Verified live (threshold 95 → `online=4-7` + flag; back to 50 → restored; kmsg ENTERED/EXITED
lines). **The lz4 incident:** ramdisk compressed with frame format (`lz4 -f -9`, magic `04224d18`)
→ kernel panics during decompression → **bootloop** (preloader `READY` spam, stale splash, dark
repeats). A/B did NOT save it: the flashed target was pre-marked `0x9F` → LK activates it
unconditionally, `tries` never count → recovery = user-entered fastboot → `fastboot flash boot_b`
with legacy lz4 (`-l -9`, magic `02214c18`) → healthy in ~20 s. Hardening: `pack_r1distro.py` now
ASSERTS the legacy magic. `mark_slot.c` comment corrected (it wrongly claimed "an early kernel panic
still falls back") — this incident empirically confirms **Model 1 (marked = trusted, no counting)**
of `docs/research/ab-rollback-semantics.md`. v4.13 image: 17,395,712 B, sha `e4612f97…`, slot _b_ active,
slot _a_ = v4.12 fallback.

## 2026-12-17/18 (session 19): the power-offs root-caused — IR-degraded pack, not capacity; reserve design

Two unexplained field power-offs (battery read >40 %, voltage "not that low" — user pushback that
drove the investigation). Evidence: gauge `charge_full`=1010 mAh vs 1000 design, cycle_count=1,
health=Good → **capacity intact**; kmsg.log.1 held exactly two successful boots (no crash records;
no ramoops/pstore wired). Controlled burns on battery with auto-abort: CPU-only (8× `yes`, 4 min)
SURVIVED (floor 3.404 V, −650…−770 mA, 47→62 °C); **CPU + camera stepper + vibration KILLED the
device at 56 %** — last trace `2672.75 3398000 -484300 56 35700 46200 1484000 846000`, minV 3.233 V,
minI −927 mA, sawtooth ~3.47 V@390 mA ↔ ~3.23 V@650–730 mA at 0.6–0.9 s period. Verdict: **high
internal resistance (~0.7–0.9 Ω) → terminal-voltage collapse → PMIC brown-out.** iFixit photo
(vision-analyzed) corrected the capacity story: cell `C1525A1-PT304747`, 1000 mAh design, FFC plug
connector (no soldering → replacement path exists; commercial sourcing UNVERIFIED). Thermal zones:
battery trip0 49 °C, CPU 117 °C — heat not implicated. Core offlining proven reversible (cpu0–3).
Mitigation shipped as reserve mode (session 20). PMIC cutoff threshold itself never directly
measured; the two original field deaths assumed same mechanism (unverified).

## 2026-12-12 (sessions 3–4): v4.2 networked boot → Tailscale tailnet → self-flash proven

**v4.2 is the image on slot _b_:** it boots straight to a networked state with no USB — init §6f reads
`/data/r1distro/wifi.conf` (PSK stored hashed by `wpa_passphrase`), wpa_supplicant associates
(`wpa_state=COMPLETED`), the static `/sbin/udhcpc_helper` applies the lease, dropbear serves :22. Build:
cpio 559 entries → lz4-legacy 8,350,907 B → `r1distro-v4.2-boot.img` **17,252,352 B**, sha256
`5f03f191…9f5f`. (WiFi-persistence detail + the `wpa_cli state`→`status` and BINFMT_SCRIPT/udhcpc rules:
skill `references/r1distro-build.md`.)

10. **Tailscale — on the tailnet as `r1`.** Static aarch64 `tailscaled`/`tailscale` (v1.104.7) extracted
    from the `tailscale/tailscale:stable` Docker image (no system-wide installs) → `/data/tailscale/`;
    **state file `tailscaled.state` on `/data`** so the node key survives reboots (no re-auth). Joined
    with a tailnet auth key → node **`r1` @ R1_TAILNET_IP** (tailscale0 /32), verified reachable +
    SSH-able from the Studio over the tailnet. Kernel notes: `/dev/net/tun` present (kernel mode, **no
    kernel rebuild**); no iptables → tailscaled falls back to nftables; tunneled IPv6 off. **wlan0 MAC
    randomizes every boot** (DHCP IP drifts `.137`→`.111`) — the tailnet 100.x address is the durable
    access target, never the LAN IP.

11. **Interactive SSH fix — devpts.** Dropbear auth succeeded but interactive sessions died with
    `PTY allocation request failed` — **devpts wasn't mounted at `/dev/pts`**. Fix:
    `mount -t devpts devpts /dev/pts`. Non-interactive (exec-channel) SSH worked regardless.
    **Runtime-only** — v4.3 bakes the mount into init.sh so it survives reboot.

12. **Self-flash from running Linux — ~~proven~~ CORRECTED, see session 5 below.** _The idempotent dd test below is a false positive: the eMMC hardware-write-protects the ACTIVE boot slot, so in-place dd does NOT work. The real wireless path is the A/B slot-switch documented in the 2026-12-13 session-5 section._ Fastboot is USB-only, so the only
    cable-free flash path is the device writing its own boot partition:
    - **Partition map:** the kernel exposes **no `partname` + no `/dev/by-name`** — boot partitions were
      found **by content**: scan every partition ≥ the image size for the Android `ANDROID!` magic
      (`41 4e 44 52 4f 49 44 21`), then sha256-match. Result: **`boot_b` = `/dev/mmcblk0p36`** (32 MiB,
      holds v4.2), **`boot_a` = `/dev/mmcblk0p22`** (r1metal, untouched fallback).
    - **`boot_b` came up `ro=1`** (Linux block-level read-only); boot_a was `ro=0`. It's a **soft flag** —
      `blockdev --setrw /dev/mmcblk0p36` clears it (ro→0); the kernel likely re-sets it each boot, so the
      flash routine always clears it first.
    - **Write path proven:** backed up boot_b → `/data/boot_b.v42.img` (sha256 verified), dd'd the
      identical image back (~127 MB/s), **read-back sha256 matched byte-for-byte** — idempotent, nothing
      changed. Linux can flash this partition over the network.
    - **Wireless loop:** push image over tailnet → `blockdev --setrw` → `dd` → read-back sha256 verify →
      `reboot`. Tool: **`tools/selfflash.sh`** (deployed to `/data/r1distro/selfflash.sh`; invoke via `sh`
      — BINFMT_SCRIPT off, shebang direct-exec would ENOEXEC). Safety: auto pre-flash backup, hash-verify
      gates the reboot, auto-restore on mismatch.
    - **Recovery floor unchanged:** r1metal on slot _a_ + stock backup; worst case = replug USB +
      `trig_flash.py`.

## 2026-12-17 (session 18): v4.12 — screen power policy (r1walkie 0.2) + scheduler/power survey

- **User ask (power saving)**: dim the screen after a few idle minutes (easy to
  configure), blank later; lower the CPU floor keeping the ceiling; WiFi
  power-save deferred until a USB-attached session; no core offlining.
- **Scheduler/topology survey**: MT6765, 8× Cortex-A53 (part 0xd03) in TWO
  frequency clusters — policy0 cpu0-3 900 MHz–2.2 GHz (capacity 1024), policy4
  cpu4-7 400 MHz–1.6 GHz (capacity 705). CFS + PREEMPT 4.19.191, `schedutil`
  governor on both policies; no per-policy EAS flag; no cgroups/task profiles;
  cpuidle rgidle (~1 µs) + mcdi (~300 µs, deep, enabled). No user thread pinned
  anywhere (only per-CPU kthreads); IRQs mostly unpinned (irq 5 → CPU2). Runtime
  ceilings sit below the hardware max (1909/1244 vs 2200/1600 — a vendor boot
  cap, left untouched).
- **CPU floors**: both policies' `scaling_min_freq` were ALREADY at the OPP-table
  minima (900000/400000) — nothing lower exists to set. v4.12 applies floors
  from /data/r1distro/power.conf at boot anyway (future knob; kernel rejects
  out-of-range values).
- **v4.12 screen power policy (r1walkie 0.2)**: btnw now also watches the touch
  panel (mtk-tpd, event3) and atomically stamps /tmp/input.act (CLOCK_MONOTONIC
  seconds) on ANY event from ANY input device. The poller re-reads
  /data/r1distro/power.conf every cycle (live edits): screen_dim_after=180,
  screen_blank_after=600, screen_dim_level=45 (0 disables a stage). Idle ≥
  dim_after → backlight 45; ≥ blank_after → backlight 0 AND telemetry+render
  pause (standby = zero spawns) while the poller loop + btnw liveness check keep
  running (btnw is the wake source). Any input → full brightness within ~200 ms.
  Backlight: /sys/class/leds/lcd-backlight/brightness (0–255).
- **Verified on device** (hot config dim=12 s / blank=30 s): wake-sim 45→255;
  idle 14 s → 45; idle 32 s → 0; blanked: poll.cycle advancing (loop alive) +
  splash.state mtime frozen (render paused); wake → 255 + render resumed
  (poll.cycle +10 per 2 s = 5 Hz); defaults restored (180/600/45). All klog
  transition lines present. Physical-button wake uses the same act mechanism as
  the press counting (proven); user confirmation pending.
- **Dark-episode resolution**: after the v4.12 flash reboot the device stayed
  unreachable ~15 min (screen dark, no USB, no tailnet). NOT a v4.12 hang: the
  successful boot's init log shows the new power block ran clean ("power.conf
  seeded" + "cpu floors applied"), pstore empty (no panic captured), and every
  service + tailnet came up ~10 s after boot. The device was off; USB insertion
  (VBUS power-on) at 21:47 brought it back — it now charges (+260 mA, 49%).
  Recovery path proven: USB CDC-ACM console (ttyGS0, init stage 4-5, before the
  suspect code) gives an interactive shell even if init hangs later. Non-
  deterministic (same slot booted fine afterwards) → hardware/PMIC/battery state
  suspected, not software. Slot b (v4.11) fallback intact.
- **Battery note**: idle draw on battery ≈ −350 mA is real; with the CPU side
  already at its floors, the backlight + WiFi radio are the dominant loads —
  dim/blank is the biggest standby lever so far. WiFi power-save remains the
  next candidate (deferred to a USB-attached session, user's call).

## 2026-12-17 (session 17): the "50% CPU" was a telemetry bug — v4.11

- **User report**: the debug screen showed cpu ~50–52% sustained; suspected a
  pinned thread.
- **Measurement** (3 s /proc/stat diff + per-process utime/stime diffs): the
  device was really at ~4% busy (95.6% idle, ≈0.3 cores: the diagnostic's own
  shell 5%, tailscaled 3.3%, poller shells ~3%). No pinned threads, no runaway.
- **Root cause (mon fast's cpu%)**: `tot = u + n + s + i + idle + …` while
  `idle = i + io` — the idle field `i` was counted twice, inflating tot by ≈ idle.
  On an idle device that converges to exactly ~50% ((2·idle − idle) / 2·idle),
  which is why the number looked pinned. True window deltas from the same
  capture: 4–5% busy.
- **Fix (v4.11)**: `tot = u + n + s + idle + irq + softirq + steal` (idle once).
  Container check: idle 2 s window reads 0% (old code: ~50%). On device: screen
  "cpu: 2%" vs raw diff 2.1% ✓.
- **loadavg**: the screen's ld matches reality; after boot it climbs from ~0
  toward the known ~12.7 vendor D-state equilibrium (11 sleeping MTK threads —
  session 13). Not a fault.
- Note: the device was on battery this session (~70%, −380 mA discharge while
  doing ssh + the 5 Hz screen + tailscaled).

## 2026-12-17 (session 16): v4.10 — "R1Base" version prefix + camera swivel motor control verified

- **User request**: show "R1Base" before the version number on the screen (clarity on
  which version line it is); question about camera-motor control.
- **v4.10**: init.sh writes "R1Base v4.10" to /etc/r1distro-version; splash passes it
  through as state[0] → the screen shows "R1Base v4.10" under the title, and the SSH
  query matches. Base version bumped (base-line rule: any image change = new base
  version). Flashed to slot a (active); slot b stays v4.9 as the n-1 fallback.
- **Camera swivel motor — control verified end-to-end** (corrects the session-14 note
  that called the ms35774 an unrelated "slide" motor with no control interface): DT
  `step_motor_ms35774` (compatible `relmon,ms35774`, status okay) IS the camera swivel;
  the driver exposes one rw attribute
  `/sys/devices/platform/step_motor_ms35774/orientation` — write the target angle
  (degrees, plain text), read back the current angle. r1metal's protocol
  (impshell/camera/swivel.rs + funcore/hw/camera/swivel.rs): FRONT=0°, PARKED=90°,
  REAR=180°; write only when different from current; poll the readback until reached;
  speed ~2460 µs/degree (6×410); timeout = 4 × (10 ms + |Δ| × 2460 µs). Live test:
  90 → 0 → 90 → 180 → 90, every readback confirmed (the camera physically moved
  through each position). No enable/power step needed — the driver handles its
  pdn/enn pinctrl on write.
- **Appliance implication**: the walkie gets real camera-direction control (r1metal:
  Front = "at whoever holds the device"); part of the hw/camera ingredient lift.

## 2026-12-17 (session 15): v4.9 — 5 Hz debug screen + iPhone hotspot in WiFi list

- **User request**: update rate 5 Hz; add the iPhone hotspot ('YOUR_HOTSPOT_SSID',
  same password as the home SSID) to the WiFi list.
- **5 Hz architecture** (the old ~2.1 s cycle could not shrink 10×):
  - `mon fast` — ALL cheap telemetry read in C as ONE pre-formatted 18-token
    line (mic from file, acc/gyro latest hub records, battery/charger, mem,
    CPU% delta, load, temp, uptime, /data, dropbear via /proc scan, tailscale0
    via getifaddrs). Poller: `set -- $(mon fast)` → zero awk, zero subshells.
    Two spawns per cycle (mon + splash) instead of ~15.
  - `mon mic` — slow tier ~1 Hz in the background (a measurement physically
    takes ~300 ms; 1 Hz is plenty for a level display).
  - **`btnw` — first resident base helper**: holds the evdev fds open forever
    (the kernel buffers every event — no press ever missed), counts KEY_POWER
    presses (100 ms dedupe across the duplicate reporters), tracks held state +
    wheel edges, fires the vibration pulse immediately on press, publishes
    /tmp/btn.state atomically (tmp+rename); the poller restarts it if it dies
    (pidof check every ~5 s). Replaces mon's evdev watch entirely.
  - **splash page-1 double buffer**: render draws to ring page 1 and pans to
    it — at 5 Hz the displayed page is never cleared-then-redrawn (no flash).
    Falls back to page 0 if the ring has no spare page.
  - **wifi slot now shows the SSID** (wpa_cli status, slow tier).
- **Verified**: poll cycle counter → exactly 5 Hz; acc z≈10053 upright
  (gravity); mic 1 Hz; btnw resident; both WiFi networks registered; capture
  clean (12 lines, nothing clipped).
- **iPhone hotspot added**: /data/r1distro/wifi.conf gained a second network
  block (the hotspot SSID, same PSK) — transformed entirely on-device; the
  password never left the device and never entered docs/repo/chat. Home SSID
  stays first (preference); the hotspot joins when in range. Backup:
  /data/r1distro/wifi.conf.bak. `wpa_cli reconfigure` applied live.
- **Three bugs found and fixed this session** (all in the first v4.9 build):
  1. `mon fast` segfaulted (rc=139): the CPU block reassigned `f` to
     /tmp/mon.cpu, closed it, then the trailing `if (f) fclose(f)` closed the
     same FILE* again — double-close use-after-free. Located with stage
     markers; **the fix was iterated in an ephemeral arm64 docker container
     (build + run `mon fast` there) — no flash cycle needed to find it**.
  2. `MemTotal:` never matched: strncmp compared 10 bytes but the literal is
     9 chars — the 10th (NUL) never equals the line's space. → 9.
  3. Battery status truncated to "Chargin": batst[8] cannot hold "Charging"
     (8 chars + NUL). → batst[16].
- **Flashed twice** so both slots ended on the fixed build: b active, a
  fallback; /data backups intact.
- **Versioning correction (user, same day):** the 4.x line belongs to r1base only —
  **the UI belongs to r1walkie and counts on 0.x**. The debug screen is UI → its feature
  line is **r1walkie 0.1** (first UI version), code temporarily hosted in r1base's ramdisk
  (base-side debug channel, works without the appliance); the base image stays v4.9.
  UI code ownership moves to r1walkie when the appliance takes over the UI.

## 2026-12-17 (session 14): debug screen round 2 — sensors, motor, button fix (v4.8)

- **User report**: the btn state never changed when the button was pressed; asked for
  the accel/gyro on the screen and the vibration motor coupled to the button; noted
  (from an exploded view) that the motor module may support more than on-off.
- **Button fix — root cause**: v4.7's mon sampled EVIOCGKEY once per ~2 s cycle with
  the evdev fds closed between runs — a short press ended between samples, and with
  no fd open the kernel drops the events entirely. **v4.8**: mon opens the evdev fds
  FIRST and holds them ~1.9 s of each ~2.1 s cycle (the kernel buffers events for
  open clients), then a watch phase drains + polls them; press edges counted with a
  100 ms dedupe (mtk-kpd and mtk-pmic-keys both report KEY_POWER); the poller
  accumulates a running press count on screen. **Verified**: the user's 6 presses +
  5 wheel edges during the build window were all caught (`btn: 6x up wh 5`).
- **Vibration motor — found and characterized**: DT `regulator_vibrator` (compatible
  `regulator-vibrator`) drives it from an **adjustable LDO: min-volt 2.3 V, max-volt
  3.2 V**, current limits 15 µA–15 mA — so **amplitude IS addressable** (the user's
  exploded-view hunch was right); frequency/waveform is NOT exposed by the interface.
  Control: `/sys/class/leds/vibrator` (LED class) — `brightness` 0–255 = level,
  `duration` = ms, `activate` = pulse trigger. A separate `step_motor_ms35774`
  (compatible `relmon,ms35774`) is bound but exposes no control interface — left
  alone. Button press → 120 ms pulse at level 200. Manual two-level test (255 vs 60,
  250 ms) sent for the user to feel the amplitude difference.
- **Accelerometer — r1metal's hub protocol, verified live**: write `0,0,20000000,0`
  to `/sys/class/sensor/m_acc_misc/accbatch` + `1` to `accactive`; `/dev/m_acc_misc`
  then yields 36-byte records (i64 timestamp, byte 9 = action — 0 = data — i32 LE
  x/y/z at 12/16/20, mm/s²); drain stale records first (they survive off/on), switch
  off after sampling. Device readings: z ≈ 9820–9830 upright — matches r1metal's
  test vector (`[-136, 9811, 50]` "standing upright"). The `accactive`/`gyroactive`
  read-backs are handles (1000 / 7505747), unchanged by our writes — data flows
  regardless. Chips per `/dev/sensorlist`: **ICM4N607** accel+gyro on the nanohub.
- **Gyroscope — slot present, values raw and UNVERIFIED**: same protocol via
  `m_gyro_misc`; at rest the hub emits action=4 records with zero words; records seen
  while the device was handled carried nonzero values, but the format/scale is
  unconfirmed (no ground-truth rotation test yet). Screen shows the raw words,
  labelled as-is. Follow-up: rotate-the-device capture to pin units/layout.
- **Screen**: 12 slots, 34 px rows (y 192 + i·34, last row ends 590 < 632 bar):
  storage/ssh/wifi/tailnet, bat, mem, cpu, mic, **acc**, **gyro**, **btn (count)**,
  up+chg. Capture-verified: clean, nothing clipped.
- **Flashed v4.7@a → v4.8@b** (gates green, poll-1); fallback a = v4.7, `/data`
  backups intact.

## 2026-12-17 (session 13): debug screen (v4.7) + r1walkie versioning policy

- **User feedback on the v4.6 screen**: make it a real debug screen — free memory,
  CPU, battery/charger stats (V, mA), mic level, sensors, the button. Also:
  **r1walkie versions start at 0.x** for development; 1.0+ only once the full
  expected functionality works well. (Base r1distro keeps its own v4.x line.)
- **Device survey**: `/sys/class/power_supply/battery` exposes capacity, voltage_now
  (µV), current_now (µA), temperature, status, health, cycle_count; charger node
  `mt6370_pmu_charger` (online/type); thermal zones found by name (mtktscpu etc.);
  input: event0 mtk-kpd + event1 mtk-pmic-keys (KEY_POWER duplicate reporters),
  event2 och1970 wheel, event3 touch. busybox has awk/cut/sed.
- **v4.7**: screen grows to **10 slots** (compact 38 px rows) + new `splash multi`
  mode (all slots in one redraw per cycle). New static helper **`mon`** (work/mon.c):
  one-shot mic peak + button/wheel state, printed as key-value lines. The mic path
  is r1metal's on-hardware-verified sequence ported to C (mixer.rs ioctl structs
  with `_Static_assert` size pins; card.rs 5-control ON / 2-control OFF; pcm.rs
  hw-params recipe: 48 kHz mono S16, period 1024 × 8, RW_INTERLEAVED); the mic is
  switched ON only for the ~85 ms measurement, then OFF again. Buttons via
  EVIOCGKEY (true held state, duplicate reporters merged); wheel via non-blocking
  edge drain. The init 6g2 poller now runs every 2 s: mon + /proc + sysfs in shell,
  one `splash multi` redraw.
- **Flashed v4.6@b → v4.7@a** (all gates green; old slot a = v4.5 backed up,
  sha256 `8f41660b…0bfade`); **poll-1 recovery**. **Verified on device**: all ten
  lines live — `bat: 99% 4.38V +42mA Chg 32C`, `mem: 3.6G/3.8G`,
  `cpu: 0% ld 6.52 35.4C`, `mic: peak 172` (stable noise floor across calls;
  r1metal's silence threshold is 64, so this is real mic data), `btn: up wh 0`,
  `up: 0:00 chg: USB`; `splash shot` → fbshot.py → vision check: clean 10-line
  layout, nothing clipped.
- **Observation → resolved (same day)**: loadavg sits ~12 while the CPU is
  near-idle. Cause: **11 MTK vendor kernel threads sleep forever in D-state
  polling loops** (msleep is TASK_UNINTERRUPTIBLE and loadavg counts it):
  display (`ddp_irq_log_kth`, `disp_check`), `decouple_trigger`, `typec_attach`,
  `ccci_poll1`, `ipi_cpu_dvfs_rt` (sspm_ipi_recv_wait), `gauge_coulomb`,
  `battery_update`, `power_misc`, `charger_routine`, `hyn_touch`. All are kthreadd
  children — none are ours (our userspace: ~15 sh/sleep + dropbear + tailscaled +
  wpa_supplicant). Stock Android shows the same number (same kernel/drivers); the
  6.52 seen on the v4.7 screen was the post-boot ramp (screenshot at uptime 0:00 —
  loadavg converges over ~5–15 min). Harmless, no action taken; CPU% remains the
  true utilisation signal, and an ld spike above ~15 would mean real work.
  Side discovery: the R1 does carry an accel/gyro (nanohub: `accel_polling`,
  `gyro_polling` threads, 3 iio devices) and a haptic motor driver
  (`m35774_step_mot`) — future sensor-slot candidates.
- Fallback chain now: a = v4.7 (active) / b = v4.6 / `/data` backups of both
  pre-flash slots.

## 2026-12-17 (session 12): screen feedback cycle — live status + battery + screenshot mechanism (v4.6)

- **User saw the v4.5 screen** (first visual confirmation): rendering perfect (orientation,
  glyphs, colors — verified via an fb capture), but states froze at their boot values and
  there was no battery indicator. `/tmp/splash.state` proved all four boot-time updates
  HAD fired — the gap was post-boot liveness, not the slot mechanism.
- **v4.6 fixes**: init.sh stage **6g2 — status poller** (pure shell, 60 s cycle, no new
  binaries): battery from `/sys/class/power_supply/battery` (slot 4, e.g. "battery: 83%
  (Charging)"), tailnet slot promoted/demoted as tailscale0 gains/loses its inet (slot 3),
  wifi state mirrored from the supplicant (slot 2). splash: NSLOTS 4→5 + **`shot` mode**
  (dumps the displayed page as PPM P6 — the screenshot mechanism) + `work/fbshot.py`
  (PPM/raw → PNG, stdlib only).
- **Flashed v4.5@a → v4.6@b** (`ab_flash.py --backup --yes`, all gates green; old slot b =
  v4.4 backed up, sha256 `ac831682…c9d19a`); **poll-1 recovery**. Verified end-to-end:
  state file shows `tailnet: up` + `battery: 83% (Charging)`; on-device `splash shot` →
  PPM → `fbshot.py` → PNG → vision check: all five status lines render correctly.
- **Tooling note**: dropbear has no sftp-server — `scp` fails ("Connection closed"); use
  the `ssh 'cat file' > local` pattern (as `ab_flash.py` already does).
- Fallback chain now: b = v4.6 (active) / a = v4.5 / `/data` backups of both pre-flash slots.

## 2026-12-16 (session 11): v4.5 FLASHED — startup screen verified on device; marking docs corrected

- **Wireless flash v4.4@b → v4.5@a** (`tools/ab_flash.py --backup --yes`): every gate green —
  staged sha, slot-a backup (`/data/r1distro/backups/mmcblk0p22.20261216T225711.img`, sha256
  `c6c3cea58254169f8a4ca189898c319c20763ab73a8c18ced57343519a2d051c`), write + read-back sha
  (`cb9f9466…4175`), para switch + read-back, `reboot -f`. **Device back on poll 1: slot=a,
  v4.5, tailscale up.** Pre-flash boot reason was `PowerKey` (user-initiated; no panic).
- **Startup screen verified on device** (fresh ring, checked within minutes per the session-6
  rule): kmsg shows the backlight sysfs write reaching the PWM driver —
  `disp_pwm_set_backlight_cmdq: level_1024 = 1023 … backlight is on (1023)` — and
  `[init] splash: startup screen up (/dev/fb0, spleen-12x24)` at t≈0.75 s. fb draw + font load
  + pan all succeeded; services healthy (wifi COMPLETED, ssh up, tailnet up, log rotation live).
  The panel *content* itself is user-eyeball verification — everything machine-checkable passed.
- **Marking-docs correction** (appliance plan §4 + failure matrix, corrected in place): the plan
  had repeated the ab-rollback research's "never pre-mark successful=1" recommendation, but
  session 7 empirically falsified fresh-target marking (LK skips an unmarked prio-15 target and
  zeroes its info byte), so `ab_flash.py` marks the target `0x9F` — the pattern proven in both
  wireless activations. Trade-off (tool docstring): a PRE-INIT kernel failure gets no guaranteed
  auto-rollback under the marked=trusted model — mitigated by the read-back sha gates, the
  unchanged pre-init surface, and the USB/fastboot floor. Session 9's "post-boot marking covers
  kernel flashes" line is superseded by this entry.
- Docs updated: header/TL;DR/current-state → v4.5 (the state table had been stale at v4.3 since
  session 5); public README version line; appliance-plan §4 + matrix.

## 2026-12-16 (session 10): startup screen on the base — v4.5 (splash helper)

- **v4.5: panel startup screen.** New static helper `work/splash.c` (aarch64
  musl-static, 66,912 B, ephemeral-docker build via `work/build-splash.sh`):
  draws a boot-status screen on the ili9883 panel via fbdev — title + version +
  4 status slots (storage / ssh / wifi / tailnet), Spleen 12x24 PSF2 font
  (BSD-2, Frederic Cambus — license vendored in `work/spleen/`), loaded at
  runtime from `/etc/spleen-12x24.psfu`.
- Geometry from r1metal's proven fb.rs constants (480x640, 32 bpp; channel
  offsets read from the kernel at runtime, not assumed; 3-page ring — page 0
  drawn and panned once). PSF2 parser verified on the host against the real
  font file (glyph 'R' dumps correctly oriented; unicode table flag=1,
  512 glyphs, header 32). Failure policy: any fb/font problem → stderr + the
  boot continues (stage 2b logs a kmsg warning).
- init.sh: new stage **2b** (waits for /dev/fb0 via mdev with an mknod
  fallback, then `splash boot <version>`) + `splash_slot` hooks at the 6a/6e/
  6f/6g decisions. One-shot renderer, state in /tmp/splash.state — no resident
  process, no tear. `splash off` (FBIOBLANK + backlight 0) reserved for the
  appliance handoff (future stage 6h).
- **Watchdog correction** (fixes session 9 + the appliance plan): the
  bootloader DOES leave the hardware watchdog armed and init.sh feeds it every
  5 s (stage 3) — the earlier "no hw watchdog in our config" claim came from a
  config-file search that matched nothing and was wrong. The appliance-protection
  conclusion is unchanged (a hang can't reboot the box) because init feeds the
  watchdog regardless of appliance state.
- **Image built, not yet on device**: `bootimg/r1distro-v4.5-boot.img`
  (17,295,360 B, sha256 `cb9f9466020f5197d28c8d596e13b069cd81500b8b61469e8fe79d9d66094175`;
  cpio 561 entries, ramdisk lz4 8,393,164 B, kernel/dtb/cmdline byte-identical to the
  r1metal base). Flash + on-panel verify pending. Version marker bumped to v4.5.

## 2026-12-16 (session 9): appliance plan — Rust decided; daemon lives on /data + boot-failure protection

- **Decision: Rust** for the v1 appliance daemon (static `aarch64-unknown-linux-musl`, ephemeral
  docker build) — lifts r1metal's opus / sound-policy / input modules verbatim (reuse map §v1 set)
  instead of hand-porting ~18k LOC.
- **Placement: /data**, not the ramdisk — appliance updates become scp + service restart (no A/B
  cycle); base (boot image) and appliance evolve independently; /data survives boot flashes.
  Boot integration = init.sh stage 6h (after tailscale 6g), gated on DATA_OK + absent DISABLED
  sentinel, supervised like 6e/6g.
- **Boot-failure protection** (plan: `docs/research/r1walkie-appliance-plan.md`): a userspace appliance
  cannot bootloop the device (it starts late, and the bootloader-armed hardware watchdog is fed by
  init every 5 s regardless of appliance state — a hang can't trigger a reboot); crash-loop
  auto-disable via a start-marker sentinel that
  survives hard reboots; safe-update protocol (sentinel before swap, health gate clears it);
  kernel layer already covered by LK retry cap (~7 attempts → unbootable → other slot) + post-boot
  slot marking (6a2); software fastboot entry (RESTART2 "bootloader", ~9 s, no user action) means
  a button is never required to reach fastboot. Only physical button: KEY_POWER (PTT, dual-reported);
  optional spike: hold-button safe-mode boot (early evdev availability unverified).

## 2026-12-14 (session 8): hardware proper-use audit — what the platform can actually do

**Full report: [docs/research/hardware-proper-use-audit.md](docs/research/hardware-proper-use-audit.md).**
Key verdicts, all from live-device probes + the authoritative kernel config:

- **Audio: the platform is complete in-kernel** — card 0 with 34 PCM streams, MT6357 AFE +
  AW87xxx amp verified loaded. The SoC is deliberately DSP-less (no tunnel/voice wakeup), so
  driving ALSA directly from userspace is the proper path, not a shortcut; exact mixer init
  sequences are documented for reuse.
- **Display: fbdev is the platform's interface** — `CONFIG_DRM` was dropped together with the
  GPU (closed userspace only); fb0 triple-page + zero-copy page-flip is live, and the kernel
  console already paints onto the panel.
- **GPU: correctly skipped** — stock is an opaque single-ioctl vendor DDK + closed bionic UM;
  measured software-render cost ~25% of one little core / ~3 mW. Mainline MT676x port with
  working GE8320 + Mesa Vulkan exists as of Nov 2026 (single maintainer) — watch item only.
- **Live hidden gems**: hardware H.264 enc+dec + JPEG encoder (`/dev/Vcodec`, `/proc/mtk_jpeg`,
  register sequences reverse-engineered from stock libs without vendor code), camera ISP +
  swivel-motor sysfs, sensor hub (accel/gyro), battery gauge via power_supply, ION + ~329 MB CMA.
- **Input complete**: touch (CST328), hall wheel, dual KEY_POWER — with PTT semantics
  documented (hold ≥382 ms, record-from-press-down).
- **r1metal is GPL-2.0-or-later** (matching this repo's license): its codec suite and
  sound-policy crates are reusable under GPL, with the attribution obligations listed in its
  `docs/credits.md`. Ingredient catalog: [docs/research/r1metal-reuse-map.md](docs/research/r1metal-reuse-map.md).
- **Zero kernel changes are needed for an appliance** — every capability above is userspace on
  the verified base.

## 2026-12-13/14 (sessions 6–7): research integrated; v4.4 on-device — and the fresh-target strategy falsified on hardware

**Session 6 integrated two research reports (A/B rollback semantics, time-sync feasibility)
and a published-source audit; session 7 shipped v4.4 — one-shot NTP + RTC write-back, service
supervision (dropbear `-F -E` restart wrapper, tailscaled wrapper, WiFi watchdog), and
persistent logging (`/data/log`: kmsg tail via `cat`, service stderr, 256 KB cap + rotation).
Boot → networking complete: 8 s.**

- **The fresh/unmarked target activation strategy recommended by the rollback research was
  falsified on hardware** (first v4.4 attempt): LK skipped the unmarked prio-15 target
  (`0x0F`), booted the marked lower-priority slot, and zeroed the unmarked info byte at boot
  (`0x0F` → `0x00`, promoting the booted slot to `0x9F`). Corrected strategy: **marked target
  `0x9F`** — activated in both wireless directions; `tools/ab_flash.py` updated and
  `docs/research/ab-rollback-semantics.md` carries an empirical-correction banner. The
  "unmarked slots boot" evidence came from `set_active`-created state (USB flow) that manual
  32-byte writes do not replicate. Separately: `bootreason=kernel_panic` labels ANY forced
  restart — it is not panic evidence.
- **Time sync verified end-to-end**: the RTC written back at first NTP sync survived a reboot
  (next boot's seeded clock within ~5 s of true), one-shot `ntpd -nq` stepped from the first
  peer in ~7 s, `hwclock` == system after sync.
- **busybox gotchas**: the `read` builtin fails (rc=1) on `/dev/kmsg`; `cat /dev/kmsg` streams
  correctly (replays the ring from seq 0, then follows live) — used by the log tail. dropbear
  logs to syslog by default (none runs in the initramfs) → `-E` is required for stderr capture.
- **aw87xxx amplifier probe confirmed** on the fresh ring: chipid read OK, firmware-load path
  entered, `i2c_probe: succeed` @ 0x58, codec controls created — the audio hardware path is
  verified; remaining appliance work is userspace-only.

## 2026-12-13 (session 5): v4.3 running — wireless A/B self-flash PROVEN in BOTH directions

**The R1 runs our distro v4.3, flashed entirely over WiFi/tailnet — no USB.** First
cable-free OS flash of this device. It also **corrects the session-4 "self-flash proven" claim**, which
rested on an idempotent dd test that could not detect the real constraint.

**The correction — the eMMC hardware-write-protects the ACTIVE boot slot.** Writing the running system's
own boot partition is silently rejected: `dd` exits 0 (page cache) but dmesg fills with
`msdc0: … write protection violation` and the read-back hash is unchanged. `blockdev --setrw` clears only
the SOFT ro flag; it does NOT lift the hardware protection, and there is no userspace knob for it. So
"write boot_b while booted from boot_b" cannot work.

**The working method — A/B slot-switch (the standard OTA pattern):**
1. Only the *active* slot is protected; the **inactive** boot slot is fully writable — and this is
   **symmetric, proven in BOTH directions**: wrote v4.3 to `boot_a`/p22 while booted from p36 (b→a),
   then wrote v4.3 to `boot_b`/p36 while booted from p22 (a→b, via `ab_flash.py`) — zero WP violations
   each time, read-back sha matched. The WP tracks the *active* slot, not a fixed partition.
2. `para` (`/dev/mmcblk0p2`) holds the slot control block and is **always writable** (r1metal's
   `mark_booted` rewrites it every boot). Layout @ +0x800, 32 bytes: magic `BCAB` @[4:8] (le32
   `0x42414342`), slot_count @[9]&7, per-slot info byte @[12] (a) / [14] (b) — prio = low nibble, tries =
   bits 4–6, successful = bit 7 — crc32 @[28:32] LE. **CRC is standard zlib CRC-32**, verified against
   both the live block and r1metal's STOCK test vector before anything was written.
3. LK boots the **successful slot with the highest priority** (verified: prio 15 beats prio 14; flipping
   the nibbles switched the boot slot).
4. So: **write the image to the inactive slot → flip `para` priorities (target 15, other 14, both
   successful) → `reboot -f`.** The old active slot stays an automatic fallback; USB fastboot is the
   recovery floor.

**`reboot -f` is mandatory.** A plain `reboot` is swallowed on this device (orderly-shutdown path hangs;
uptime never resets, the box stays up). The forced reboot syscall works.

**Proven end-to-end (2026-12-13):** v4.2@slot-b → wrote v4.3 to slot-a (p22) → flipped para (a prio 15 /
b prio 14, CRC verified) → `reboot -f` → device returned on the tailnet running **v4.3 from slot _a_**,
with v4.3's init having auto-mounted devpts (interactive SSH/PTY works, `/dev/pts/0`) and autostarted
tailscaled. Fully wireless, no Mac touched.

**Tool: `tools/ab_flash.py`** (host-side, over tailnet/SSH) — automates the whole flow with a read-back
sha256 gate at every step: detect active slot → write inactive slot → verify → build + write the
CRC-correct switch block → verify → `reboot -f` → poll for recovery → confirm the booted slot.
`--dry-run` validates all reads/logic without writing. **Live-verified 2026-12-13 (a→b):** flashed v4.3
into slot _b_ → the device came back `slot=b / version=v4.3` at poll 1, proving the tool end-to-end
**and** the a→b write path (WP symmetry). The
device-side `tools/selfflash.sh` remains a single-slot write+verify primitive, but its default target was
the *active* slot (WP-locked) — `ab_flash.py` is the real wireless path.

**Current slot state:** **both slots = v4.3**; active = _b_ (prio 15), fallback = _a_ (prio 14) after the
2026-12-13 a→b verification — the active slot alternates with each flash (read `/proc/cmdline`). The
r1metal formerly on slot _a_ is **overwritten** (user-authorized 2026-12-13: "you don't need to secure
r1metal … if it fails we can always go back to fastboot"); v4.2 survives only as `/data/boot_b.v42.img`
+ the stock backup. Note `mark_booted`/`mark_slot`
re-mark + re-CRC the control block at every boot, so the live block's bytes (and CRC) drift from what was
written — always read the live block, never assume.

## 2026-12-12 session 2 — networking + remote access (v4 → v4.1)

**Milestone: persistent SSH + self-marking A/B boot.** v4 was flashed to slot _b_, two bugs were
found + fixed, the image rebuilt as **v4.1**, and reflashed. Both fixes verified live at boot.

1. **Software fastboot entry (replaces the preloader-catch).** From a running distro,
   `reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader")` makes the 4.19 kernel hand LK the bootloader
   mode → LK comes up in fastboot (`0e8d:201c`) **by itself in ~9 s**. This is r1metal's own
   `Power::Bootloader` (`crates/impshell/src/sys/mod.rs:427-444`). **No preloader serial catch, no
   cable unplug, no user action.** `work/reboot_bootloader.c` (static aarch64, 66,912 B) does it;
   pushed to `/tmp/reboot_bootloader`. The old warm-reset "latch + cable event" trick (2026-12-11
   #4) is obsolete for warm states. Worst case if a kernel ignored RESTART2 = a harmless warm reboot.

2. **Flasher: `tools/trig_flash.py`.** Verifies image sha256 → triggers RESTART2 → polls `fastboot
   devices` → `getvar` sanity → `flash boot_b` (OKAY-gated) → `set_active b` → `reboot`. Aborts
   without rebooting if any write isn't OKAY. `r1 flash` itself is unusable for us (it builds
   r1metal's own image + writes the *inactive* slot). The benign `Fetching super … unknown command`
   line that precedes `Sending boot_b OKAY` is a super-partition probe, not a command we issue —
   harmless (seen on every flash; the write + boot both succeed).

3. **mark_slot bug — scrubbed search key.** Our `/sbin/mark_slot` (C port of r1metal's `mark_booted`)
   reads the slot from `androidboot.slot_suffix=` on `/proc/cmdline`. The source's **string literal had
   been rewritten to `"***"` by a content-scrubber** in the toolchain, so the compiled binary searched
   cmdline for `***` → "no slot_suffix in cmdline" every boot → slot _b_ never marked → fallback armed.
   (The cmdline *did* carry `androidboot.slot_suffix=_b`.) **Fix:** assemble the key from **individual
   char literals** (`{'a','n','d','r',…}`), which never form a scrubber-matchable secret-shaped string.
   Verified on device: `slot 1 marked successful info=6f->9f crc=2f61002e`; para byte[14]=`0x9f`.
   **Slot _b_ now marks good at every boot — the fallback net is permanently disarmed.**

4. **dropbear bug — missing libskarnet.** Alpine's dropbear (dynamic) needs `libutmps.so.0.1` →
   **`libskarnet.so.2.16`** (skalibs-libs pkg), which was never staged → dropbear died instantly at
   launch. (init's "listening on :22" log was unconditional/optimistic — it logged right after the
   `&` fork, so the log lied.) **Fix:** stage `libskarnet.so.2.16` (Alpine 3.25.0, matches libutmps'
   required soname) into `/usr/lib`. dropbear now runs + listens on :22. Note: wpa_supplicant,
   mark_slot and wifi_power are all **static** — no runtime lib deps. Lesson: any dynamic binary must
   ship its full `.so` closure; `LD_TRACE_LOADED_OBJECTS=1 <bin>` on-device reveals missing deps.

5. **SSH keys.** 4 public keys baked into `/root/.ssh/authorized_keys` (0600, dir 0700): Mac Studio
   (ecdsa-nistp256 + rsa-3072) and MacBook (rsa-4096 + ecdsa-nistp256), **read directly via the
   `device=user` bridge** (no pasting). Runtime override: `/data/r1distro/authorized_keys` is
   **appended** (init.sh §6d uses `>>`, not `>`). Host key: ed25519 generated on first boot,
   **persists on `/data`** (so clients see a stable key across reboots).

6. **v4.1 build + reflash.** Baked fixed mark_slot + libskarnet into `initramfs/root`, rebuilt:
   cpio **15,196,160 B / 554 entries** → lz4-legacy **8,065,774 B** (magic `02214c18`) →
   `r1distro-v4.1-boot.img` **16,967,680 B**, sha256 `567cd511dc3d51bef82c69fcbc66b91fb2cdcb5b5c37c32af86774c78ffda30b`
   (fits 32 MB; pack self-test `parse(base).to_bytes()==base` True + re-parse OK). Reflashed slot _b_
   via trig_flash; v4.1 boots, marks slot good, dropbear live. **Both fixes persistent.**

## 2026-12-12 session 2b — WiFi bring-up: wpa_supplicant fixed, scan verified

**The WiFi path is verified end-to-end (radio → supplicant → scan).** Two blockers were found +
fixed, then a live scan confirmed the radio works. The fixes are in the running device's tmpfs + the
image source; they become persistent at the next reflash.

7. **wpa_supplicant is *not* static — it was missing its `.so` closure.** The earlier assumption
   ("wpa_supplicant is fully static") was **wrong**. Alpine's wpa_supplicant (v2.12.2) is dynamic +
   died at load: `Error relocating … genlmsg_put / dbus_bus_get / SCardDisconnect: symbol not found`.
   `ldd` gave the closure: **libnl-3, libnl-genl-3, libpcsclite, libdbus-1** (libcrypto/libssl/libc
   were already present); all four depend only on libc — a clean closure. **Fix:** staged the four
   (soname-named) into `/usr/lib` — pushed to the running device (tmpfs) + **baked into
   `initramfs/root/usr/lib/`**. `wpa_cli` (libc only) + `wpa_passphrase` (libcrypto) were already fine.
   On device: `Successfully initialized wpa_supplicant`, resident, no relocation errors. **Lesson
   (same as dropbear): verify a dynamic binary's full `.so` closure before assuming it runs —
   `LD_TRACE_LOADED_OBJECTS=1` / `ldd`.**

8. **`-f` is not a wpa_supplicant flag — wifi-join + init.sh had a latent bug.** Both `wifi-join`
   (lines 34, 73) + `init.sh` (line 185) passed `-f"$WPA_LOG"` to "log to a file." wpa_supplicant has
   **no `-f`** (logging is stdout/syslog) → it printed usage + exited; the `2>/dev/null` hid it, so
   auto-connect + join would have failed **silently**. Never caught — wifi-join had never been run.
   **Fix:** removed `-f…` from all three (source); wpa_supplicant now runs `-B` + a ctrl_interface,
   driven by `wpa_cli state` polling (the file log was only a debug aid).

9. **Live scan verified the radio + driver.** `wpa_supplicant -B -Dnl80211 -iwlan0 -C…` + `wpa_cli
   scan` + `scan_results` → home AP **"YOUR_SSID" @ -37 dBm** (2.4 GHz, WPA2-PSK+SAE), +2 more
   YOUR_SSID radios + NEIGHBOR_AP_SSID. Proves radio → gen4m nl80211 → wpa_cli all work.
   **Association is the only step left — it needs the user's PSK.**

## 2026-12-12 session — our own OS boots to a root console (v3)

**Milestone: our distro (v3) boots to a root shell on slot *b*.** `uid=0`, `/ #` prompt,
`Linux (none) 4.19.191-r1metal #754 SMP PREEMPT … aarch64`. USB product "r1 distro console"
(`/dev/cu.usbmodemr1_distro_v2*`, idVendor 0x1d6b, serial `r1-distro-v2`). r1metal stays the fallback
on slot *a*. No boot loop, no fallback — the A/B net held while we iterated.

1. **Boot-loop root cause: `CONFIG_BINFMT_SCRIPT` is OFF.** r1metal's `kernel/config.changes`
   (line 205) disables it, **overriding** `kernel/config` (line 719 `=y`). So a `#!/bin/sh` `/init`
   got **ENOEXEC** — pstore showed `Failed to execute /init (error -8)` → `/bin/sh` fallback →
   `Attempted to kill init!`. This killed both the p0-419 loop and the first v2 flash. **Fix without
   a kernel rebuild:** `/init` is now a **copy of the busybox ELF** (binfmt_elf execs it → busybox
   `init` applet reads `/etc/inittab`); the bring-up logic moved to `/init.sh`, *interpreted* by
   `/bin/sh` (busybox `sh`) via the inittab `::sysinit:` line. An interpreted script never needs
   BINFMT_SCRIPT — only a kernel-`exec`'d `#!` file does.

2. **Ramdisk must be LZ4-legacy.** The flasher validates the ramdisk framing and rejects gzip
   (`not an LZ4 legacy stream`). Format (`crates/image/src/lz4_legacy.rs`): magic `0x184C2102`
   (little-endian `02 21 4C 18`), then repeating `[u32 LE block_len][LZ4 block]`, 8 MiB blocks.
   `lz4 -l -9` (CLI v1.11.1) produces exactly this; round-trip verified byte-identical.

3. **cpio built in Python** (`work/build_cpio.py`) to match r1metal's `crates/image/src/cpio.rs`
   byte-for-byte: newc `"070701"` + 13×8-uppercase-hex fields, bare paths (no `.` entry), nlink=2 for
   dirs, align-4 after name+data, `TRAILER!!!` + pad-512. Embeds the `dev/*` char nodes (console,
   null, kmsg, zero, full, tty, ttyGS0, watchdog) so the kernel finds an initial console.

4. **Console flood diagnosed + fixed.** A `cat /dev/kmsg > /dev/ttyGS0` stream in init re-dumped a
   burst of `[USB_ACM] acm_complete_set_line_coding` messages → ~276 KB in 2 s. The ring buffer was
   healthy — it was the **stream**, not a driver loop. **Removed the stream** from init.sh (kernel log
   now via `dmesg` on demand).

5. **A/B slot-marking (now resolved — see session 2 #3).** `para` = **`mmcblk0p2`**. Live control
   block @`0x800`: magic `BCAB` @4, slot_count 2, crc32 over bytes[0..28]. Slot *a* info `0x9e`
   (good); slot *b* was `0x6f` (unmarked, tries≈6). Marking slot *b* good = info `0x6f`→`0x9f`, crc
   `2f61002e`. **Now done automatically at every boot by `/sbin/mark_slot`.**

6. **Networking — all three paths mapped** (user chose **WiFi + Tailscale**):
   - **WiFi (MediaTek gen4m):** hardware + firmware + kernel support present; radio power-on is a
     multi-ioctl sequence on `/dev/wmtdetect` + firmware-patch ioctls on `/dev/stpwmt` + write `ON`
     to `/dev/wmtWifi`. Implemented as **`work/wifi_power.c`** (static aarch64) — **validated on real
     hardware** (`wlan0` appears, chip `0x6765`, patches applied). wpa_supplicant (static) for WPA.
   - **Cellular:** modem present (`/dev/ccci_*`, `ccmni0..20`) but needs SIM + APN. Not pursued.
   - **USB network (NCM):** r1metal's gadget exposes `ncm.usb0`; would give network over the cable
     but keeps the USB cable. Not chosen.
   - **Tailscale viable** (`/dev/net/tun` present, kernel-mode TUN). tailscaled not yet staged.

## 2026-12-11 session — foundation findings

1. **r1metal boots and runs correctly on this device.** Kernel 4.19.191-r1metal #754, 215 device
   nodes created / 0 failed, full thermal policy applied, userspace (r1metal 0.2.0) starts. The
   foundation question — "does r1metal work here?" — is answered: **yes**.

2. **The "silent boot loop" mystery is solved.** My custom `p0-419` image **kernel-panicked**: its
   initramfs init died before binding any console gadget → completely silent on USB. Lesson: a custom
   initramfs with no observable console is a blind guess — r1metal's stock image is the observable
   baseline. (Root cause later pinned: BINFMT_SCRIPT off.)

3. **A/B boot control + safety net.** Two independent boot slots. r1metal marks the running slot good
   after a successful boot (via `para` / `/proc/pl_lk`); the bootloader falls back to the other slot
   after repeated early-boot failures. **Proven twice:** the v2 boot-loop fell back to r1metal
   automatically; slot *a* remains the untouched fallback.

4. **Fastboot-entry trick (superseded — see session 2 #1).** On a boot-looping R1 the fastboot request
   is *latched* but only *commits* on the next USB/power event — unplug the cable at the moment the
   flash tool confirms fastboot. Only needed for cold/looping states now; a running distro uses the
   RESTART2 software path.

5. **pstore/ramoops** works (a v2 panic was captured — `console-ramoops-0` showed the ENOEXEC).

6. **6.6 line is closed.** It could never produce a console: the 6.6 tree has no vendor
   `CONFIG_USB_MTK_HDRC` driver → no UDC → the CDC-ACM gadget never binds. Do not reopen 6.6 without
   solving the console at build time first.

## Runtime kernel capabilities (distro-critical)

Probed live from the running kernel (read-only) — authoritative, not build files:

- **NO ext4 / ext3 / ext2.** `/proc/filesystems`: `f2fs`, `vfat`, `msdos`, `fuse`/`fuseblk`/`fusectl`,
  plus pseudo-fs. → **The distro filesystem must be F2FS** (also right for eMMC).
- **Monolithic kernel.** `/proc/modules` absent → `CONFIG_MODULES` **not** set. Nothing to `insmod`;
  every feature must be built in (r1metal's is comprehensive).
- **TUN available** (`/dev/net/tun`) → **tailscale works** (kernel mode).
- **FUSE + functionfs** present → userspace-FS flexibility + USB-gadget capability.
- **DEVTMPFS off** → init must `mknod` /dev (busybox `mdev` works, including `ttyGS0` from sysfs).
- **No `/proc/config.gz`** (IKCONFIG off) → probe runtime state, don't trust build configs alone.
- **`CONFIG_BINFMT_SCRIPT` off** → kernel-`exec`'d `#!` scripts fail ENOEXEC; use an ELF `/init` +
  interpreted bring-up script.

## A/B boot control — exact mechanism (verified from r1metal source)

Standard AOSP `bootloader_control` block. Sources: `crates/funcore/src/hw/slots.rs` (constants +
`mark_successful`), `crates/impshell/src/storage/slots.rs` (two-step marking),
`crates/flasher/src/flash.rs` (update marker).

**Where it lives**
- Partition: **`para`** (`MISC_PARTITION = "para"`) = **`/dev/mmcblk0p2`** (179:2), pinned by
  r1metal's `crates/funcore/src/hw/uevent.rs` test.
- Control block: offset **`0x800`** (`CONTROL_OFFSET`), **32 bytes** (`CONTROL_SIZE`).
- dm-verity warning marker word: offset **`0x1000`** (`MARKER_OFFSET`); value `1` = "update complete".

**Block layout (32 bytes)**

| Offset | Field |
|---|---|
| 4 | magic `bootloader_control` (`MAGIC = 0x4241_4342`, `MAGIC_AT = 4`) |
| 9 | `slot_count` (low 3 bits) |
| 12 + 2·slot | per-slot info byte — **priority = low 4 bits**, **tries = bits 4–6**, **`successful_boot` = bit 7** |
| 28 | crc32 over bytes 0..28 (`CRC_AT`) |

The slot comes from the cmdline `androidboot.slot_suffix=`: `_a`→0, `_b`→1.

**`mark_successful(block, slot)`** — validates magic + crc32, then
`info = (info & 0x0f) | (1 << 4) | 0x80` (sets `successful_boot` + tries=1, keeps priority),
recomputes crc32, writes back. Returns `Dirty` if changed, `Clean` if already marked.

**Marking a boot successful = two steps** (`impshell/storage/slots.rs`):
1. **`mark_booted`** — opens **`para`**, reads 32 bytes @`0x800`, sets the booted slot's
   `successful_boot` bit, recomputes crc32, writes + syncs. **The real fallback lever.**
2. **`tell_booted`** — writes `"0"` to **`/proc/pl_lk`** → records the boot in `expdb` + clears the
   SRAM failure flag. Bookkeeping/audit, *not* the fallback decision.

**Flasher:** `write_update_marker` writes the marker word @`0x1000` + clears the control block — which
is why `set_active` must follow it. **Every reflash resets the mark → re-mark after each flash.**

**Status: IMPLEMENTED + WORKING.** Our init runs `/sbin/mark_slot` (step 6a2) which does `mark_booted`
+ `tell_booted`. It reads the slot from `androidboot.slot_suffix` — **build the search key from char
literals, not a string literal** (a toolchain content-scrubber corrupts the literal; see session 2 #3).
busybox lacks a `crc32` applet — mark_slot computes it in C.

## Decisions

- Build the distro on **r1metal's 4.19 kernel layer + our userspace** (not their closed appliance).
- **F2FS** for the distro filesystem (no ext4 in the kernel).
- **6.6 chapter closed** — revisit only if a 6.6+-only feature is required AND the console problem is
  solved at build time first.
- Keep the **A/B safety net**: a known-good image on the fallback slot before any experimental flash.
- **Networking path: WiFi + Tailscale** (decided 2026-12-12). WiFi creds entered via `wifi-join`
  (hidden-input); user preferred the device console — delivery mechanism pending (console is on the
  Mac Studio, user is on a MacBook).
- **One SSH public key per machine** (MacBook + Mac Studio) — both accepted.
- Adding open-source static/dynamic binaries to our own image is fine (the "don't install system-wide"
  rule is about the Mac, not our distro).

- 2026-12-16: v1 appliance daemon = **Rust** (static musl, ephemeral docker); binary
  lives on **/data** (scp-updatable, survives boot flashes), started by init stage 6h
  under a sentinel-gated supervised wrapper. Boot-failure protection: userspace
  appliance cannot bootloop; LK retry cap + post-boot marking cover kernel flashes;
  RESTART2 "bootloader" = buttonless software fastboot. Plan: `docs/research/r1walkie-appliance-plan.md`.
- **2026-12-17 (session 13)**: r1walkie versioning — development versions start at **0.x** (0.1, 0.2, …); **1.0+ only once the appliance has the full expected functionality set, working well**. The base r1distro keeps its own independent version line (currently v4.13).

- **2026-12-17/18 (sessions 19–22)**: reserve mode as the brown-out mitigation (user spec: lower-50 % cutoff, no vibrate/camera, slow cores only). **No automatic reboot as a WiFi last resort** (user decision) — escalation ends at radio power-cycle + logging; manual power/reboot via the R1Walkie UI (+ the verified 5-click shutdown gesture). **`/data` is not NVRAM** — sync after every config/tool write; persistent tools live on /data, never ramdisk-only. Credentials never leave the device (wifi-addnet hidden input; hash-only storage). Ramdisk = LZ4 legacy only (frame format = bootloop; asserted in pack). **Working premise (user, 2026-12-18): the iPhone hotspot beacons continuously — investigate R1-side reception, not the phone.** netmgr replaces the init.sh WiFi watchdog in v4.14.

## Tooling

- **`tools/trig_flash.py`** — the working flasher: RESTART2 trigger → fastboot poll → `flash boot_b`
  (OKAY-gated) → `set_active b` → `reboot`; sha256-checked; `--no-flash` dry-run. **Point `V4_IMG` /
  `V4_SHA256` at the current image before each use.** (Needs the USB cable.)
- **`tools/ab_flash.py`** — **the wireless A/B flasher (the real cable-free path).** Host-side over
  tailnet/SSH: detect active slot → write the INACTIVE boot slot → read-back sha256 verify → build the
  CRC-correct `para` switch block (zlib CRC-32; target prio 15 / other 14) → write + verify → `reboot -f`
  → poll for recovery → confirm the booted slot. `--dry-run` (read-only validation), `--slot`, `--sha`,
  `--backup`, `--no-reboot`, `--yes`. Proven 2026-12-13 (v4.2@b → v4.3@a).
- **`tools/selfflash.sh`** — device-side single-slot write+verify primitive (sha256 gate, `blockdev
  --setrw`, dd, read-back verify, auto-backup/restore, log to `/data/r1distro/flash.log`; **invoke via
  `sh`** — BINFMT_SCRIPT off). ⚠️ Its default target was the *active* slot, which the eMMC WP-locks — use
  `ab_flash.py` for the working A/B flow; this remains useful for writing a *specific inactive* slot.
- **`work/reboot_bootloader.c`** (+ `work/reboot_bootloader`) — static aarch64; `reboot(RESTART2,
  "bootloader")`. Push to `/tmp` + run to enter fastboot from a live distro.
- **`work/send_file.py`** — base64-chunked serial file push (raw termios CDC-ACM, no pyserial);
  md5-verifies on device; `stty -echo` + CSI-strip + Ctrl-C recovery.
- **`work/cons.py`** — the console driver to use: marker-based runner (`__B<tag>__`/`__E<tag>_rc<N>`,
  echo-safe regex, per-command timeout, `[rc=N]` verdict). Usage: `python3 work/cons.py 30 'cmd'`.
- **`work/console.py`** — the older single-shot CDC-ACM client (superseded by cons.py; hangs on
  compound commands).
- **`/data/r1distro/netmgr`** (+ `net.conf`) — bounded WiFi recovery state machine (v4.14 core;
  ladder L1→L3→exhausted-slow-retry, never reboots, SSID-change re-lease; repo copy
  `init/sbin/netmgr`). **Dormant at handoff** — re-deploy before fault tests.
- **`/data/r1distro/wifi-addnet`** — single-network WiFi credential helper (hidden PSK input,
  hash-only storage, timestamped backup, `sync`, live RECONFIGURE). Repo copy
  `init/sbin/wifi-addnet`. Never use wifi-join to add a SECOND network (rewrites the
  whole config).
- **Experiment loggers (bench, `/data/r1distro/`):** `xray.sh`/`xray-long.sh` (10 s scan-visibility
  logger → `/data/log/xray.log`), `roamtest.sh` (15 s wifi-state sampler), `f5-watch.sh` (hotspot
  catch → forced join → lease → tailnet-ping → restore). Host scratch copies in
  the agent scratch dir.
- **`work/mark_slot.c`** (+ `/sbin/mark_slot`) — static aarch64 A/B slot marker (see A/B section;
  comment corrected 2026-12-18: pre-marked targets get NO automatic fallback — session 20).
- **`work/wifi_power.c`** (+ `/sbin/wifi_power`) — static aarch64 MediaTek gen4m radio power-on.
- **`r1` CLI** (official flasher): `r1-419/tools/r1`. **Not usable for our image** (builds r1metal's
  own + writes the inactive slot).
- **Device busybox applets:** `awk base64 blockdev dd head hexdump losetup mount od printf sed sync
  truncate umount xxd ip ifconfig udhcpc wget tar reboot` + `init getty mdev mknod`. **No `crc32`,
  no `ioctl`, no `iw`, no `netstat`, no sshd** (we ship dropbear + wpa_supplicant).
- **macOS prerequisite:** System Settings › Privacy & Security › Allow accessories to connect →
  **Automatically When Unlocked**.
- **Host:** `fastboot` 37.0.3 at `/opt/homebrew/bin/fastboot`; console `/dev/cu.usbmodemr1_distro_v21`.
- **Cross-build:** Docker `alpine:latest --platform linux/arm64` (native arm64, matches rootfs musl
  ABI) — used for mark_slot / wifi_power / reboot_bootloader (all `-static -no-pie -Os -s`).

## Build artifacts (r1-419/)

- `work/build_cpio.py` — Python newc cpio writer (matches r1metal `cpio.rs`; embeds dev nodes).
- `work/pack_r1distro.py` — packs boot.img onto the r1metal base (`r1-66/prebuilt/r1metal-boot.img`),
  swapping only the ramdisk; self-tests + re-parse asserts. **Asserts legacy lz4 magic since session 20; `OUT` tracks the image being built.**
- `work/pack_boot.py` — `BootImage` class (page-aligned sections, SHA1 id).
- `work/splash.c` + `work/build-splash.sh` + `work/spleen/` — v4.5 startup-screen helper
  (static aarch64 musl; Spleen 12x24 PSF2 font staged to `/etc/`; binary + font staged into
  `initramfs/root/{sbin,etc}/` by the build script).
- `initramfs/root/{init,init.sh,etc/inittab}` — `init` = busybox ELF copy; `init.sh` = bring-up
  (kmsg stream removed; §6 networking + §6a2 mark_slot + §6d authorized_keys append); `inittab` =
  `::sysinit:/bin/sh /init.sh` + `ttyGS0::respawn:/bin/sh`.
- `initramfs/root/sbin/{mark_slot,wifi_power,wifi-join}` + `usr/sbin/{dropbear,dropbearkey}` +
  wpa_supplicant / wpa_cli / wpa_passphrase (**dynamic** — wpa_supplicant needs the libs below).
- `initramfs/root/usr/lib/` — libcrypto.so.3, libssl.so.3, libz.so.1, libutmps.so.0.1,
  libskarnet.so.2.16, libapk.so.3.0.0 + the **wpa_supplicant closure: libnl-3.so.200,
  libnl-genl-3.so.200, libpcsclite.so.1, libdbus-1.so.3**.
- `initramfs/root/root/.ssh/authorized_keys` — 4 keys, 0600/0700.
- `initramfs/initramfs.cpio` (563 entries, 16,302,592 B) + `initramfs.lz4` (8,495,041 B, **legacy
  `02214c18` — frame format `04224d18` panics the kernel pre-init; `pack_r1distro.py` asserts this**).
- **`bootimg/r1distro-v4.13-boot.img` — THE IMAGE CURRENTLY ON SLOT _b_** (17,395,712 B, sha256
  `e4612f97…`). Slot _a_ = v4.12 fallback. On-device slot backups: `/data/r1distro/backups/`.
  Superseded (history): v4.12 (`52d70da3…`), v4.11, v4.10 (`5b6eed5c…`), v4.9, v4.8, v4.7,
  v4.5 (`cb9f9466…`), v4.3, v4.2 (`5f03f191…9f5f`, on-device backup was `/data/boot_b.v42.img`), …
- ⚠ The v4.2-era lines above are historical. **Always rebuild cpio → lz4-legacy → pack after source
  changes** — packing a stale `initramfs.lz4` once produced a sha-identical "new" image (session 20).
- `work/ts-bin/{tailscaled,tailscale}` — static arm64 Tailscale 1.104.7 (extracted via Docker);
  deployed to device `/data/tailscale/` with its persisted state.

## Next steps

- [x] Boot our own OS → console, persistent SSH + A/B self-marking, WiFi auto-join, Tailscale,
      wireless A/B self-flash (both directions), v4.3 → v4.13 (screen, telemetry, power policy,
      reserve mode). **All done — sessions 1–22.**
- [x] **R1Base v4.14 (= r1walkie 0.4)** — **DONE 2026-12-19 (session 23):** built (sha
      729a5d67…0300ea), flashed slot a through the guarded A/B flow, booted + verified:
      boot-path `ip link up` + 60 s window, 6f3 watchdog → netmgr (in-image), honest tailnet
      line, gesture btnw + wifi-addnet + netmgr + chglim baked in, pstore mounted with
      per-boot record preservation. Follow-up for the next build: poller liveness probes for
      netmgr/chglim via pidfiles (patched in tree).
- [x] **F1/F2 fault-injection tests** — **PASS 2026-12-19 (session 23):** F1 (kill supplicant)
      healed in 35 s via L1; F2 (interface down) healed ~45 s via L2 @61 s, RESTORED @74 s;
      no reboots, final state healthy (test-plan results log). F4/F6/F7 remain open.
- [ ] **Hotspot dwell test — ARMED 2026-12-19 01:10; window EXPIRED 03:00 — no beacon appeared
      (hotspot off all night), test never ran.** Proves walkie standby over hotspot (F5 proved
      the join). Scripts stay on /data (dwell-test.sh + dwell-watch.sh); re-arm with
      `nohup sh /data/r1distro/dwell-watch.sh >/dev/null 2>&1 &` when the phone is available,
      or run dwell-test.sh directly if the hotspot is already on.
- [x] **Publish v4.13/0.3** (DONE 2026-12-19) — subagent sanitisation + independent leak-check PASS;
      pushed r1base `0341faa` + r1walkie `1b8af27`, remotes verified.
- [x] **Publish v4.14/0.4 + v4.15 deltas** — DONE 2026-12-19: round-3 gate (sanitisation + independent leak check) PASS; pushed r1base (v4.14 `c901d3a` + v4.15 follow-up) and r1walkie (`015f05e`); remotes verified.
- [ ] **r1walkie appliance scaffold** (the appliance workstream): Rust daemon
      per `research/r1walkie-appliance-plan.md` — sentinel + supervised wrapper + crash-loop
      auto-disable first, then audio bring-up (PTT hold → pcmC0D1c → stream), then UI takeover
      (absorbing btnw responsibilities incl. gesture + reserve gating).
- [ ] WiFi reception investigation close-out: **xray read DONE (session 23)** — 390 cycles, 17
      sightings all inside one ~6-min window at −24…−29 dBm (≈46 % in-window detection), then
      ~50 min of total blindness (the iOS hotspot stops beaconing after ~6 min idle). The R1
      misses ~half of ACTIVE beacons → R1-side levers (bgscan / target-search mode / driver
      inspection) remain, deferred to v4.15.
- [ ] Housekeeping: clean /data test artifacts after the WiFi investigation closes (voltlog/burn/
      roamtest/xray/f5-watch files + logs).
- [ ] Keep a known-good slot before any experimental flash (A/B floor) — and remember the lz4
      lesson: a pre-marked bad target has NO automatic fallback (session 20).

## Key file locations

- Project root: `PROJECT_DIR/`
- r1metal source/docs: `r1metal-rabbit-r1-source/` (authoritative: `docs/hardware/boot.md`,
  `docs/firmware/console.md`, `docs/firmware/network.md`, `crates/impshell/src/wifi/radio/driver.rs`,
  `crates/impshell/src/sys/mod.rs` (RESTART2), `crates/funcore/src/hw/slots.rs`), CLI reference
  `r1metal-rabbit-r1/cli.md`
- 4.19 work dir: `r1-419/` (tools/, initramfs/, bootimg/, work/, dmesg captures)
- Verified backup: `STOCK_BACKUP_DIR/dump/` (46-entry `MANIFEST.sha256`; 10
  boot-critical partitions re-verified 2026-12-12) (+ archive under TheLake/HermesBackup/)
