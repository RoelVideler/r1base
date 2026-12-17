# r1base

A clean, general-purpose Linux base for the **Rabbit R1** (MediaTek MT6765) — built so other
people can build on it, not a locked appliance.

The device boots a small busybox-initramfs distro on top of **r1metal's proven 4.19.191 kernel**
(kernel/dtb/cmdline byte-identical to their release boot.img; only the ramdisk is ours). Out of
the box you get:

- **USB console** — CDC-ACM serial gadget (1d6b:0104) + respawned shell; pstore/ramoops captures panics
- **WiFi auto-join** at boot (wpa_supplicant + a static udhcpc helper; config lives on `/data`)
- **SSH** (dropbear, host key persisted on `/data`, PTY/devpts support)
- **Tailscale** (tailscaled autostart with persistent state — the stable remote address; the
  device's WiFi MAC randomizes per boot, so the tailnet IP is the one to use)
- **Hardware watchdog** fed by init — kernel-level hangs self-recover without physical access
- **Time sync** — one-shot NTP (two peers, bounded ≤12 s worst case) + RTC write-back before
  tailscaled starts; every step non-fatal (on-device verified 2026-12-14, incl. RTC survival
  across reboots)
- **Service supervision** — dropbear (`-F -E`) and tailscaled run under restart wrappers; a
  WiFi watchdog re-associates + re-DHCPs on link loss
- **Persistent logging** — kernel-log tail (via `cat /dev/kmsg`; the busybox `read` builtin
  fails on it) + service stderr into `/data/log`, 256 KB cap with rotation
- **Wireless A/B self-flash** (`tools/ab_flash.py`) — write the *inactive* boot slot over the
  network, flip the `para` control-block priority, `reboot -f`. Proven in both directions on-device.

## The one weird trick: A/B slot switching

The eMMC **hardware-write-protects the active boot slot** — `dd` to it is silently rejected
(dmesg: `write protection violation`, read-back unchanged) and `blockdev --setrw` clears only the
soft flag. The protection tracks whichever slot is *currently booted*, symmetrically. So the
supported update path is:

1. Write the image to the **inactive** boot slot (`blockdev --setrw` + `dd` + `sync`).
2. **Read-back sha256 must match** — dd's exit status proves nothing here (page cache).
3. Rewrite the 32-byte `para` control block (`BCAB` magic @ +0x800): target slot written
   **marked** — `0x9F` (priority 15, tries 1, successful) + state byte `0x00`; the other
   (running, known-good) slot forced priority 14 + successful. Standard zlib CRC-32
   (little-endian) recomputed over bytes[0:28]. The marked pattern activated in both wireless
   directions; a hand-written *unmarked* target is skipped by the bootloader and zeroed at
   boot (empirically corrected 2026-12-14 — the fresh-target strategy in
   [docs/research/ab-rollback-semantics.md](docs/research/ab-rollback-semantics.md) carries a
   correction banner; `set_active`-created unmarked slots are a separate case). Trade-off:
   pre-init failures rely on the read-back gates + USB/fastboot floor, not auto-rollback.
4. `reboot -f` — a plain `reboot` is silently swallowed on this device.

The old slot stays an automatic fallback, and USB fastboot + your own stock dump is the recovery
floor. `tools/ab_flash.py` implements exactly this, with read-back gates at every step.

## Requirements

- A Rabbit R1 (MT6765) + USB-C cable
- A host with Docker — all arm64 userspace is built/fetched inside `--platform linux/arm64`
  containers (nothing installed system-wide)
- **r1metal's release boot.img** — the kernel/dtb base, GPL-2.0, from
  [nesdeq/r1metal-rabbit-r1-source](https://github.com/nesdeq/r1metal-rabbit-r1-source).
  Not redistributed here.
- **Your own stock firmware dump** of your R1. Not redistributed here.

## Build

Run the `work/` scripts from the repo root.

1. Put r1metal's boot.img at `base/r1metal-boot.img` (or set `R1METAL_BOOT_IMG`).
2. Stage the userspace into `initramfs/root/`: busybox, wpa_supplicant + its lib closure,
   dropbear + skarnet libs, the tailscale release binary, and our static helpers built from the
   C sources in `work/` (`mark_slot.c`, `udhcpc_helper.c`, `wifi_power.c`,
   `reboot_bootloader.c`). The exact docker toolchain commands are documented in
   [docs/FINDINGS.md](docs/FINDINGS.md).
3. `python3 work/build_cpio.py` → newc cpio (byte-matches r1metal's cpio writer format), then
   compress to **LZ4 legacy** (magic `0x02214c18`) → `initramfs/initramfs.lz4` (exact command in
   FINDINGS).
4. `python3 work/pack_r1distro.py` → `bootimg/r1distro-boot.img`. It swaps ONLY the ramdisk and
   self-tests that kernel/dtb/cmdline round-trip byte-identical. Env overrides: `R1METAL_BOOT_IMG`,
   `R1_RAMDISK`, `R1_OUT`.

## Flash

- **First time (USB):** enter fastboot and flash a boot slot — the window-catch procedure and
  helper scripts are in FINDINGS (`tools/trig_flash.py` & friends are kept for reference; set
  your device serial first).
- **Every time after that (wireless):**

  ```
  python3 tools/ab_flash.py bootimg/r1distro-boot.img --sha <sha256> --host <R1_TAILNET_IP> [--dry-run]
  ```

  It reads the *live* `para` control block, refuses to touch the active slot, verifies every step
  by read-back sha256, flips boot priority only if the image write verified, then `reboot -f`s and
  polls until the device returns on the expected slot.

## Repo layout

- `init/init.sh` — the entire boot sequence (console → watchdog → /data → RTC state →
  mark_slot → WiFi → SSH supervised → one-shot NTP + RTC write-back → tailscaled supervised;
  kernel-log + service logging into /data/log); deployed as `/init.sh` in the initramfs
- `work/` — boot.img packing (`pack_boot.py`, `pack_r1distro.py`), cpio building, host-side
  helpers (console, file push), and the C helper sources
- `tools/` — `ab_flash.py` (the flasher) + historical fastboot-era scripts
- `docs/FINDINGS.md` — the full engineering log: bring-up, boot-loop forensics, the eMMC
  write-protection discovery, control-block reverse engineering, and session history
- `docs/research/` — deep-dive reports: **A/B boot-fallback semantics** (LK slot-selection
  reconstruction + the safe marking strategy), **time-sync feasibility** (busybox NTP/RTC
  audit with a verified one-shot strategy), **hardware proper-use audit** (audio/display/GPU/
  codecs/input verdicts with measured costs), the **r1metal reuse map** (29-ingredient
  catalog with LIFT/PORT/REF/SKIP verdicts), and the **appliance plan** (Rust daemon on
  /data, boot-failure protection)

## Verified status

On-device verified: console, WiFi auto-join, SSH + PTY, tailscale node persistence across
reboots, and wireless A/B self-flash in **both** directions. Known quirks (plain `reboot`
swallowed, WiFi MAC randomization, active-slot write protection) are documented in FINDINGS.
v4.12 (live debug screen at 5 Hz, version line reads "R1Base v4.12"; screen power policy: dim after 3 min idle / blank after 10 min, wake on any input, thresholds live in /data/r1distro/power.conf; CPU floors already at OPP minima — applied from the same file at boot: 12 telemetry lines incl. battery V/mA, memory, CPU, mic, accelerometer, gyroscope, button count + instant vibration feedback; WiFi SSID; on-device screenshot mechanism; time sync, service supervision, persistent logging) is on-device verified The debug screen is UI: it is versioned on the **r1walkie** 0.x line (current: 0.1) and hosted in this image until the appliance takes over the UI.
(2026-12-14), including RTC survival across reboots.

## Companion repo

**[r1walkie](https://github.com/RoelVideler/r1walkie)** — the appliance this base is designed
for: a walkie-talkie terminal for Hermes Agent. Voice I/O on the device; STT/TTS/LLM stay on
your own hardware over tailnet.

## License & credit

Our code: **GPL-2.0-or-later** (see `LICENSE`). The kernel/dtb come from
[r1metal](https://github.com/nesdeq/r1metal-rabbit-r1-source) (GPL-2.0, nesdeq and
contributors) — this project builds on their kernel work, and `work/mark_slot.c` is our own
implementation of the `para` control-block format they document. Not affiliated with Rabbit Corp.

## Disclaimer

Modding your R1 can brick it. Your device, your responsibility — keep a stock dump and a
known-good slot before experimenting.