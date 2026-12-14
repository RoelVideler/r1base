# Hardware proper-use audit — what the R1 platform can actually do, and whether r1metal's shortcuts were justified

**Date:** 2026-12-14 · **Question:** how much of the Rabbit R1 can be driven "properly" on our
base build (v4.4), vs r1metal's approaches — and were the things r1metal skipped (audio platform,
GPU acceleration, "other things") shortcuts or sound decisions?

**Evidence sources** (all read-only, no device writes):
- Live probes of the running v4.4 build 2 (kernel `4.19.191-r1metal #754`): `/proc/asound`,
  `/proc/bus/input/devices`, `/sys/class/graphics/fb0`, `/sys/class/power_supply`, `/dev`,
  `/sys/bus/platform/drivers`, device nodes.
- The authoritative kernel config our image was built from: `r1metal-rabbit-r1-source/kernel/config`
  + `config.changes` (Rabbit's published GPL tree at pin `8167c8c1087f` + 265 patches).
- r1metal's first-party measured docs: `docs/hardware/{sound,device,kernel,codecs}.md`.
- Our inventory report: `research/r1metal-interface-inventory.md` (§2 audio, §3 display+touch, §4 input).
- External: silex-linux-dandelion (mainline 7.1 for MT6762G/Redmi 9A, README "FACT 2026-11-26")
  and the XDA GE8320-mainline thread (2026-11-21).

---

## TL;DR verdict table

| Subsystem | Hardware | In our kernel (probed live) | r1metal's way | Verdict |
|---|---|---|---|---|
| **Audio I/O** | MT6765 AFE + MT6357 codec + AW87xxx amp | **Complete**: card 0, 34 PCM streams, amp probed, blob loaded | Raw ALSA ioctls, no library | **Not a shortcut — the only sane path.** Nothing "more proper" exists (no DSP); r1metal's kernel work IS the platform, and it's already ours |
| **Display** | ili9883 480x640 DSI panel | **fb0 live**: 32bpp, 3 pages, page-flip, fbcon on tty0 | Software renderer → mmap'd fbdev → `FBIOPAN_DISPLAY` | **fbdev IS the platform's proper interface.** DRM/KMS was deliberately dropped; there is no KMS stack to use on this BSP |
| **GPU** | PowerVR GE8320 (BVNC 22.87.104.18) | **Absent** (deliberate: closed userspace only) | Deliberately unused; measured sw-render cost ~25% of one little core, ~3 mW | **Correct decision, documented.** "Proper" GPU = vendor DDK + closed bionic UM on 4.19; mainline attempt exists but is bleeding-edge (see §GPU) |
| **Video codecs** | H.264 enc+dec + JPEG enc block, 1080p30 | **`/dev/Vcodec`, `/proc/mtk_jpeg` live** | Reverse-engineered stock register sequences (no vendor code) | **Already the proper path — and a hidden gem.** Available for future video features; not needed for a voice appliance |
| **Camera** | Hi846 sensor on MS35774 swivel motor | **`/dev/camera-isp`, `/dev/kd_camera_hw`, swivel sysfs live** | Documented; used for their video features | Proper path exists (BSP ISP). Not needed for walkie-talkie; available |
| **Touch** | Hynitron CST328 @ I2C 0x1a | **`mtk-tpd` event3 live** (MT slots, BTN_TOUCH) | evdev reads + uevent pickup | **Proper and complete.** evdev is the interface; nothing missing |
| **Wheel + buttons** | OCH1970 hall sensor; kpd + PMIC keys | **event0–2 live** (KEY_POWER ×2, KEY_UP/DOWN) | evdev; duplicate-key merge; PTT = power hold ≥382 ms | **Proper and complete** |
| **Battery / power** | MT6357 gauge + MT6370 charger | **power_supply live**: capacity, status, charger type | Extensive measured power docs | Proper via sysfs; use for charge-aware appliance behavior |
| **Sensors** | Accel + gyro behind sensor hub (nanohub/IPI) | **Drivers registered** (`accel_hub_pl`, `gyro_hub`, `nanohub_ipi`) | Read via sensor hub | Available (tilt/wake features); optional |
| **MDP / scaler** | cmdq GCE (`/dev/mtk_cmdq`) | **Node live** | Unused — registers undocumented, closed `libdpframework.so` | Not practical; software scaling at 480x640 is free |
| **Modem / BT** | MT6631 combo + LTE | No modem char nodes found (`stpmtvl`/`ttyMT` absent) | Config claims BT+LTE drivers kept [needs verification] | Irrelevant for a WiFi/tailnet appliance |
| **USB gadget** | musb-hdrc | UDC live — this is how the console works today | Gadget keeps console + drive + FunctionFS + net | In active use by our base |

**Headline:** the premise "r1metal lacked an audio platform and GPU acceleration" is half right.
There **is no audio DSP or tunneled-playback platform to lack** — the hardware is a pure
convert/route/mix/amplify design, and r1metal drove the complete ALSA-SoC stack that exists
(their kernel patches are in *our* image). The GPU is genuinely absent, but that was a
**documented, measured decision** (closed userspace only), not an oversight. What our base
build lacks in audio/GPU terms is *userspace* — and that's the appliance track, by design.

---

## 1. Audio — the platform is complete; only userspace was ever missing

### What exists (probed tonight + kernel config)
- Card 0 `mt-snd-card` = MT6765 AFE + MT6357 PMIC converters + AW87xxx speaker amp
  (I2C bus 0 addr 0x58). Config: `CONFIG_SND_SOC_AW87XXX=y`,
  `CONFIG_MTK_SND_SOC_CODEC="mt6357"`, `CONFIG_MTK_SND_SOC_NEW_ARCH=y`.
- **34 PCM streams live** (`/proc/asound/pcm`): the workhorses are `MultiMedia1_Playback`
  (`pcmC0D0p`) and `MultiMedia1_Capture` (`pcmC0D1c`); also Voice_MD1/MD2, ULDL loopback,
  Deep_Buffer, HP impedance, VOIP-BT paths, ANC record, TDM debug, FM routes.
- Amp path **verified end-to-end tonight**: `aw87xxx` probed (chipid 0x76), `fw_load_init`
  entered, `i2c_probe: succeed`, kcontrols created; `aw87xxx_acf.bin` (850 B) is in our
  ramdisk and loaded — this closes the inventory's open item "[M] verify blob staged".
- Rates: playback 16/48 kHz, capture 16/24/48 kHz (24 kHz playback refused). S16_LE mono.
- Kernel patches that make streaming clean are **already in our image**: `0022`/`0023`
  (drain ≠ underflow; working silence-fill), `0009` (amp profile name case),
  `0034/0035/0120/0121` (aw87xxx parser), `0006` (wheel efficiency).
- Hardware facts (r1metal `docs/hardware/sound.md`, measured): speaker = one unit behind the
  MT6357 lineout + AW87xxx; two analog mics (main AIN0/conv1-left, second AIN2/conv2-right);
  **no audio DSP, no tunneled playback, no voice wakeup** — Rabbit's Android itself lists only
  software codecs. Preamp 24 dB ≈ max (SNR barely improves above 12 dB; r1metal chose 24 dB
  headroom-first). Several mixer controls have *side effects* on read (impedance measurement,
  IRQ counters) — listing controls is safe, reading those specific ones is not.

### What r1metal did in userspace — and why it's defensible
Raw ALSA ioctls (`sound/pcm.rs`, `sound/mixer.rs`), no library: open `/dev/snd/*`, set rate/
period/periods, `write`/`read` blocks, mixer via control ioctls. For a **static musl single
binary that is PID 1**, dragging in alsa-lib (or even its dependency graph) buys nothing: the
kernel interface is stable, the ioctl numbers are asserted against kernel layouts, and the
hard part — the mixer init sequences — is userspace policy either way. Their full documented
sequences (inventory §2, verbatim-reusable):

- **Speaker ON:** `Lineout_PGAR_GAIN = -2Db` → `Speaker_Amp_Switch = On` (codec hook loads
  profile `Music` from the ACF blob). **OFF:** `Speaker_Amp_Switch = Off`.
- **Mic ON (in order):** `Audio_MIC1_Mode_Select = DCCMODE` (settles ~50 ms vs 110 ms ACCMODE)
  → `Audio_MicSource1_Setting = ADC1` → `Audio_PGA1_Setting = 24Db` → `Audio_ADC_1_Switch = On`
  → `Audio_Preamp1_Switch = IN_ADC1`. **OFF:** preamp → `OPEN`, ADC switch → `Off`.
- Caveats: switch handlers read values as 64-bit even for enumerations — writes must zero the
  upper half. Buffering: capture 8 periods + playback 4 periods = exactly the six 4096-byte
  blocks of audio SRAM; calls use 3 periods (64 ms). Volume = userspace per-block gain
  (15-bit fixed, 3 dB steps); hardware lineout stays at -2 dB.

### "Proper" options for our appliance
| Option | What it is | Trade-off |
|---|---|---|
| **A. Raw ALSA ioctls in a small static daemon** (r1metal's path) | ~300–500 lines C/Rust; zero deps | We re-implement mixer semantics (all documented above) |
| B. tinyALSA (static C lib) | Thin wrapper over the same ioctls | Less code, small dep, still musl-static-friendly |
| C. Full alsa-lib + plugins | Standard userspace | Only sensible if the base ever grows a real glibc rootfs; overkill for initramfs PID-1 style |

All three consume the *same* kernel platform — there is no hidden "proper audio platform"
being bypassed, because the SoC's audio is deliberately DSP-less. **Recommendation: A or B**,
with r1metal's sequences as the spec. Their GPL sound-policy crates (`card.rs`, `call.rs`,
`echo.rs`, `resample.rs`, `pace.rs`, and the whole `jitter/` network-jitter subsystem) are a
complete walkie-talkie audio design we're legally free to study or reuse (GPL-2.0-or-later — see §License).

---

## 2. Display + GPU — r1metal's "shortcut" is the platform's real interface

### Display: fbdev is not a fallback here, it's the design
- Config: `CONFIG_MTK_FB=y` (+ assertion layer); **`CONFIG_DRM` explicitly not set** in
  `config.changes`, with the comment: *"The GPU, which only closed userspace drives, with the
  DRM core and the frame pacer that serve it"* — GPU and DRM were dropped **together**, as one
  decision. There is no KMS/DRM stack on this BSP to use "properly"; `mtkfb` *is* the display
  platform (panel `ili9883_boe_mipi_hd` from DTB, 60 Hz via patch `0002`).
- Live probe: `fb0` = 480x640, 32 bpp XRGB8888, `yres_virtual` 1920 (3 pages), stride 1920;
  `console=tty0` — **even our headless base already paints the kernel console onto the round
  panel**. `FBIOPAN_DISPLAY` is a zero-copy page flip in the overlay engine (no memcpy).
  `FBIOBLANK` blanks the panel *and powers touch+wheel down* (documented side effect).
  Backlight: plain leds-class sysfs, `lcd-backlight` max 255 — live.
- Panel init blocks ~0.6 s on unblank (measured by r1metal) — relevant for fast wake UX.
- r1metal's userspace: pure software renderer → mmap'd fbdev → triple-page ring → pan-flip
  (`impshell/src/display/fb.rs`, 202 lines, dependency-free — a clean reference for any blit UI).

### GPU: deliberately absent, with measured costs
- Hardware: PowerVR **GE8320**, BVNC 22.87.104.18. Stock kernel builds `pvrsrvkm` (DDK
  1.13@5776728) bound to `13000000.mfg_doma`, exposing `/dev/dri/card0`, `renderD128`,
  `/dev/pvr_sync`; `rgx.fw` loads at first open. The interface is **one opaque ioctl**
  (`DRM_IOCTL_PVR_SRVKM_CMD`, 27 bridge groups); userspace is **Imagination's closed bionic
  libraries**. Mesa's PowerVR driver does not support GE8320; mainline's
  `drivers/gpu/drm/imagination` supports other cores. (r1metal `docs/hardware/device.md`.)
- Cost of skipping, measured: continuous animation keeps **one little core at 400 MHz ~25%
  busy, ~3 mW** per the kernel's own power tables. On an 8×A53 device with a 480x640 UI, that
  is a rounding error. GPU has no independent rail (VCORE request) — using it costs power
  management complexity too.
- Verdict: **skip the GPU; r1metal's decision stands.** The only "proper" GPU path on this BSP
  means shipping proprietary bionic blobs against an opaque ioctl bridge — for a UI that
  software-renders at 3 mW.

### The future wrinkle: mainline MT676x is being brought up *right now*
- silex-linux-dandelion (Redmi 9A, MT6762G — same GE8320 BVNC, same DDK 1.13): as of
  **2026-11-26** their README claims (self-reported FACT): mainline **7.1** kernel; display/
  touch/audio/charging basics working; `pvrsrvkm.ko` + **Mesa Vulkan running** (draw, depth/
  blend, texture regressions pass); zero-copy KMS compositor `vk_kms2` at 720x1600 @ 58.4 fps;
  multi-layer compositor (8/16 layers); Wayland compositor with keyboard + dmabuf. Known gaps:
  3D frame time 3.05 ms vs vendor 1.96 ms, Wayland feature gaps, "audio收尾" (finishing) pending.
- The XDA thread (2026-11-21) shows the state days earlier: firmware boots, KCCB ring works,
  render node opens — but the power-completion handshake was still broken. So this moved fast
  and is still fast-moving; single maintainer, 0 stars — a promising signal, not a foundation.
- Implication for us: **none today** (our kernel is the 4.19 BSP; mainline MT6765 lacks the
  battle-tested WMT WiFi / mt-snd-card AFE routing / aw87xxx stack we rely on), but it's a
  genuine "someday" watch item: if mainline MT6765 matures, the R1 gets a real GPU + Wayland
  future. Board card added.

### Unused hardware ace: overlay planes + MDP
- `MTKFB_SET_OVERLAY_LAYER` / `MTKFB_SET_VIDEO_LAYERS` accept physical-address layers
  (RGB565/RGB888/ARGB/YUV422/UYVY) — hardware video overlay without CPU compositing. r1metal
  marked these "unused". `/dev/mtk_cmdq` (MDP: scale/rotate/color-convert via GCE) is live but
  its registers are undocumented (closed `libdpframework.so`) — not practical.
- Relevant only if the appliance ever shows video or camera preview; at 480x640 software is fine.

---

## 3. Video codecs + camera — properly reverse-engineered, and live in our kernel

- **`/dev/Vcodec` exists on the running device** (config: `CONFIG_COMMON_CLK_MT6765_VCODECSYS=y`,
  `CONFIG_MTK_JPEG=y`). One block: H.264 encoder + H.264 decoder + JPEG encoder. MediaTek spec:
  H.264 enc ≤1080p30; H.264 + HEVC dec ≤1080p30.
- r1metal's approach is the *proper* one available: they traced stock `libvcodecdrv.so`
  (32-bit Thumb, symbols kept) **in an emulator against a fake register block** and reproduced
  the encoder/decoder register sequences write-for-write — **no vendor code runs**. The ioctl
  surface is small (lock/unlock/wait, magic `'M'`; three `_IOW` size-4 calls suffice).
  `/proc/mtk_jpeg` (magic `'x'`: INIT/CONFIG/START/WAIT/DEINIT) for still captures.
- Buffer plumbing: **`/dev/ion` live**, CMA 344 MB total / ~329 MB free — codecs take ION fds.
- Camera: `/dev/camera-isp` + `/dev/kd_camera_hw` live (config `MTK_CAMERA_ISP=y`; DPE/FD
  support compiled out by r1metal's config.changes). Sensor Hi846 on an **MS35774 swivel**
  motor — `/sys/devices/platform/step_motor_ms35774/orientation` (0–180°) is live on our device.
- Walkie-talkie relevance: **zero for v1** (voice-only). It's the on-ramp if video ever joins:
  hardware H.264 decode for receiving, encode + JPEG for snapshots, swivel for aiming.

---

## 4. Input — fully proper, fully live, zero gaps

- Live evdev nodes: `event0` mtk-kpd (`KEY_POWER`), `event1` mtk-pmic-keys (`KEY_POWER` —
  duplicate, merge in userspace), `event2` **och1970_holl_key** (hall wheel → `KEY_UP`/
  `KEY_DOWN`, 50 ms poll, one detent per ≥30°), `event3` **mtk-tpd** (CST328 touch:
  `ABS_MT_POSITION_X/Y`, `TRACKING_ID`, `BTN_TOUCH`, ~35 Hz/finger).
- Touch registers *after* the key devices → consumers should pick it up via **uevent**
  (r1metal's pattern). Robustness patches `0014–0021`, `0116`, `0174/0175` are in our kernel.
- **PTT semantics reference** (what a walkie-talkie should copy): power button = PTT; press =
  click; held ≥ **382 ms** = hold-to-talk, recording starts *at press-down* and audio since the
  press is sent on release. Wheel + button are primary navigation; touch secondary.
- The "great keyboard" the user liked is **pure userspace UI** (on-screen QWERTY, 10×4, four
  layers, long-press alternates, character preview, spring animations) — there is no hardware
  keyboard. Steal the design; it's GPL.

---

## 5. Sensors, power, misc

- **Sensor hub**: `nanohub_ipi`, `accel_hub_pl`, `gyro_hub`, `sensor_hub_pl` drivers registered;
  config keeps `MTK_ACCELHUB`/`MTK_GYROHUB`/`NANOHUB` + custom accel/gyro. Accel available for
  tilt-to-wake / motion gestures; gyro for nothing obvious yet.
- **Battery**: `/sys/class/power_supply/battery` live (type Battery, capacity 100%, status
  Charging at probe time) + `mt6370_pmu_charger`, `mtk-gauge`, master/slave charger,
  `mtk_charger_type` (USB_DCP). Charge-aware appliance behavior (dock = charge + idle display,
  battery-sipping PTT mode) is a sysfs read away. r1metal has measured power docs
  (`power.md`, `battery.md`) including the 10 mΩ sense resistor + MT6357 gauge details.
- **Vibrator**: `/sys/class/leds/vibrator` (max 255) — haptic PTT feedback, live.
- **Modem/BT**: no `stpmtvl`/`ttyMT` nodes on our kernel; config.changes claims r1metal kept
  BT + LTE drivers "[needs verification]" — irrelevant for a WiFi/tailnet appliance either way.
- **USB gadget**: musb-hdrc UDC live; r1metal's gadget keeps console + mass storage + FunctionFS
  + network adapter. USB *host* was dropped entirely (R1 is only ever a gadget) — noted in
  config.changes with rationale.

---

## 6. Kernel provenance + config decisions worth knowing

- Our running Image = r1metal's build of **Rabbit's published GPL kernel**
  (`android_kernel_rabbit_mt6765`, branch `r1`, pin `8167c8c1087f`) + 265 patches; release
  string `4.19.191-r1metal`; built with LLVM 23.1.3, `-mcpu=cortex-a53`, ThinLTO. Their build
  reproduces the stock Image size (58,619/58,647 functions byte-identical to stock) — the other
  28 are later Rabbit fixes. The authoritative config is
  `r1metal-rabbit-r1-source/kernel/config` (+ `config.changes`).
- **Not** our kernel's config: `KERNEL_BUILD_DIR/ack_common/out/.config` (only
  965/1,688 r1metal config lines present — that tree is a separate ACK-based effort; don't grep
  it for capability questions).
- Config departures that matter for this audit: DRM + GPU dropped together (closed UM only);
  `SND_USB` + USB-host audio + all USB host dropped (gadget-only device); f2fs compression off;
  stack protector + `HARDENED_USERCOPY` kept despite the hardening strip (rationale: built-in
  drivers parse anything in radio range).

## 7. License note (reuse legality)

- **r1metal declares `GPL-2.0-or-later`** (workspace `Cargo.toml`; the LICENSE text carries the
  "any later version" paragraph) — **exactly r1walkie's license**, so combining creates no
  relicensing friction. (Earlier notes in this session said "GPLv2" — corrected here, in
  FINDINGS and on the board.) `docs/credits.md` carries per-crate attribution obligations:
  Material Symbols icons (Apache-2.0), Spleen fonts (BSD-2-Clause), f2fs layout arithmetic from
  GPL-2.0 f2fs-tools, AAC per ISO/IEC 14496-3/13818-7 — reproduce the relevant lines in
  r1walkie's NOTICE for anything lifted.
- Everything referenced above — funcore's codec suite (opus, aac, h264, vp8, vp9, jpeg, mp4,
  zstd, qr), the sound-policy crates (`card`, `call`, `echo`, `resample`, `pace`, `level`,
  `record`, `volume`, `jitter/`), the evdev decoder, `fb.rs` — is reusable as code or design
  under GPL-2.0-or-later. A full ingredient catalog for r1walkie reuse (`r1metal-reuse-map`) accompanies this research.
- The Rabbit kernel tree itself is GPL-published (source available under the mod project).

## 8. Recommendations for the appliance track (walkie-talkie)

1. **Audio first, r1metal's way**: small static daemon; raw ALSA ioctls (or tinyALSA); the exact
   mixer sequences from inventory §2; 48 kHz S16 mono; PTT on `KEY_POWER` hold ≥382 ms with
   record-from-press-down; wheel for volume. Kernel side is already done and verified — no
   kernel changes needed. Reuse/study funcore's GPL `card.rs` policy + jitter buffer; Opus for
   the wire.
2. **UI on fbdev**: mmap `/dev/fb0`, triple-page ring, `FBIOPAN_DISPLAY` flip (`fb.rs` is a
   202-line reference), software renderer, backlight via leds sysfs; the praised on-screen
   keyboard is a design to copy. Mind `FBIOBLANK` gating touch/wheel, and the ~0.6 s panel-init
   on unblank.
3. **No GPU.** Documented, measured, decided. Revisit only if mainline MT676x matures (watch).
4. **Video codecs are there if ever needed** (`/dev/Vcodec`, r1metal's register traces as spec;
   ION live). Not v1.
5. **Battery-aware behavior** via power_supply sysfs (dock vs portable profiles).
6. **Keep the base appliance-free**: every capability above is userspace on the already-verified
   kernel — this audit found zero reasons to touch the kernel for the appliance. That's the
   "base first, appliance second" strategy paying off.

## 9. Open items / unverified

- **Touch live-event test**: device3 registered with correct capabilities, but no live finger
  test was run (read-only constraint tonight).
- **Modem/BT driver state** in our kernel: config.changes says kept; no char nodes found —
  verify only if cellular/BT ever matters.
- **dandelion project claims** are self-reported by a single maintainer (0 stars) — treat as a
  strong signal for the GPU future, not as verified fact for our device (different SoC variant:
  MT6762G vs MT6765).
- Kernel Image provenance chain (which exact build produced the booted `#754` Image) is taken
  from FINDINGS/skill records, not re-derived tonight.