# A/B boot-fallback semantics — Rabbit R1 (r1distro / ab_flash.py)

> **EMPIRICAL CORRECTION (2026-12-14, FINDINGS session 7):** the recommendation below was
> **falsified on hardware** the night it landed: with the target written fresh (`0x0F`), LK
> skipped it, booted the marked lower-priority slot, and **zeroed the unmarked info byte at
> boot** (`0x0F` -> `0x00`, promoting the booted slot `0x9E` -> `0x9F`). The working manual
> strategy is a **marked target** (`0x9F`: prio 15, tries 1, successful=1) — activated in both
> wireless directions. The S2/S6 "unmarked slots boot" evidence came from `set_active`-created
> state (USB flow), which manual 32-byte writes don't replicate. Section 5's failure-mode
> analysis still holds for `set_active`-created slots; for manual writes, marking the target
> is mandatory. `tools/ab_flash.py` implements the corrected strategy. Separate finding:
> `bootreason=kernel_panic` labels ANY forced restart (a clean `reboot -f` on a healthy
> device shows it too) — it is not panic evidence.


Research date: 2026-12-13. Method: strictly read-only inspection of the r1metal source tree,
our tools, FINDINGS.md, the stock partition dump (`STOCK_BACKUP_DIR/dump/`), the
stock getvar capture, and the compiled LK binaries. **No device contact, no source edits.**
Every claim is marked **[V]** (verified — file:line or artifact cite) or **[I]** (inference,
confidence in parentheses).

Paths relative to `PROJECT_DIR/` unless absolute. Shorthands:
`slots.rs` = `r1metal-rabbit-r1-source/crates/funcore/src/hw/slots.rs`,
`storage/slots.rs` = `r1metal-rabbit-r1-source/crates/impshell/src/storage/slots.rs`,
`mark_slot.c` = `r1-419/work/mark_slot.c`, `init.sh` = `r1-419/initramfs/root/init.sh`,
`ab_flash.py` = `r1-419/tools/ab_flash.py`, `boot.md` =
`r1metal-rabbit-r1-source/docs/hardware/boot.md`, `dmesg` =
`r1-419/dmesg-20261211-210621.txt`, `getvar` = `STOCK_BACKUP_DIR/r1_getvar_all.txt`.

---

## 0. TL;DR

- `mark_slot`/`mark_booted` writes **only** the booted slot's info byte (priority kept, tries set
  to 1, successful bit set) + CRC — and **only when the slot is not already marked successful**;
  when it already is, it is a complete no-op **[V]**. It never touches bytes[0:4] (the ASCII slot
  suffix `"_a"`/`"_b"`) or any other field **[V]**.
- **LK source is not in the project** — only compiled `lk_a.bin`/`lk_b.bin` (1 MiB each) whose
  embedded strings, plus r1metal's `boot.md` and on-device observations, allow a reconstruction
  **[V for absence; I for the reconstruction]**.
- Best-evidence selection model: **highest-priority slot that is not exhausted/unbootable wins;
  unmarked slots are booted but accumulate `tries` each boot; at ~7 tries LK marks the slot
  unbootable and moves to the other slot** **[I med-high]**. An **unmarked** high-priority slot
  *is* selected — LK does not refuse it — proven empirically on this device **[V]**.
- **Recommendation (§5 + final section): `ab_flash.py` should write the target slot as
  prio 15 / tries 0 / successful 0** (a fresh, unmarked slot — the same state LK's own
  `set_active` leaves after an r1metal flash) **and force the other slot to prio 14 /
  successful 1.** This keeps automatic rollback for pre-init failures under every model of LK
  behavior consistent with the evidence; pre-setting successful=1 on the target is safe only
  under one of two unresolved models.

---

## 1. Q1 — What `mark_booted` / `mark_slot` do on every boot

### 1.1 The marking operation (exact fields)

`mark_successful(block, slot)` — `slots.rs:102-120` **[V]**:

1. Validates magic `BCAB` @ bytes[4:8] (`slots.rs:16-18,103-105`) and CRC-32 over bytes[0:28]
   (`slots.rs:23,106-108`); rejects slot ≥ `block[9] & 7` (`slots.rs:19,109-111`).
2. **If the slot's info byte already has bit 7 (`SUCCESSFUL=0x80`, `slots.rs:26`): returns
   `Mark::Clean` and changes nothing** (`slots.rs:112-115`). The caller then writes nothing
   (`storage/slots.rs:19-22`; `mark_slot.c:117-122`). ⇒ **On an already-marked slot, every boot
   is a full no-op: no info-byte write, no CRC rewrite.** (r1metal logs only the Dirty case —
   `crates/impshell/src/app/mod.rs:90` + `MARKED_LINE` at `slots.rs:57`.)
3. Otherwise (unmarked → marking): `info = (info & 0x0F) | (MARKED_TRIES << 4) | 0x80`
   (`slots.rs:116`, `MARKED_TRIES = 1` at `slots.rs:27`). Field by field:
   - **priority (bits 0-3): preserved** (`slots.rs:24,116`; `mark_slot.c:33,123`).
   - **tries (bits 4-6): set to 1** — yes, promoting a slot resets the try counter
     (`slots.rs:25,27,116`; `mark_slot.c:33-36,123`). Observed on device: `0x6f → 0x9f`
     (FINDINGS.md:254-257) **[V]**.
   - **successful (bit 7): set to 1** (`slots.rs:26,116`).
   - Bytes[0:4] (suffix), byte[8] (version=1), byte[9] (slot_count), bytes[10:12], each slot's
     second info byte ([13]/[15]), everything else: **untouched** **[V]** — the only writes are
     `block[info]` and `block[28:32]` (`slots.rs:116-118`; `mark_slot.c:123-128`).
4. CRC-32 (zlib) recomputed over bytes[0:28], stored LE @ [28:32] (`slots.rs:117-118`;
   `mark_slot.c:124-128`); 32 bytes written back + `sync_all`/`fsync`
   (`storage/slots.rs:20-21`; `mark_slot.c:130-137`).

### 1.2 When it runs and what surrounds it

- r1metal: `mark_booted(cmdline)` parses the slot from `androidboot.slot_suffix=` on the kernel
  command line (`storage/slots.rs:12-14`; `slots.rs:28-29,92-99`), opens `para` by PARTNAME
  uevent scan (`storage/slots.rs:15`; `boot.md:71`; `para` = `/dev/mmcblk0p2` pinned by the test
  at `crates/funcore/src/hw/uevent.rs:288-295`) **[V]**, then does §1.1 and **only writes when
  Dirty** (`storage/slots.rs:19-22`) **[V]**. Called once at app start
  (`crates/impshell/src/app/start.rs:170`) and re-attempted on every block-add uevent until it
  succeeds (`app/mod.rs:88-99`; `app/serve.rs:218-220`; `slots.rs:61-84` `Marking::is_due`) **[V]**.
- Our distro: `/sbin/mark_slot` (C port, `mark_slot.c`) runs once from init §6a2 — **before WiFi
  (§6b), SSH and Tailscale** (`init.sh:138-150`) **[V]**. Same no-op-when-marked logic
  (`mark_slot.c:117-122`) **[V]**; its stdout is klogged every boot (`init.sh:143-146`).
- `tell_booted` (write `"0"` to `/proc/pl_lk`, `storage/slots.rs:26-30`; `mark_slot.c:141-143`)
  is **expdb log bookkeeping, not the fallback decision** — it clears the preloader's SRAM flag
  and records the boot phase (`boot.md:71`; FINDINGS.md:338-345; observed kernel lines
  `log_store: not boot up, don't store log to expdb` at `dmesg:3317`) **[V]**.

### 1.3 Answer to Q1, condensed

Per boot, on a slot that is **already** marked successful: nothing — no write at all. On a slot
that is **not** marked: info byte ← priority | 1<<4 | 0x80 (tries reset to 1, successful set,
priority kept), CRC recomputed, one 32-byte write + sync. The header bytes[0:4] are never written
by the marker — see §2.

---

## 2. The observed per-boot control-block drift (0x62→0x61) — who writes it

Observation (task context; consistent with FINDINGS.md:141-143, "re-mark + re-CRC the control
block at every boot, so the live block's bytes (and CRC) drift from what was written"): across
reboots a header byte changes `0x62 → 0x61` and the CRC is recomputed, priorities preserved.

- `0x62` = `'b'`, `0x61` = `'a'`. Bytes[0:4] of the control block hold the **ASCII slot suffix**:
  the stock `para` dump @0x800 begins `5f 61 00 00` = `"_a\0\0"` and matches `current-slot: a`
  (`getvar:127`) **[V]**; r1metal's STOCK test vector begins `_, b` (`slots.rs:126-129`) **[V]**.
  So the drifting byte is the suffix field and it tracks the slot that booted **[I high]**.
- Neither `mark_successful` nor `mark_slot.c` ever writes bytes[0:4] (§1.1) **[V]**, and
  `build_switch_block` copies them through unchanged (`ab_flash.py:158`) **[V]**. ⇒ The suffix
  (and the CRC covering it) is rewritten by **LK at boot** **[I high]**. A `0x62→0x61` change
  therefore means the *booted slot actually changed* between the two reads — e.g. across an
  `ab_flash` cycle targeting slot a while the device ran b (the active slot alternates with each
  flash, FINDINGS.md:38-40,137-140) — or LK corrected a stale suffix our switch block carried
  over **[I med]**.
- Whether the *info* byte is also rewritten every boot depends on the unresolved Model 1 vs
  Model 2 question (§4.2). FINDINGS.md:109-113 and :141-143 assert the marker rewrites every
  boot; the code says that is only true when the successful bit is clear at init time **[V for
  the code]**. One real-boot data point exists: `dmesg:3708` logs r1metal's
  `boot slot marked successful` (the Dirty-case log, `slots.rs:57` + `app/mod.rs:90`) — i.e. on
  that boot the slot **was** unmarked at init and got written. That capture also shows a prior
  incomplete boot (`log_store: not boot up`, `dmesg:3317`) and `bootreason=kernel_panic` on the
  cmdline (`dmesg:25`), from an era of frequent reflashes (which reset the mark,
  FINDINGS.md:344-345) — so it is consistent with both models and does not discriminate **[V
  for the observation; I med for the reading]**. The clean future discriminator: our `init.sh`
  klogs mark_slot's full stdout every boot (`init.sh:143-146`) — `"already successful"` ⇒ the bit
  survived (Model 1); `"marked successful info=XX->YY"` on every boot ⇒ LK clears it (Model 2)
  **[I: method]**.

---

## 3. Q2 — Is LK source available? (No.) What we do have

**No LK/bootloader source tree exists anywhere in the project** — searched
`r1metal-rabbit-r1-source/`, `r1-419/`, `r1-66/`, `github/r1base/` and
`STOCK_BACKUP_DIR/`: no `bootable/`/`lk*` source dirs, no `.c`/`.h` implementing
the boot-control symbols **[V]**. (`r1-66/refs/bf61/bf61_vendor/make_lk_patch.py` binary-patches
an LK image of a *different* device (BF61, `/mnt/f/...`) — not R1 source **[V]**.) What exists:

1. **Compiled stock LK**: `STOCK_BACKUP_DIR/dump/lk_a.bin`, `lk_b.bin` (1 MiB,
   MediaTek MKIMG header, name `lk` @0xC) **[V]**. Embedded strings (via `strings`) include —
   all **[V]** as string evidence:
   - `[LK] boot_ctrl magic number is not match %x , BOOTCTRL_MAGIC = %x`
   - `[LK] boot_ctrl magic number is match, compare priority %d, %d` ← **priority comparison
     between the two slots when the magic matches**
   - `[%s:%d] p_AB_suffix: %s, AB_retry_count: %d`, `[LK] get_retry_count failed, slot: 0x%x`
   - `set_not_boot_mode failed, slot: 0x%x`, `get_bootable_status failed, slot: 0x%x` ← LK can
     mark a slot "not boot" (unbootable) and queries bootable status
   - `[LK] check_suffix_with_slot failed, slot: 0x%x`, `[LK] set boot part to slot %d fail`
   - fastboot getvar names: `slot-retry-count:a/b`, `slot-unbootable:a/b`,
     `slot-successful:a/b`, `current-slot`, `slot-count`; a `set_active:` handler with
     `set slot a failed!` / `set slot b failed!`
   - `androidboot.slot_suffix=%s androidboot.slot=%s` (LK appends the suffix to the kernel
     cmdline; seen live at `dmesg:25`)
   - source-file paths `app/mt_boot/mt_boot.c`, `platform/common/boot/boot_info.c` (MediaTek LK2
     tree layout — confirms upstream exists but is not vendored here).
2. **Live getvar snapshot** (stock device): `slot-retry-count: 1` both slots, `slot-unbootable:
   no`, `slot-successful: yes`, `slot-count: 2`, `current-slot: a` (`getvar:120-127`) **[V]**.
3. **Stock control block** (`dump/para.bin` @0x800, parsed directly):
   `5f 61 00 00 | 42 43 41 42 | 01 02 | 00 00 | 9f 00 | 9e 00 | … | crc c5020ee9`
   → suffix `"_a"`, version 1, slot_count 2, **slot a: prio 15 / tries 1 / successful**,
   **slot b: prio 14 / tries 1 / successful**; stored CRC matches `zlib.crc32(bytes[0:28])` **[V]**.
4. **r1metal's `boot.md`** — secondary documentation of LK behavior written by the r1metal
   authors from their own analysis (cited below; **[V]** as "r1metal documentation states", not
   as primary source).

So Q2's "exact boot-slot selection" can only be **reconstructed** — Q3 applies.

---

## 4. Q3 — Best-evidence reconstruction of LK slot selection

### 4.1 What is solid

| # | Claim | Status |
|---|---|---|
| S1 | LK reads the 32-byte `bootloader_control` block at `para+0x800`, checks the BCAB magic, and on match **compares the priorities of the two slots** | **[V]** lk_a.bin string `compare priority %d, %d`; block layout `slots.rs:16-27`, `boot.md:59` |
| S2 | **Priority-first selection, not successful-first**: an *unmarked* (successful=0) slot with higher priority is still selected over a marked lower-priority slot | **[V]** empirical: during the mark_slot-bug era slot b was `0x6f` (prio 15, tries≈6, **unmarked**) while slot a was `0x9e` (prio 14, marked) — and the device kept booting **b**, accumulating tries across ~6 boots (FINDINGS.md:254-257, 165-170) |
| S3 | **Unmarked slots accumulate `tries` per boot**; the field is 3 bits (bits 4-6), saturating at 7 | **[V]** for the accumulation (tries≈6 observed on a booting-but-unmarked slot, FINDINGS.md:256); **[I med-high]** for the 7-cap (3-bit width, `slots.rs:24-25`; "falls back … after ~7 boots", `mark_slot.c:6-9`; `init.sh:138-141`) |
| S4 | **When tries are exhausted, LK marks the slot unbootable (`set_not_boot_mode`) and moves to the other slot** | **[V]** as documented behavior: `boot.md:82` "…on a charger the R1 starts again into the same, **until the slot's tries are spent and LK moves to the other**"; lk strings `set_not_boot_mode failed` + getvar `slot-unbootable` |
| S5 | **A panicking, unmarked slot falls back automatically after the tries run out — proven twice on this device** | **[V]** FINDINGS.md:280-283: "**Proven twice:** the v2 boot-loop fell back to r1metal automatically; slot *a* remains the untouched fallback" (v2 kernel-panicked before init ⇒ never marked ⇒ tries climbed ⇒ fallback) |
| S6 | LK's own `set_active` (fastboot) **leaves the activated slot needing an OS mark**: "Every reflash resets the mark → re-mark after each flash" | **[V]** FINDINGS.md:344-345; r1metal's flash flow zeroes `para[0:0x1004]` (update marker) and comments "this clears the slot control block, so set_active must follow" (`crates/flasher/src/flash.rs:196-208`; `boot.md:55`); `set_active:<slot>` is an LK fastboot command (`crates/flasher/src/link/fastboot.rs:129-130`) |
| S7 | LK appends `androidboot.slot_suffix=_a/_b` to the kernel cmdline; the OS marker keys off it | **[V]** lk string + live cmdline (`dmesg:25`); `slots.rs:28-29,92-99` |
| S8 | LK (not the OS) maintains the suffix field bytes[0:4] and the CRC | **[I high]** (§2: no userspace writer exists; stock suffix == `current-slot`) |

### 4.2 The one genuinely unresolved question: treatment of a *marked* slot that fails to boot

Stock state (both slots marked, tries=1, device booted many times under Rabbit OS) shows **tries
stayed at 1** on marked slots (§3.3). Two models fit all evidence so far:

- **Model 1 — "marked = trusted, no counting."** LK only increments `tries` for slots whose
  successful bit is clear; a marked slot is booted unconditionally (priority permitting) and
  never falls back, even if it panics before init. Fits: stock tries=1 while the OS marks once
  and the mark is a no-op afterwards (§1.1), so nothing would reset a growing counter.
  *Consequence:* pre-marking a fresh image ⇒ **no automatic rollback if that image dies before
  init**.
- **Model 2 — "LK re-evaluates every boot."** LK clears (or ignores) the successful bit at boot
  start and counts the selected slot each boot; the OS re-mark (tries=1) happens after every
  healthy boot, so marked slots read tries=1 in steady state. Fits: stock tries=1 as well; also
  fits FINDINGS.md:141-143's claim of a per-boot rewrite and the Dirty mark observed at
  `dmesg:3708`. *Consequence:* pre-marking still yields fallback after ~7 failed boots.

No available artifact decisively discriminates the models (LK source absent; device contact
forbidden; `dmesg:3708` is explainable both ways — §2). **The recommendation below is
deliberately robust to both** **[I: framing]**.

### 4.3 Other reconstruction details (all inference)

- Magic/CRC-invalid block ⇒ default behavior unknown (probably the suffix field or slot a);
  never observed, never needed — our tool always writes a valid block **[I low; irrelevant in
  practice]**.
- Exact fallback threshold "~7": consistent with the 3-bit counter and all observations, but the
  constant was not extracted from the binary **[I med-high]**.
- "Unbootable" has no dedicated bit in the 8-bit info byte (prio/tries/successful fill all 8
  bits) ⇒ it is either the tries-saturation itself or one of the unused bytes ([10:12], [13],
  [15]; all zero in stock) **[I med]**. Practical consequence: resetting the target's info byte
  to `0x0F` and its second byte to `0x00` (stock values) should clear any exhausted/unbootable
  state **[I med]**.

---

## 5. Q4 — Failure-mode analysis of the two marking strategies for `ab_flash.py`

Current behavior: `build_switch_block` (`ab_flash.py:145-166`) changes **only the priority
nibbles** — target→15, other→14 (`ab_flash.py:161-162`) — and **preserves each slot's
tries+successful bits** (docstring, `ab_flash.py:148-150`) **[V]**. Note: the tool does *not*
itself set bit 7; in the current both-slots-marked device state (FINDINGS.md:38-40) the target
therefore stays **marked successful** after the switch, yielding `0x9f`/`0x9e`-style bytes.

### (a) New image kernel-panics before init runs (`mark_slot` never executes)

| Strategy | Model 1 (marked=trusted) | Model 2 (LK re-counts) |
|---|---|---|
| **Pre-set / preserve successful=1 on target** (current de-facto behavior) | **Boot-loop with NO automatic fallback**: LK keeps selecting the prio-15 marked slot forever; the intact old slot (prio 14) is never chosen. Recovery = USB console/fastboot only. | Fallback after ~7 failed boots (tries climb despite the mark). |
| **Leave successful=0, tries=0 on target** (proposed) | Fallback after ~7 failed boots — **demonstrated twice on this exact device** (v2 boot-loop, FINDINGS.md:280-283; S5) | Same: fallback after ~7. |

⇒ Leaving the target unmarked is safe under **both** models; pre-marking is safe under only one.

**Does successful=0 risk LK refusing to boot the new slot at all? No — empirically disproven.**
S2: an unmarked prio-15 slot (b, `0x6f`) was selected and booted repeatedly over a marked
prio-14 slot (a, `0x9e`) — FINDINGS.md:254-257 **[V]**. S6: r1metal's own flash flow leaves the
activated slot unmarked ("every reflash resets the mark → re-mark after each flash",
FINDINGS.md:344-345) and that flow is proven working. The tries counter exists precisely to give
a fresh slot up to ~7 attempts **[I med-high for the mechanism, V for the behavior]**.

### (b) New image boots to init but networking/SSH broken

`mark_slot` runs at init §6a2, **before** WiFi (§6b), dropbear and tailscaled
(`init.sh:138-150`) **[V]** ⇒ the slot gets marked successful seconds into boot regardless of
network health. Under **both** strategies and **both** LK models there is **no automatic
rollback** for this failure mode: the mark (r1metal semantics: "userspace came up" = success)
has already been set, and LK's fallback only guards pre-mark failures. This is inherent to the
marker's placement, not to ab_flash's choice. Mitigations (unchanged by this research): the
other slot keeps a known-good image (prio 14); `ab_flash.py` already polls for recovery and
reports failure (`ab_flash.py:344-379`) **[V]**; USB CDC-ACM console + fastboot remain the
recovery floor (`ab_flash.py:14-16`; FINDINGS.md:114-118). A future image-level improvement
(health-gated marking — mark only after network verification, or a second "confirm" step) would
extend rollback coverage to (b), at the cost of burning tries on legitimately slow networks
**[I: design note]**.

### Net assessment

- "Pre-set successful=1": fails catastrophically (permanent boot-loop) under Model 1 for failure
  mode (a); Model 1 is at least as well-supported by the stock evidence as Model 2 (§4.2).
- "Leave successful=0, reset tries": graceful under every model for (a); identical to the other
  strategy for (b). **Strictly dominates.**

---

## Appendix A — Key citations index

| Evidence | Location |
|---|---|
| Control-block constants (`para`@9, offset 0x800@11, MAGIC_AT 4@18, slot_count@19, CRC@23, prio mask@24, tries shift@25, SUCCESSFUL@26, MARKED_TRIES=1@27, suffixes@28-29) | `slots.rs:9-29` |
| `mark_successful`: magic/CRC/slot validation, no-op-when-marked, mark write, CRC recompute; STOCK vector (suffix "_b") | `slots.rs:102-120, 126-129` |
| `MARKED_LINE` (Dirty-only log) + `Marking` retry helper | `slots.rs:57, 61-84` |
| `mark_booted` read→mark→write-only-if-Dirty; `tell_booted` via `/proc/pl_lk`; expdb partition | `storage/slots.rs:8-30`; `crates/funcore/src/fs/kedump.rs:9` |
| mark_slot wrapper (logs Dirty) + retry-on-uevent; call sites | `app/mod.rs:88-99`; `app/start.rs:170`; `app/serve.rs:218-220` |
| C port (deployed `/sbin/mark_slot`): same semantics, "~7 boots" comment, char-literal key | `mark_slot.c:6-9, 33-36, 57-70, 117-143` |
| init runs the marker before networking; klogs its stdout every boot | `init.sh:138-150` |
| Update marker zeroes `para[0:0x1004]`; "clears the slot control block, so set_active must follow"; `set_active:<slot>` fastboot cmd | `crates/flasher/src/flash.rs:196-208, 211-229`; `crates/flasher/src/link/fastboot.rs:129-130` |
| LK behavior docs: BCAB block@59; marker word @0x1000 + `set_active` rewrites the block@55; mark-after-boot via slot_suffix@71; dm-verity loop "until the slot's tries are spent and LK moves to the other"@82; vbmeta-open flags 3@24 | `boot.md:24, 44-82` |
| ab_flash switch-block construction (priority-nibble-only edits today; suffix passthrough); para write+verify; reboot+poll | `ab_flash.py:145-166, 158`; :327-342; :344-379 |
| Stock para control block (parsed): suffix "_a", a=0x9f, b=0x9e, CRC ok | `STOCK_BACKUP_DIR/dump/para.bin` @0x800 |
| Stock getvar: retry-count 1/1, unbootable no/no, successful yes/yes, slot-count 2, current-slot a | `getvar:120-127` |
| Compiled LK strings (priority compare, retry count, set_not_boot_mode, getvar names, slot_suffix) | `STOCK_BACKUP_DIR/dump/lk_a.bin` (`strings`) |
| Empirical: unmarked prio-15 b (`0x6f`, tries≈6) booted over marked prio-14 a (`0x9e`); mark fix `0x6f→0x9f`, crc `2f61002e` | `FINDINGS.md:254-257` |
| Empirical: scrubbed-literal bug → b never marked → "fallback armed"; char-literal fix | `FINDINGS.md:165-170` |
| Empirical: v2 pre-init boot-loop fell back automatically, twice; slot a untouched fallback | `FINDINGS.md:280-283` |
| Empirical: prio 15 beats 14, flipping nibbles switched the boot slot; USB fastboot = recovery floor | `FINDINGS.md:114-118` |
| Empirical: active slot alternates per flash; both slots = v4.3 | `FINDINGS.md:38-40, 137-140` |
| "Every reflash resets the mark → re-mark after each flash"; marking = mark_booted + tell_booted | `FINDINGS.md:338-345` |
| Live cmdline carries `androidboot.slot_suffix=_b` + `bootreason=kernel_panic`; expdb "not boot up"; **Dirty mark observed on a real boot** (`r1metal: boot slot marked successful`) | `dmesg:25, 3317, 3708` |
| `para` = mmcblk0p2 pinned by uevent test | `crates/funcore/src/hw/uevent.rs:270, 288-295` |

---

## Recommendation

**In `build_switch_block` (`ab_flash.py:145-166`), replace the priority-only edits with a full
reset of the two slot info bytes** (offsets 12/14, second bytes 13/15; stock-verified layout,
§3.3):

```python
# target: fresh, unmarked, highest priority -> boots first; counted until init marks it
b[t_off]     = 0x0F          # prio 15, tries 0, successful 0
b[t_off + 1] = 0x00          # clear any stale state byte (stock value; clears
                             #   exhaustion/unbootable if encoded there — I med)
# other: known-good fallback (it is the running slot, by definition), trusted
b[o_off]     = (b[o_off] & 0x70) | 0x8E   # keep tries bits, force successful=1, prio 14
# (leave b[o_off + 1] as-is; stock 0x00)
```

then recompute the CRC over bytes[0:28] exactly as today (`ab_flash.py:163-164`).

**Why this is the safest marking strategy that preserves automatic rollback:**

1. **Mode (a) rollback restored.** A fresh unmarked target that panics before init accumulates
   tries and, after ~7 attempts, LK marks it unbootable and boots the other slot — the exact
   behavior proven twice on this device (S5) and documented by r1metal (S4). Pre-marking removes
   that guarantee under Model 1 (§5a).
2. **No boot-refusal risk.** Unmarked high-priority slots are selected and booted (S2, S6) —
   leaving successful=0 does **not** risk LK skipping the new slot.
3. **Healthy images are unaffected.** First boot of a good image runs `mark_slot` within seconds
   (init §6a2) → target becomes prio 15 / tries 1 / successful 1 — byte-identical to today's
   steady state (`0x9f`-style). The unmarked window is one boot.
4. **It matches the vendor-sanctioned state.** After r1metal's own `flash` + `set_active`, the
   activated slot is unmarked and must be re-marked by the OS (S6). We mimic LK's own post-flash
   state instead of forging an "already proven" mark.
5. **Self-healing across flashes.** After a fallback event the failed target sits exhausted; the
   next `ab_flash` run rewrites it to `0x0F/0x00`, clearing tries/exhaustion before re-use.
6. **Forcing successful=1 on the other slot is sound**: at flash time it is the *running* slot —
   known-good by definition — and a trusted fallback means the rollback target boots immediately
   without burning its own tries budget. (Normalizing it to `0x9E` instead is equally fine.)

**Optional hardening (same file, low risk):**

- Optionally write the target's suffix `"_a\0\0"`/`"_b\0\0"` into bytes[0:2] so the block is
  self-consistent before LK rewrites it (cosmetic; the proven flashes already tolerate a stale
  suffix — `ab_flash.py:158` copies it through and both directions worked,
  FINDINGS.md:104-107,137-140) **[I high harmlessness]**.
- Optionally write the update-marker word (`1`, LE) at `para+0x1000` before rebooting, as
  r1metal's flasher does, to suppress a stale dm-verity warning screen (`boot.md:44-55`;
  `flash.rs:196-208`). Not needed for our vbmeta-open images (flags 3, no verification —
  `boot.md:24`), but cheap insurance **[I med necessity]**. Do **not** zero the first 0x1004
  bytes like r1metal does — that would wipe the control block we just wrote; a single 4-byte
  write at offset `0x1000` (sector 32 of `para`) is enough.
- Post-boot verification already exists (`ab_flash.py:355-379` checks slot + version over SSH);
  additionally reading back the control block after recovery and asserting target
  `successful=1` would confirm `mark_slot` ran on the new image — a cheap health signal for
  mode (b) **[I: nice to have]**.

**Residual risks / honest limits:**

- The ~7-attempt fallback window means a mode-(a) failure is not instantaneous: the device will
  reboot-loop up to ~7 times before landing on the old slot. Each cycle is unattended; battery
  and eMMC wear are negligible, but the operator should expect the loop (S3-S5) **[I med-high]**.
- Mode (b) (init up, network dead) has **no** automatic rollback under any strategy (§5b); the
  recovery floor stays USB console / fastboot + the known-good other slot.
- The exact LK threshold constant, the unbootable-state encoding, and Model 1 vs Model 2 were
  not extractable without LK source or device tests (§4.2-4.3). The recommendation is
  deliberately invariant to those unknowns, but they remain open. A zero-risk future
  discriminator: grep the boot kmsg for mark_slot's logged line (`init.sh:143-146`) —
  `"already successful"` ⇒ Model 1; `"marked successful info=…"` on every boot ⇒ Model 2.
