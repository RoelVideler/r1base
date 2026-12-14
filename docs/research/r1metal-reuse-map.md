# r1metal reuse map — ingredient catalog for r1walkie

**Date:** 2026-12-14 · **Purpose:** map the r1metal codebase into discrete *ingredients* so we can
pick parts out of it for the r1walkie appliance instead of adopting or rejecting the whole stack.

**Source analyzed:** [nesdeq/r1metal-rabbit-r1-source](https://github.com/nesdeq/r1metal-rabbit-r1-source),
GPL-2.0-or-later, at the `r1metal-rabbit-r1-source/` tree as walked 2026-12-14.

**Method:** mechanical tree walk (per-module LOC/file census), import-coupling analysis of every
candidate ingredient (`use`-graph within funcore/impshell), cross-referenced against the
interface inventory (sibling `r1walkie` repo) and the hardware proper-use audit
(`docs/research/hardware-proper-use-audit.md`). All
read-only; semantic quality of modules not line-reviewed (verdicts are structural: coupling +
documented behaviour — a line-level review happens at extraction time).

---

## License & attribution (read this first)

- Workspace `Cargo.toml` declares **`license = "GPL-2.0-or-later"`** and the LICENSE text carries
  the "any later version" paragraph → **v2-or-later**, exactly r1walkie's license. No
  relicensing friction when combining. (Earlier notes in this project said "GPLv2" — corrected
  here, in the hardware audit, FINDINGS and the board.)
- `docs/credits.md` carries a **per-crate attribution table** + asset licenses: Material Symbols
  Rounded icons (Apache-2.0, Google — all 3929 as fetched), Spleen 12x24/16x32 fonts
  (BSD-2-Clause, Frederic Cambus), `fs::f2fs` layout arithmetic derived from f2fs-tools 1.17.0
  (GPL-2.0), AAC per ISO/IEC 14496-3 / 13818-7, age format per its spec.
  **Obligation:** reproduce the relevant credit lines in r1walkie's NOTICE for whatever we lift.

## Architecture — and why impshell is never lifted wholesale

| Crate | Size | Nature | Reuse stance |
|---|---|---|---|
| **funcore** | 214,831 LOC / 631 files | `no_std` policy + every codec + protocol stack; **zero external deps**; everything imports `crate::base` (shared foundation, 6.3k LOC / 22 files) | **LIFT candidate** — extraction unit = `base` + the module tree we want |
| **impshell** | 33,709 LOC / 165 files | effects/syscall layer; one static musl binary that *is* PID 1 | **PORT small files** — our base runs supervised services under busybox init; the lifecycle model doesn't transfer, the ioctl/sysfs code does |
| **flasher** | 7,102 LOC / 33 files | host build/flash/backup tool (Rust, nusb) | **REF** — we have Python equivalents (`pack_r1distro.py`, `ab_flash.py`) |
| **image** | 2,122 LOC / 10 files | boot.img/sparse/cpio/ext4/fdt/LP readers | **REF** — Python equivalents exist |

Verdicts below: **LIFT** = vendor the module(s) as-is into a r1walkie crate · **PORT** = rewrite
in our stack following their logic (small files) · **REF** = study as spec/design · **SKIP** =
already solved by our base or irrelevant to the appliance.

---

## A. Voice path — the appliance core

| # | Ingredient | Where | Size | Coupling (measured imports) | Verdict |
|---|---|---|---|---|---|
| 1 | **ALSA effects layer** (PCM + mixer ioctls) | `impshell/src/sound/{pcm,mixer,mod,memo}.rs` | 962 LOC | funcore `hw`+`codec`, `std::os` ioctl, `crate::sys`, `media` | **PORT** — ioctl numbers asserted in `pcm.rs:196-205`; 64-bit switch-write caveat; exact mixer sequences in inventory §2 |
| 2 | **Sound policy** (card sequences, call state, echo, resample, pacing, levels, record, volume) | `funcore/src/hw/sound/` (10 files) + `jitter/` (5 files) | 6,058 + 1,604 LOC | `base`, `codec` only — self-contained | **LIFT** — `card.rs` *is* the speaker/mic sequence spec; `jitter/` is the network-audio buffer design |
| 3 | **Opus (pure Rust, Celt+Silk)** | `funcore/src/codec/opus/` | 9,308 LOC / 28 files | `base`, `codec` internals only — sealed module (0 top-level pub items; API behind `codec/mod`) | **LIFT** — vendor the dir; alternative is a static libopus in the docker build (theirs avoids any C toolchain) |
| 4 | AAC encoder/decoder | `funcore/src/codec/aac/` | 3,628 LOC | `base`, `codec` | **SKIP/REF** — Rabbit's wire used AAC@48k; we choose Opus |
| 5 | **RTP session stack** | `funcore/src/net/rtp/` (23 files) | 8,196 LOC | `net` core, `base`, `codec` — needs the net bundle | **LIFT-with-bundle or PORT** — `session.rs` is the streaming heart; over Tailscale a plain UDP+Opus path may suffice for v1 |
| 6 | Vcodec/ION media glue (HW video) | `impshell/src/media/` (`ion.rs`, `venc`, `vdec`, `jpeg`, `reel`, `still`) | 1,573 LOC | `codec`, `sys`, `fs` | **REF** (video backlog item) — the on-ramp if video ever joins; register traces documented in `docs/hardware/codecs.md` |
| 7 | Voice-recording domain (container, pages, timeline) | `funcore/src/domain/recording/` | 1,088 LOC | `base`, `gfx`, internals | **REF** — ring/container design for local voice memos |
| 8 | Voice-UX specs | `docs/app/audio.md` (15.7k), `chat.md` (30k), `calls.md` (45k) | — | — | **REF** — PTT flow, echo/pace rationale, measured UX decisions |

## B. UI — the interface the user praised

| # | Ingredient | Where | Size | Coupling | Verdict |
|---|---|---|---|---|---|
| 9 | **gfx renderer primitives** (surface, panel, mask, key glyphs…) | `funcore/src/gfx/` (27 files) + `surface/` | 7,279 + 1,053 LOC | `base` only | **LIFT** if the appliance UI is a Rust daemon; else REF |
| 10 | **UI framework** (screens, views, widgets, animations) | `funcore/src/ui/` — `screen/` 12k (37 files), `view/` 3.3k, root 3.5k, `robot/` 1.7k, `item/`, `list/`, `picture/` | ~24k LOC | internally interdependent; `themes.rs` 185 | **REF→all-or-nothing LIFT decision** — the framework is a suite, not a single widget |
| 11 | **The keyboard** | `funcore/src/ui/keys/{keyboard.rs, mod.rs}` | 541 + 158 LOC | ui internals | **LIFT/PORT** — 10×4 QWERTY, 4 layers, long-press alternates (24 keys), preview popup, hold-delete repeat; typing-on-lift |
| 12 | **fbdev effects** (framebuffer + backlight) | `impshell/src/display/{fb.rs, backlight.rs}` (~250 of 401; `recorder.rs` couples to camera) | 401 LOC | `base`, `gfx`, `sys`, `sync`, `usb` | **PORT** — triple-page ring, `FBIOPAN_DISPLAY` flip, `FBIOBLANK` (gates touch/wheel!), leds-sysfs backlight |
| 13 | Icons + fonts | Material Symbols (Apache-2.0), Spleen (BSD-2) via credits.md | assets | — | **LIFT with attribution** |
| 14 | UI design bible | `docs/app/style-guide.md` (63k) + `interface.md` (120k) | — | — | **REF** — what "simple, clean" is made of; animation constants, layout rules |

## C. Input

| # | Ingredient | Where | Size | Coupling | Verdict |
|---|---|---|---|---|---|
| 15 | **evdev decoding** (raw events → PttDown/PttUp/Wheel/TouchAt/TouchUp) | `funcore/src/input/` (`evdev.rs` 492 + hub/lift/pose) | 1,146 LOC | `base` only | **LIFT** — TRACKING_ID single-finger tracking, SYN_DROPPED resync via EVIOCGKEY |
| 16 | **evdev read loop** (epoll + uevent pickup + tilt) | `impshell/src/input/{mod.rs, tilt.rs}` | 232 LOC | funcore `input`+`base`, `sys`, `sync` | **PORT** — touch registers *after* key devices → uevent hotplug pattern required |
| 17 | PTT semantics (hold ≥382 ms, record-from-press-down) | `funcore/src/domain/calls/{machine,state}.rs` (within 6.4k) | — | **44 imports into `signal`** | **REF only** — do not lift; the state machine is Signal-coupled. Semantics are documented (inventory §4) |

## D. Power

| # | Ingredient | Where | Size | Coupling | Verdict |
|---|---|---|---|---|---|
| 18 | **Power policy** (charge, doze, thermal, usage, battery meter) | `funcore/src/hw/power/` (9 files incl. `battery/`) | 2,816 LOC | `base`, `hw` internals | **LIFT** |
| 19 | Power sysfs effects (battery/charger/thermal/alarm/sleep) | `impshell/src/power/` | 393 LOC | `sys`, `log`, funcore `hw` | **PORT** — our kernel exposes all of it live (power_supply verified) |
| 20 | Power specs | `docs/hardware/power.md` (25k), `firmware/battery.md` (13k) | — | — | **REF** — measured facts: 10 mΩ sense, MT6357 gauge, charge curves |

## E. Network — mostly already solved by our base

| # | Ingredient | Where | Size | Verdict |
|---|---|---|---|---|
| 21 | WiFi control (WMT) + WPA3-SAE | `funcore/src/wifi/` 7,239 + `sae/` 946; `impshell/src/wifi/` 2.1k | — | **SKIP** — base uses kernel gen4m + wpa_supplicant; their `wifi_power.c` is already vendored in r1base `work/`. Keep as WMT-quirk reference |
| 22 | WireGuard / STUN / TURN / ICE / NAT / DNS | `funcore/src/net/*` | ~10k LOC | **SKIP** — Tailscale does all of it |
| 23 | net core bundle | `funcore/src/net/` shared pieces | — | Only needed **if** we lift ingredient 5 (RTP) |

## F. Product/app layer — SKIP across the board (Hermes gateway replaces it)

| # | Ingredient | Where | Note |
|---|---|---|---|
| 24 | Signal stack (~27k LOC incl. device/call/zk/spqr/attachment) + OpenAI client (6.2k) | `funcore/src/{signal,openai}/`, `impshell/src/{signal,openai}/` | Their cloud integrations; we define our own gateway protocol. `app/signal.md` (79k) / `app/openai.md` (34k) remain UX-reading material only |
| 25 | Feature domains: chat, news, gallery, camera, pokedex, web, router, aloud, memos, console | `funcore/src/domain/*`, `impshell/src/*` | SKIP; camera domain pairs with ingredient 6 if video ever happens |

## G. Host/build tooling — REF (we have Python paths)

| # | Ingredient | Where | Note |
|---|---|---|---|
| 26 | Firmware blob extraction from stock `super.img` | `flasher/src/build/blobs.rs` | Their technique → our ramdisk `/vendor/firmware` staging (aw87xxx blob already verified loaded) |
| 27 | Device-tree patching with per-tree checks | `flasher/src/build/devicetree.rs` | Useful if DT changes are ever needed (none today) |
| 28 | Kernel build orchestration (toolchain fetch, sysroot) | `flasher/src/build/{kernel,sysroot}.rs` | Pattern reference if we adopt their Rust appliance daemon build (LLVM 23.1.3 + musl sysroot, SHA-256-checked fetches) |
| 29 | Boot-image packing / format readers | `flasher/src/build/pack.rs`, `image` crate | We have `pack_r1distro.py` + round-trip self-test |

---

## Extraction mechanics (how a LIFT actually happens)

1. **funcore modules**: copy `crates/funcore/src/base` + the target module dirs into an
   `r1walkie/appliance` crate as path modules. `no_std` + zero external deps → they compile
   anywhere; the only adaptation is wiring `base`'s small API surface.
2. **Build**: static `aarch64-unknown-linux-musl` binaries via an **ephemeral docker run**
   (rust image + `rustup target add aarch64-unknown-linux-musl`) — fits the project-local
   tooling rule (nothing installed system-wide); stage the resulting binary into the ramdisk
   exactly like dropbear/tailscaled, supervised by init.
3. **impshell PORTs**: their Rust is thin safe wrappers over libc ioctls/syscalls with asserted
   numbers — translates 1:1 to C if we ever want zero-Rust, or stays Rust in the same daemon.
4. **Attribution**: copy the relevant `credits.md` lines into r1walkie's NOTICE for every lifted
   ingredient (icons/fonts/f2fs-arithmetic/AAC specs).

## Recommended minimal v1 set (voice-first walkie)

- **PORT now:** `pcm.rs`+`mixer.rs` sequences (~600 LOC), `fb.rs`+`backlight.rs` (~250), evdev
  read loop (~230).
- **LIFT now:** funcore `base` + `hw/sound` (6k incl. jitter) + `input` (1.1k) + `codec/opus`
  (9.3k) — the complete voice pipeline in one dependency closure.
- **LIFT when UI commits to Rust:** `gfx` (7.3k) + `ui/keys` (0.7k) first; the full `ui/screen`
  suite is an all-or-nothing decision informed by style-guide.md.
- **REF:** `domain/calls` PTT machine, `media/` video glue (b8), all docs as hardware/UX spec.
- **SKIP:** signal/openai/product domains, WiFi/WireGuard/NAT stacks (base already solves them).

**Decision point for the user:** v1 appliance daemon in **Rust** (lifts ingredients 2/3/15/18
verbatim via docker-musl builds — saves weeks of reimplementation) vs **C** (zero new toolchain,
everything hand-ported from their asserted ioctls and documented sequences). Recommendation:
Rust for the audio+UI daemon; C stays fine for glue scripts.

## Confidence notes

- Sizes and coupling: measured tonight (tree walk + import analysis) — solid.
- Verdicts are structural (dependency closure + documented behaviour); no line-level review yet —
  each LIFT gets one at extraction time.
- `codec/opus` exposes 0 top-level pub items (sealed behind `codec/mod`) — verify the public API
  surface before vendoring.
- `ui/` framework interdependence not fully mapped — the all-or-nothing verdict stands until a
  deeper read says otherwise.