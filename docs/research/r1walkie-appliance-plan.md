# r1walkie Appliance Plan — Rust daemon on /data + boot-failure protection

**Date:** 2026-12-16 · **Status:** agreed plan (Rust decided); not yet scaffolded
**Decision:** the v1 appliance daemon is **Rust** — static `aarch64-unknown-linux-musl`, built in
ephemeral docker — and lives on **/data**, not in the boot ramdisk. Base and appliance evolve
independently.

## 1. Architecture: base vs appliance

| Layer | Where | Contents | Updated by |
|---|---|---|---|
| **Base** | boot partition ramdisk (A/B slots, 32 MiB) | init.sh, busybox, dropbear, tailscaled, wpa — everything needed to boot and reach the device | full boot-image flash (A/B slot-switch, proven both directions) |
| **Appliance** | `/data/r1walkie/` (f2fs, ~107 GiB) | `walkied` (Rust daemon), assets, config | **scp + service restart** — no A/B cycle; `/data` survives boot flashes (separate partitions) |

Boot integration: init.sh stage **6h** — after 6a (`/data` mount), 6f2 (NTP: audio needs time) and
6g (tailscaled: the Hermes gateway is reachable over the tailnet). Gated on `DATA_OK=1`, binary
present, and **no `DISABLED` sentinel**. Runs under the same supervised restart-wrapper pattern as
dropbear (6e, 5 s) and tailscaled (6g, 10 s), with backoff.

Why /data and not the ramdisk: the boot partition's size pressure disappears (a 1–4 MB Rust binary
is nothing on 107 GiB); the dev loop becomes *docker build → scp → restart* instead of
*build → A/B flash → wait*; and the base stays minimal — only what must exist to boot and be
reached. r1metal put their binary in the ramdisk because it literally **was** `/init` (PID-1
design, appliance crash = device down); our separation is the fix.

## 2. The application cannot bootloop the device

The boot chain is LK → kernel → initramfs → services. The appliance is the *last* thing started,
and its failure domain is one process:

- **Crash** → the wrapper restarts it (capped — §3). Kernel, WiFi, SSH, tailscale unaffected.
- **Hang** → the bootloader leaves the **hardware watchdog armed** and init.sh feeds it every 5 s
  (stage 3) — and init stays alive no matter what the appliance does (the supervised wrappers are
  its children). So a hung appliance **cannot** trigger a reboot: the box stays up, SSH works.
  Recovery = SSH kill, or the sentinel skips it on the next boot. Only an init/kernel-level hang
  trips the watchdog → reboot → LK retry cap (§4).
- **Bad update** → the safe-update protocol (§3) keeps the device bootable to SSH no matter what.

Bootloops on this hardware live at the kernel/LK layer — i.e. bad kernel flashes — which is
already covered (§4). The `reboot -f` requirement (plain `reboot` hangs on this device) is a
kernel-level fact and unaffected by the appliance.

## 3. Appliance protection: sentinel + supervisor (design)

- **`DISABLED` sentinel** — `/data/r1walkie/DISABLED`; init.sh skips the
  appliance when present. Base still comes up: SSH + tailnet stay reachable.
- **Safe-update protocol** — updater writes the sentinel → scp new binary → starts it once under
  supervision → **health gate** (runs N seconds, reports ready) → clears the sentinel. Gate fails →
  sentinel persists → device reboots base-only, reachable for manual recovery.
- **Crash-loop auto-disable** — the wrapper appends a start-marker per spawn (to a counter file,
  so it **survives hard reboots** and power-pull loops): 5 starts within 120 s each dying in <5 s →
  write the sentinel + a kmsg notice (+ optional on-screen/backlight message). Self-healing, no
  user action required.
- **Recovery** — SSH in → read `/data/log` + kmsg → fix or `rm` the sentinel. An appliance failure
  can never brick the device.

## 4. Kernel-level protection (already built and proven)

- **LK retry cap** — after ~7 failed boots LK marks the slot unbootable (`set_not_boot_mode`)
  and boots the other slot (r1metal `boot.md:82`; fastboot getvars `slot-retry-count:a/b`,
  `slot-unbootable:a/b`). Caveat: **not guaranteed for a marked target** — under the
  marked=trusted model LK always activates it (next bullet).
- **Marking (empirically corrected 2026-12-14)** — a fresh *unmarked* prio-15 target is SKIPPED
  by LK on this device (empirically falsified: LK booted the marked lower-priority slot and
  zeroed the unmarked info byte), so `ab_flash.py` writes the target **marked** (`0x9F`: prio 15,
  successful) and demotes the other slot to prio 14 — the pattern proven in both wireless
  activations, then maintained per boot by init's 6a2 `mark_slot`. Trade-off (tool docstring): a
  kernel failing **pre-init** gets no guaranteed auto-rollback — mitigated by the read-back sha
  gates, the unchanged pre-init surface, and the USB/fastboot floor.
- **Floor** — USB fastboot + hash-verified stock `boot_a/dtbo_a/dtbo_b.bin` dumps + the known-good
  slot.

## 5. Fastboot without a button — and the button question

- The R1 has **exactly one physical button**: `KEY_POWER` (116), dual-reported by `mtk-kpd` +
  `mtk-pmic-keys` — r1metal's PTT button. Plus the OCH1970 hall wheel (`KEY_UP`/`KEY_DOWN`) and
  the touchscreen. **No volume rocker, no hardware keyboard.**
- **Software fastboot entry is proven and needs no user action**:
  `reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader")` → the 4.19 kernel hands LK bootloader mode →
  LK comes up as fastboot (`0e8d:201c`) in ~9 s (r1metal `Power::Bootloader`; our
  `work/reboot_bootloader.c` + `tools/trig_flash.py` use it). As long as the kernel boots,
  fastboot is one syscall away — even remotely over the tailnet.
- LK-level **button combos** for fastboot entry are undocumented (LK is a black box to us) — and
  unnecessary given the software path.
- **Button safe-mode (optional spike, board sp2)** — hold `KEY_POWER` ≥3 s during an early init
  window → init.sh boots base-only (skips the appliance). Feasible in principle (input drivers are
  in-kernel; init already runs mdev) but early evdev-node availability in the initramfs is
  **unverified**. Only worth it if remote recovery (sentinel + SSH) is ever judged insufficient.
  Long-press power-off is likely PMIC hardware-enforced — unverified on our image.

## 6. Failure matrix

| Failure | Symptom | Recovery |
|---|---|---|
| Appliance crash | wrapper restarts (capped) | self-healing; logs in `/data/log` |
| Appliance crash-loop | auto-disable sentinel after cap | SSH in, investigate, remove sentinel |
| Appliance hang | init keeps feeding the HW watchdog → box stays up, base healthy | SSH kill; sentinel skips it next boot |
| Bad appliance update | health gate fails → sentinel persists | device reboots base-only; SSH fixes it |
| Bad kernel flash (fails post-init) | system mostly reacts; LK retry cap may kick in (~7 → other slot; **not guaranteed for marked targets**) | fix over SSH; USB fastboot floor |
| Bad kernel flash (fails pre-init) | bootloop — the marked target keeps being selected (marked=trusted model) | USB fastboot + stock dumps (the floor; RESTART2 needs a living kernel) |
| `/data` corruption | `DATA_OK=0` → appliance, host keys, tailscale state gone | base still boots; /data reproducible from backups |
| Both slots bad | device unbootable | USB fastboot + stock dumps (the floor) |

## 7. Build path (tooling rule respected)

Ephemeral `docker run --rm --platform linux/arm64` (rust image + `rustup target add
aarch64-unknown-linux-musl`) → static binary → scp to `/data/r1walkie/`. Nothing installed
system-wide. v1 ingredient lifts per the reuse map's recommended set: `base` + `hw/sound`
(policy + jitter buffer) + `input` (evdev) + `codec/opus`; the impshell effects files
(`pcm`/`mixer`/`fb`/`backlight`) ride along in the same daemon.

## Versioning

**Decision (2026-12-17): r1walkie development versions start at 0.x** (0.1, 0.2, …).
We go to **1.0 only once the appliance has the full functionality we expect from it,
working well**. The base (r1distro) keeps its own independent version line (v4.x) —
the two never share numbers.

**Clarification (2026-12-17, user): the UI belongs to r1walkie and counts on the 0.x
line — the 4.x line is r1base only.** The debug screen is UI, so its feature line is
**r1walkie 0.1** (the first UI version), even though its code is temporarily hosted in
r1base's ramdisk (a base-side debug channel that works without the appliance). The base
image itself keeps its v4.x version (the screen ships inside it); UI code ownership moves
to r1walkie when the appliance takes over the UI.

---

## 2026-12-18 delta (post-field-test additions the appliance must respect)

- **Shutdown gesture (verified 2026-12-18):** 5 PTT clicks ≤3 s → clean power-off lives in base
  `btnw` (ships in R1Base v4.14; RB_POWER_OFF = true off, VBUS re-ignition powers on). The
  appliance's input handling inherits it, and the R1Walkie UI must expose **manual power/reboot
  controls** — user decision: no automatic reboots, ever, as a network last resort.
- **Reserve mode gates motors:** `/tmp/reserve` exists below 50 % SOC (v4.13) — the appliance's
  actuator layer must honour it (the IR-degraded pack cannot supply motor transients; brown-out
  floor measured ~3.23 V @ ~927 mA).
- **Network layer is base-owned:** `netmgr` (v4.14) owns WiFi recovery (bounded ladder, never
  reboots, SSID-change re-lease, target-search mode). The appliance *consumes* connectivity —
  no parallel WiFi logic in the daemon.
- **`/data` is not NVRAM:** hard power-cuts roll f2fs back to the last checkpoint (~70 min of
  writes lost 2026-12-18). Anything the appliance writes that matters (config, state, logs) must
  `sync`; assume unflushed writes can vanish.
- **Hotspot field reality (open investigation):** the user's data (Android + Tesla saw the iPhone
  hotspot when the R1 didn't) makes R1-side reception the working suspect — per-scan AP visibility
  measurably varies 9–18 in a dense area (dwell-limited background scans). Working premise: the
  phone beacons continuously. The appliance's connection UX should assume discovery can be slow;
  once associated, the link is stable (F5 verified: join <15 s, tailnet works over the hotspot at
  relay-class latency 64–418 ms).
- **Input handling lives in base `btnw` until the UI takeover:** press counting, 100 ms dedup
  (KEY_POWER is dual-reported), wheel edges, touch → `/tmp/input.act` activity stamps, vibration
  pulses (reserve-gated), shutdown-gesture detection, and the poller's restart-on-death contract.
  Supersede deliberately when the appliance takes over the UI.
