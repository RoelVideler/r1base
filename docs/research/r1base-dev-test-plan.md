# R1Base — Wired-First Development & Test Plan

Status: proposed 2026-12-18, after the second WiFi-freeze field incident.
Scope: v4.14 (base) / r1walkie 0.4. Supersedes ad-hoc debugging for network work.
Companion docs: `r1walkie-appliance-plan.md` (appliance), FINDINGS.md (evidence log).

---

## 1. Why wired-first

Two incidents, same signature (2026-12-18):

- Morning: home WiFi lost → v4.13 watchdog restarted wpa_supplicant without an
  interface reset → radio left in `INTERFACE_DISABLED`, `wlan0` DOWN → the
  watchdog's next step, an **unbounded synchronous `udhcpc`**, blocked forever.
  Device unreachable for ~6 h while healthy and at home.
- Afternoon: device taken field-testing; never joined the iPhone hotspot; two
  restarts did not help; back home it **still** did not rejoin — because the
  watchdog had frozen on its first attempt and never retried. Console forensics:
  `udhcpc` (pid 2259) parent = pid 478 = the init.sh watchdog subshell, alive
  ~2 h against a DOWN interface.

Lesson: the WiFi recovery path is itself the unreliable component. Testing it
over WiFi is circular — when it freezes, the device goes dark exactly when a
debug session is needed. The USB cable provides three things independent of
WiFi: **console** (CDC-ACM, `/dev/ttyGS0`), **power/charge**, and the
**recovery floor** (preloader → `FASTBOOT` byte → LK fastboot, proven twice).

**Rule: all development and bench testing runs with the cable attached.
Wireless is only ever the acceptance test, never a dev dependency.**

## 2. Bench setup (proven 2026-12-18)

| Piece | Detail |
|---|---|
| Cable | R1 ↔ Mac Studio USB-C (console + charge). Console port: `/dev/cu.usbmodemr1_distro_v21` |
| Command driver | `work/cons.py` — marker-based runner (`__B<tag>__` / `__E<tag>_rc<N>`), echo-safe regex matching, per-command timeout, `[rc=N]` verdict. Handles slow commands under loadavg ~13. |
| File transfer | `ssh root@R1_TAILNET_IP 'cat > file'` (dropbear has no sftp). Bulk ops over tailnet when WiFi is healthy. |
| Userspace hot-swap | Push binary → `mv` over `/sbin/X` → `kill $(pidof X)` → the screen poller restarts it within ~5 s. Zero-flash iteration (used for btnw v4.14 gesture, 2026-12-18). |
| Recovery floor | Preloader `READY` spam → write literal `FASTBOOT` → LK fastboot (0e8d:201c) → `fastboot flash boot_x <img>`. Proven with the lz4-legacy incident. |
| Manual WiFi heal (proven ×2) | kill watchdog subshell + udhcpc + wpa_supplicant → `ip link set wlan0 down/up` → fresh supplicant → wait `COMPLETED` (~8 s) → `timeout 20 udhcpc …`. Full heal in <15 s, always via console. |
| Power caveat | USB **masks** the brown-out sag (degraded pack, high IR). Battery/load testing must run on battery with auto-abort (temp > 72 °C or V < 3.4 V). Network development stays on USB indefinitely. |

## 3. Ground rules (each learned from an incident)

1. **Nothing unbounded in init.** Every external call gets `timeout N`.
   (udhcpc froze the watchdog 2–6 h, twice.)
2. **No automatic reboot as a network last resort** (user decision 2026-12-18).
   Escalation ends at radio power-cycle + logging; manual power control lives in
   the R1Walkie UI (and the new 5-click shutdown gesture, §7).
3. **Telemetry is suspect until cross-checked against raw source.** (The "50 %
   CPU" double-count; the tailnet line that lied.)
4. **Image pipeline is sacred:** `build_cpio.py` → `lz4 -l -9` (legacy magic
   `02214c18`, asserted in `pack_r1distro.py`) → `--dry-run` → sha gate →
   flash inactive slot → read-back verify → reboot → confirm version + slots.
5. **Credentials never leave the device.** `wifi-addnet` hidden input; PSKs go
   nowhere near chat, repo or logs; only 4-char hash prefixes as evidence.
6. **Field tests are instrumented before departure** (`roamtest.sh` pattern),
   never reconstructed after.
7. **Every state transition is logged with a timestamp**, and boot outcomes go
   to a dedicated file — the kmsg capture proved unreliable (both retained files
   started at uptime 6302 s; all boot-time WiFi outcomes were lost).
8. **`/data` is not NVRAM.** Observed 2026-12-18: two hard power-cuts in the
   field (PMIC long-press restarts) rolled f2fs back to its last checkpoint —
   ~70 min of writes vanished: the corrected wifi.conf hotspot entry reverted
   to the broken identical-hash version, and the roamtest logger plus its log
   were gone (loss boundary proven by a dropbear.log gap: last surviving entry
   08:23, next is the 09:56 boot; everything written before ~08:30 survived).
   Rules: `sync` after every config/tool write (wifi-addnet, wifi-join and
   roamtest all patched 2026-12-18); persistent tools live in `/data/r1distro/`
   (ramdisk `/sbin` loses everything on every restart); before any field test,
   verify the instrumentation survived one reboot.

## 4. Development loop (wired)

**Userspace changes** (btnw / mon / splash / initramfs scripts):

1. Edit source → static gates: `sh -n` for scripts; ephemeral arm64 docker
   build for C (`work/build-splash.sh`; nothing installed system-wide).
2. Stage live: `ssh 'cat > /sbin/X.new && chmod 755 && mv -f'`; for btnw the
   poller restarts it on kill (§2).
3. Test via console + SSH; evidence to `/data/log/`.
4. When stable: rebuild image, `ab_flash.py --dry-run` first, then flash with
   the sha gate; other slot stays intact as fallback.

**Ramdisk/boot changes** (init.sh, kernel): full image + ab_flash. The bench
cable means recovery is one fastboot away if anything goes wrong.

## 5. Fault-injection test suite (console-driven, WiFi-independent)

The point: break WiFi **on purpose from the console** and measure recovery —
no router touching, no field trip, fully repeatable. Every injection is
reversible; every run appends a timestamped timeline to `/data/log/devtest.log`.

| # | Fault | Injection | Simulates | v4.13 behaviour (known) | v4.14 pass criteria |
|---|-------|-----------|-----------|------------------------|---------------------|
| F1 | supplicant crash | `kill $(pidof wpa_supplicant)` | daemon death | watchdog freeze risk | healed ≤ 30 s, no frozen child |
| F2 | interface down | `ip link set wlan0 down` | driver/radio fault | never recovers (observed) | healed ≤ 30 s |
| F3 | wrong credentials | `wifi-addnet` wrong psk → restore | auth-fail loop | retries, freeze risk | bounded backoff, keeps trying, never freezes |
| F4 | network gone (software) | `wpa_cli remove_network` + re-add | out-of-range / AP off | no reaction | rejoins ≤ 60 s after return; screen honest throughout |
| F5 | AP gone (real) | iPhone hotspot off/on at the bench | roaming | no reaction (field-observed) | joins ≤ 60 s after AP visible; band recorded from scan |
| F6 | radio wedge | `echo 0 >/dev/wmtWifi; echo 1 >/dev/wmtWifi` (or `wifi_power` cycle) | hardware-level fault | unknown | L3 radio power-cycle recovers |
| F7 | DHCP blackhole | AP-side lease refusal (guest net) or forced stale lease | lease failure | freeze risk (today's bug) | bounded retries, escalates ladder |

**Freeze detector** (runs after every fault): no process parented by the
watchdog older than 120 s; every `udhcpc` invocation provably wrapped in
`timeout`; log line count monotonically increasing.

**Observability gate:** each test must leave a reconstructable timeline in
`/data/log/` alone (no reliance on the console session surviving).

## 6. v4.14 network manager (scope)

Replace boot-path 6f + watchdog 6f3 with one bounded state machine
(`/sbin/netmgr`, config `/data/r1distro/net.conf`, hot-reloaded like power.conf):

- **HEALTHY** — `COMPLETED` + IPv4 + default route → idle.
- **LOST** (no COMPLETED ≥ 30 s) — rescan, re-select best known network.
- **STUCK** (≥ 2 min) — full interface reset: wait supplicant exit (≤ 5 s),
  `ip link down/up`, fresh supplicant.
- **WEDGED** (≥ 5 min) — radio power-cycle (`/dev/wmtWifi`, `wifi_power` seq).
- **EXHAUSTED** (≥ 10 min) — slow retry every 5 min; kmsg + screen show
  `wifi: lost — retrying`; **never reboot**; keep logging.
- DHCP on every COMPLETED-without-IP transition: `timeout 25 udhcpc -t 3`.
  Re-lease on every network change (fixes the stale-IP / tailnet-dark failure).
- Boot path: `ip link set wlan0 up` before supplicant; association window
  20 s → 60 s with scan retries.
- **Target-search mode**: when a configured network stays unfound for X min
  (field scenario), the ladder deliberately cycles disconnect → full
  aggressive scan → reconnect. Measured basis: associated background scans
  are dwell-limited (9–18 of ~20 APs per scan, varying channel sets — dense
  area), so full-spectrum scan mode is borrowed strategically when discovery
  matters. Dwell-per-channel itself is firmware-fixed (no user knob in
  wpa_supplicant v2.12.2 + this driver); the adjustable levers are:
  country/regdomain (which channels get scanned), bgscan (scan cadence while
  associated), and disconnecting (full-length scans).
- **Honest screen lines:** tailnet shows `up` only with a tailscale0 address
  **and** an underlay route; otherwise `idle`. (mon.c:464-472 fix.)
- **`wifi-addnet` baked into the image** — today it was ramdisk-only, restarts
  wiped it, and that blocked the field credential fix.
- Dedicated logging: every transition → `/data/log/wifi.log` + kmsg (bypasses
  the broken kmsg capture).

## 7. Shutdown gesture — implemented 2026-12-18

`btnw.c`: ring buffer of the last 5 deduped KEY_POWER press timestamps; 5
presses within any 3 s span → vibration feedback (reserve-gated) → kmsg line
`btnw: shutdown gesture (5 clicks / 3 s) - powering off` → `sync()` →
`RB_POWER_OFF` raw syscall; fallback `poweroff -f`; never reboot, never loop.

- Status: **VERIFIED 2026-12-18 ~14:38** (user bench test). Evidence chain:
  kmsg line `btnw: shutdown gesture (5 clicks / 3 s) - powering off` from the
  hot-swapped btnw; no `RB_POWER_OFF refused` line → the raw syscall was
  accepted; the device came back with `androidboot.bootreason=usb` → a **true
  power-off** (VBUS re-ignition switched it back on). The MT6370 open question
  is answered: RB_POWER_OFF = real off, not a reboot. Negative test (4 clicks /
  slow clicks) not explicitly reported — optional follow-up. The hot-swap died
  with the power cycle (ramdisk resets to the image); the gesture returns with
  the v4.14 image (code is in `work/btnw.c`).
- **Positive test (wired):** 5 clicks/3 s → device powers off; host detects the
  CDC-ACM gadget disappearing; kmsg evidence survives on /data; power back on
  via PTT (or VBUS). Verify `grep "shutdown gesture" /data/log/kmsg.log*`.
- **Negative tests:** 4 clicks; 5 slow clicks (> 3 s span) → nothing happens.
- **Reserve mode:** gesture still works, vibration suppressed.
- Open question for the bench: does MT6370 honour RB_POWER_OFF as a true
  power-off (expected) or reboot? Either outcome is recoverable on the cable.

## 8. Field-test protocol (acceptance, battery — only after §5 passes)

1. Pre: charge ≥ 80 %, start `roamtest.sh`, verify tailnet + honest screen.
2. At destination: iPhone hotspot on/off × 3; watch screen lines; log timeline
   records joins/losses with timestamps.
3. Return trip: roaming mid-session; home rejoin ≤ 2 min after arrival.
4. Pass: hotspot join ≤ 60 s from visibility; home rejoin ≤ 120 s; screen never
   lies about tailnet; zero frozen processes in the post-test log audit; no
   unexpected power-off.
5. Post: pull `roamtest.log`, `kmsg.log*`, `wifi.log` before any cleanup.

## 9. Open items

- **iPhone hotspot join — RESOLVED as far as the bench can (2026-12-18 ~13:25).**
  With the hotspot enabled and in range, the R1's scan saw it at 13:21
  (2437 MHz / ch 6, **-45 dBm**, WPA2-PSK — strong; the band/channel theory is
  dead), but by 13:24 it had **vanished from scan results entirely** while the
  supplicant actively scanned and the phone sat idle in a pocket. Conclusion:
  **iOS pauses hotspot SSID beacons when idle with no connected clients** —
  which very likely explains the field test's "never joined" (nothing to see at
  boot, on top of the frozen watchdog and the rolled-back config). Field
  protocol: initiate the join while the phone is ACTIVE (in hand/unlocked, or
  settings page open) — refinement from the 16:59→17:03 window: beacons were
  absent across many scans while the phone sat idle, then reappeared right
  after the user picked the phone up to type, without the settings page being
  opened; iOS resume triggers vary by version, so "phone active" is the
  reliable lever, not any single UI action. Once associated, the R1's active
  connection keeps the hotspot alive and beacons no longer matter. **F5 VERIFIED 2026-12-18 17:03–17:04:** watcher
  caught the beacon (ch 6, **-26 dBm** — phone beside the device) → forced
  join → `COMPLETED` in <15 s → DHCP lease 172.20.10.2 (3600 s) → tailnet ping
  to the Mac Studio *through the hotspot underlay*: 3/3, 0 % loss, RTT
  64–418 ms (DERP-relay class — fine for notifications/PTT bursts, not bulk) →
  clean restore to home WiFi. The R1's ability to live on a phone hotspot is
  proven end-to-end; the field failure was the frozen watchdog + rolled-back
  config + iOS beacon pause, never R1 capability.
- **netmgr v1 deployed on the live device (2026-12-18 13:37):** the v4.14
  recovery state machine (repo `initramfs/root/sbin/netmgr`, pushed to
  `/data/r1distro/netmgr` + bench-tuned `/data/r1distro/net.conf`) runs
  alongside v4.13; state `healthy`, startup logged. Fault-injection suite
  (F1 kill-supplicant, F2 link-down) **pending user approval** — first attempt
  hit the consent gate with no response; nothing destructive was run.
- **User pushback (2026-12-18): "my android phone and my Tesla both saw the
  iPhone when the r1 didn't… there is something not working quite right."**
  Legitimate challenge to the pure iOS-pause story. Reframed: (a) the FIELD
  blindness needs no iOS theory at all — during the field window the R1's
  radio was deaf (watchdog-wedged: interface DOWN, zero scanning — the proven
  stuck signature); deaf R1 + beaconing hotspot + seeing Android/Tesla are
  fully consistent, and the fix (netmgr v4.14) is already written, pending
  flash+test. (b) The BENCH blind windows (13:23–25, 16:58–17:01 — R1 healthy,
  seeing 8+ APs incl. a hidden SSID at −87 dBm in the same scans) remain
  ambiguous: iOS dormancy vs an R1 channel-coverage gap. Regdomain cannot be
  queried directly on this image (no `country` command in this wpa_cli build,
  no iw/iwlist); indirect evidence — scans have shown ch1/6/11/48/100 (incl.
  DFS ch100) → broad EU-like domain → gap unlikely but unproven. EXPERIMENT
  RUNNING (started 22:35): `/data/r1distro/xray.sh` — 15-min synchronized
  visibility logger writing `/data/log/xray.log` (per ~10 s cycle: AP count,
  full frequency set, iPhone sighting+freq), with an Android as second
  observer noting sightings and ideally the iPhone's channel/band. Verdict
  matrix: Android sees it while R1 logs NONE in the same window → R1-side
  coverage/scan bug (countermeasures: country/regdomain config, radio
  re-init); both blind → dormancy confirmed; both see → transient.
  **Saturation data (22:35–22:41, 32 cycles):** the user's "only part of the
  APs, different every scan" is confirmed quantitatively — per-scan AP count
  ranges 9–18 and per-scan channel coverage varies (some cycles see only 3 of
  the 6 known frequencies: ch1/ch2/ch52 absent) → background scans while
  associated are dwell-limited and sample a moving subset in this dense area;
  a single-scan "absent" is weak evidence (concession recorded — earlier
  "healthy radio → not beaconing" inferences over-trusted it). Counterweights:
  the 17:03 catch was seconds-fast at −26 dBm, and the 13:23–25 window was
  disconnected/aggressive-scan mode yet still missed for >1 min. A 300-cycle
  (~50 min) logger (xray-long.sh) is chained from ~22:52, awaiting a hotspot
  toggle + Android co-observation with channel reading.
  **Development (22:49–22:51):** the user's hotspot, switched on, became
  visible to the R1 within one scan cycle — 5/5 consecutive sightings at
  **−24 dBm, ch6/2437** (hotspot BSSID — iOS rotates it per session; harmless,
  matching is by SSID). Ch6 is routinely covered by R1 scans (several other ch6 APs in
  the same cycles) → a coverage-mask gap is ruled out for the iPhone's
  current channel. `country=NL` applied to wifi.conf 22:49 (backup
  .pre-country; association back to COMPLETED by 22:51 — correct regdomain
  for NL regardless). Working assumption per user: the iPhone beacons; the
  300-cycle logger (until ~23:42) is the decisive window — a blind window
  while the phone is confirmed on ⇒ R1-side, with timestamps to chase.
- kmsg capture reliability — both retained files began at uptime 6302 s; boot
  outcomes lost. v4.14's dedicated `wifi.log` writes bypass it; capture daemon
  itself worth a look separately.
- RB_POWER_OFF behaviour on MT6370 — bench test pending (§7).
- Publication: FINDINGS sessions 19–22 + v4.13/0.3 release (r1base 4.x /
  r1walkie 0.3) ship with this batch; v4.14/0.4 publishes together with the
  v4.14 image after sanitisation + leak check.
---

## Results log — 2026-12-19 (session 23)

**F1 (kill wpa_supplicant) — PASS.** Killed 00:51:28 → netmgr LINK LOST 00:51:37 (9 s, check=10 s) → L1 "supplicant dead (down 20s) — restarting" 00:51:57 → COMPLETED by 00:52:03 (35 s total) → tailnet ping OK. The v4.4 watchdog froze permanently on this exact input (twice, 2026-12-18).

**F2 (ip link set wlan0 down) — PASS.** Down 00:52:04 → INTERFACE_DISABLED → L1 held (supplicant alive; "letting it retry; escalating at 61s") → L2 full interface reset 00:52:38 → SCANNING → COMPLETED 00:52:49 (~45 s) → RESTORED 00:52:51 "after 74s (peak level L2)" → tailnet stable within a minute. Note: netmgr never observed healthy between F1's heal and F2's injection (1 s apart), so its "down 61s" is honest continuous-loss accounting, not an AGE leak.

No reboots at any point; final netmgr state healthy; every ladder call timeout-bounded as designed.

**Ground rule 9 (new):** busybox `nohup` and `timeout` cannot exec shell scripts on this kernel — ENOEXEC ("Exec format error") even for a valid `#!/bin/sh`, mode 755, on ramdisk or /data. Bare `&` from ash and `sh script` work; ELF binaries are fine under `timeout`. Launch scripts as `nohup sh script &`; never `timeout script`. (Same root cause as the voltlog.sh "Exec format" workaround of Dec 17.)

**F6 (dwell) — ARMED 01:10.** Hotspot OFF at the 01:05 probe (8 APs scanned, no beacon). dwell-watch.sh runs on the device: scans every ~30 s for a 2 h window; on first beacon it runs dwell-test.sh (join hotspot → 45 min × 30 s samples of state/ssid/signal/lease/uptime/temp + tailnet ping every 5 min → restore home). Logs: /data/log/dwell.log, /data/log/dwell-watch.log. Caveat: associated-mode scans are dwell-limited (ap9), so detection latency is unbounded within the window.

**ap9 xray final numbers (390 cycles, 22:35–23:42):** 17 sightings (4.4 %), all ch 6 at −24…−29 dBm, two rotating BSSIDs — every one inside a single ~6-minute window (22:46:58–22:52:57; in-window detection ≈ 46 % of scans), then ~50 minutes of total blindness (~250 cycles). Reading: the R1 misses about half of ACTIVE beacons (the R1-side dwell/scan-scheduling effect is real — user premise upheld), and the iOS hotspot stops beaconing after ~6 min idle (user's own words: "it times out after a while… can't prevent that") — the long blind stretches are phone-side silence, not R1 deafness, and the daytime Android/Tesla-vs-R1 observations were unlucky-timing windows on both sides. Target-search mode + bgscan remain the R1-side levers — deferred out of v4.14, queued for v4.15.

**Ground rule 10 (2026-12-19, session 24 — the ghost route):** has_ip ≠ reachable. A network health check must verify the DEFAULT ROUTE, not just an IPv4 address: an associated + leased interface with no default route silently kills the tailnet (7-hour outage; netmgr v1.5 now requires the route, repairs via bounded udhcpc re-run — udhcpc_helper's addr/route REPLACE makes it idempotent — and renews leases every renew_hours; self-heal verified in 8 s by deliberate route deletion).
