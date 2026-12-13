# R1 distro time-sync feasibility (v4.4 planning)

Date: 2026-12-13. Scope: local analysis only — no device contact, no source files modified.
Target script: `r1-419/initramfs/root/init.sh` (v4.3, 215 lines). Patch is DRAFTED below, NOT applied.

**Verdict: fully feasible.** The staged busybox includes every needed applet (`ntpd` with `-nq`, `hwclock`, `date -s`, `adjtimex`, plus `timeout`), the kernel config builds the MT6397 PMIC RTC driver and seeds the system clock from `rtc0` at boot (`CONFIG_RTC_HCTOSYS`), and the exact NTP command pattern was verified working in a `linux/arm64` container. Total added boot cost: ~0 s when NTP succeeds on first peer, bounded ~10–12 s worst case offline.

---

## 1. Busybox applet inventory (verified, not inferred)

Staged binary: `r1-419/initramfs/root/bin/busybox` — ELF 64-bit ARM aarch64, musl-linked (`/lib/ld-musl-aarch64.so.1`), **BusyBox v1.38.0** (Alpine build, 2026-12-01). Symlinks already present in the initramfs:

| Applet | Symlink (exists) | Capability verified |
|---|---|---|
| `ntpd` | `usr/sbin/ntpd -> /bin/busybox` | **Yes — supports `-q` ("Quit after clock is set") and `-n` (foreground)**, also `-d`, `-w`, `-S PROG`, `-p PEER`. Full usage confirmed via `--help` in docker. |
| `hwclock` | `sbin/hwclock -> /bin/busybox` | Yes — `-s` (system from RTC), `-w` (RTC from system), `-f DEV`, `-u`. |
| `date` | `bin/date -> /bin/busybox` | Yes — **supports `-s TIME`**, `%Y`, `%s`, RFC-3339 output. |
| `adjtimex` | `sbin/adjtimex -> /bin/busybox` | Yes — read/set kernel time variables (only needed for slewing; not required for a one-shot step). |
| `timeout` | `usr/bin/timeout -> /bin/busybox` | Yes — needed to bound the ntpd wait (see §4). |
| `pidof` | `bin/pidof` | Yes (used in verified probe pattern). |

Method: `busybox --list | grep` plus per-applet `--help` executed inside `docker run --rm --platform linux/arm64 alpine:3.19` with the staged binary bind-mounted read-only. The applet list in `r1-419/initramfs/root/etc/busybox-paths.d/busybox` (lines 7 `sbin/adjtimex`, 45 `bin/date`, 97 `sbin/hwclock`, 180 `usr/sbin/ntpd`, 261 `usr/bin/timeout`) matches the binary's actual applet table.

**Live functional test (container, internet NTP — not the device):**
- `timeout 8 ntpd -nq -p time.cloudflare.com` → rc=0, clock stepped.
- Same with `time.google.com` and `pool.ntp.org` → rc=0 each.
- Unreachable peer (`192.0.2.1`) → killed by `timeout` after 5 s, rc=143 — confirms the bounding pattern works and failure is observable/non-fatal.
- One transient observed: `ntpd: reply from … delay 0.079829 is too high, ignoring` on the first `pool.ntp.org` attempt (busybox has a strict max-delay filter; container networking adds latency). It resolved on retry. → mitigation: try a second peer (§4).

## 2. RTC evidence (kernel config + real boot dmesg)

Source tree: `r1metal-rabbit-r1-source/kernel/config` (this is the config of the boot kernel 4.19.191-r1metal):

- `CONFIG_RTC_DRV_MT6397=y` (line 3958) — the **MT6397 PMIC RTC driver is built in**. This is the R1's RTC.
- `CONFIG_RTC_CLASS=y`, `CONFIG_RTC_LIB=y` (3858–3859), `CONFIG_RTC_INTF_SYSFS/PROC/DEV=y` (3869–3871) → `/sys/class/rtc/rtc0` and a char device (major 10, minor 135 — see alias in `r1-419/initramfs/root/etc/modprobe.d/i386.conf`).
- `CONFIG_RTC_HCTOSYS=y`, `CONFIG_RTC_HCTOSYS_DEVICE="rtc0"` (3860–3861) → **the kernel already sets the system clock from `rtc0` during boot, before init runs.**
- `# CONFIG_RTC_SYSTOHC is not set` (3862) → the kernel will **not** write system time back to the RTC automatically; a userspace `hwclock -w` is required to keep the RTC current across power cycles.
- `# CONFIG_MTK_RTC is not set` (line 1884) — the older/alternative MTK RTC path is disabled; MT6397 is the one.

Confirmed on real hardware by the captured boot log `r1-419/dmesg-20261211-210621.txt`:

```
L1649: mt6397-rtc mt6397-rtc: mtk_rtc_probe, bootmode:0
L1655: mt6397-rtc mt6397-rtc: registered as rtc0
L1658: mt6397-rtc mt6397-rtc: setting system clock to 2026-12-11 18:42:21 UTC (1797014541)
```

So on that boot the RTC held a plausible date and HCTOSYS seeded the clock **before userspace started**. (L1652 shows an alarm time read, unrelated to wall-clock sync.)

**Inference (cannot be fully verified locally):** whether `/dev/rtc0` gets created by mdev before init.sh's networking stage. `CONFIG_RTC_INTF_DEV=y` + busybox mdev normally creates it from the sysfs uevent/scan, but it is not proven here. The draft patch therefore includes a guarded `mknod` fallback from `/sys/class/rtc/rtc0/dev`. A read-only on-device probe (`ls -l /dev/rtc0; cat /sys/class/rtc/rtc0/name; hwclock -f /dev/rtc0`) is deferred to the parent agent.

## 3. Existing time handling in r1-419/ (grep results)

**None in userspace.** Grep for `date -s|hwclock|ntpd|adjtimex` across `init.sh`, `work/*.c` (`udhcpc_helper.c`, `wifi_power.c`), and all initramfs scripts found only:

- `init.sh`: no clock-setting code at all (matches the task premise; step 6g tailscaled autostart at lines 202–209 currently runs on whatever clock HCTOSYS left).
- `work/udhcpc_helper.c` and `etc/udhcpc/default.script`: no time handling; the script only manages IP/route/resolv.conf (`r1-419/initramfs/root/etc/udhcpc/default.script` writes `/etc/resolv.conf` from DHCP `dns` — relevant for NTP DNS resolution, §5).
- Only incidental hits: `etc/busybox-paths.d/busybox` (applet symlink list) and the kernel-side `rtc_pm_event` kmsg lines in the dmesg capture (lines 4347, 4484 — kernel driver output, not init script).

## 4. NTP strategy recommendation

Environment: home WiFi behind gateway `192.168.1.1`; Tailscale tailnet (tailscaled starts at 6g and needs a sane clock for WireGuard/TLS).

Recommended design (all steps non-fatal, bounded):

1. **When:** after step 6f (WiFi auto-connect + udhcpc → `WIP` known, `/etc/resolv.conf` written), immediately **before** step 6g tailscaled. Also add a cheap RTC-state log right after the `/data` mount (6a) so clock skew is visible in kmsg even if NTP never runs.
2. **Source:** do **not** rely on the gateway — consumer routers often don't serve NTP (unverified for this box; an IP peer that doesn't answer just burns the timeout). Use public anycast NTP: primary `time.cloudflare.com` (low latency, verified rc=0), fallback `pool.ntp.org`. Both are DNS names — fine because udhcpc_helper writes resolv.conf at bind; the IP-fallback caveat is in §5.
3. **Mode:** one-shot step, not a daemon: `timeout 6 ntpd -nq -p <peer>`. `-q` exits after setting (no lingering daemon, no port-123 listener), `timeout` bounds the worst case. Verified: rc=0 on success, rc=143 when killed offline. Loop over peers, `break` on first success → typical cost <1 s, worst case 2×6 s = 12 s (reduce to a single peer if the 10 s budget is strict).
4. **Write-back:** after a successful step, `hwclock -w -f /dev/rtc0` so the next boot's HCTOSYS seeds a good clock (needed because `CONFIG_RTC_SYSTOHC` is off). Non-fatal if it fails.
5. **No daemon / no periodic resync in v4.4.** A continuous `ntpd -n` would be nicer long-term but conflicts with the "boot never blocks" and minimal-initramfs goals; can be revisited post-boot (e.g. via crond) in a later version.

**Applet limitations & workarounds (§1 findings):**
- busybox `ntpd` ignores replies with excessive delay (seen once on `pool.ntp.org`) → two-peer retry loop.
- busybox `ntpd -q` alone (without `-n`) daemonizes; always pass `-nq`.
- No built-in timeout in ntpd → wrap with the `timeout` applet (present in staged busybox).
- If DNS is unavailable (static IP config, DHCP without DNS), DNS peers fail; optionally append gateway `192.168.1.1` as a last-resort IP peer **only if** the parent agent confirms the router answers UDP/123 (read-only probe candidate).

## 5. Draft notes / open items for the parent agent

- Read-only on-device probe recommended before flashing v4.4: `ls -l /dev/rtc0`, `cat /sys/class/rtc/rtc0/{name,dev,date}`, `hwclock -f /dev/rtc0`, and `ntpd -nq -p time.cloudflare.com; echo $?` from a console shell.
- Sanity threshold in the patch below uses year ≥ 2024 to flag an unset RTC (epoch-1970 or stale). Adjust if desired.
- `WIP` is only set inside the `wifi.conf` branch of 6f; the patch guards with `[ -n "$WIP" ]` and skips NTP gracefully when offline (boot never blocks in that case).

---

## Proposed patch (NOT applied)

Two insertions into `r1-419/initramfs/root/init.sh`. Do not edit yet — this is draft text only.

### Insertion A — after the `/data` mount block (currently after line 136, i.e. between the `fi` of 6a and the `# 6a2. mark this boot's slot…` comment at line 138). Purpose: log clock state early; make `/dev/rtc0` robustly available.

```sh
# 6a3. Time state (v4.4): kernel already seeded the clock from rtc0 (CONFIG_RTC_HCTOSYS,
# MT6397 PMIC RTC). Log what we got so boot skew is visible; NTP step follows in 6f2.
RTCD=$(cat /sys/class/rtc/rtc0/dev 2>/dev/null)
if [ ! -e /dev/rtc0 ] && [ -n "$RTCD" ]; then
    # mdev normally creates this (char 10:135); fall back to manual mknod
    mknod -m 660 /dev/rtc0 c ${RTCD%% *} ${RTCD##* } 2>/dev/null
fi
klog "time: sysdate=$(date -u '+%Y-%m-%d %H:%M:%S' 2>/dev/null || echo unknown) rtc=$( [ -e /dev/rtc0 ] && /sbin/hwclock -f /dev/rtc0 2>/dev/null || echo 'no rtc0' )"
YEAR=$(date +%Y 2>/dev/null)
if [ -z "$YEAR" ] || [ "$YEAR" -lt 2024 ]; then
    klog "WARNING: clock looks unset or stale (year ${YEAR:-?}) — 6f2 will try NTP once online"
fi
```

### Insertion B — after the 6f WiFi block (currently after line 200's `fi`, i.e. immediately BEFORE the `# 6g. tailscaled autostart` comment at line 202). Purpose: one-shot NTP step so tailscaled/WireGuard/TLS see a sane clock. Every line non-fatal.

```sh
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
```

**Notes on the draft:**
- Version marker at line 23 (`echo "v4.3" > /etc/r1distro-version`) should become `v4.4` when this lands.
- `ntpd -nq` verified in linux/arm64 docker: rc=0 and clock stepped on success; `timeout` yields rc=143 offline (no hang).
- Insertion A depends on nothing networked; Insertion B reuses `$WIP` from 6f (line 196) — keep the two blocks in their stated order.
- Optional later: append `192.168.1.1` as third peer only after confirming the gateway serves NTP (do not add blind — it would burn a full timeout per boot if not).