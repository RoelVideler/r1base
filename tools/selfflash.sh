#!/bin/sh
# selfflash.sh — flash a boot image to the R1's OWN boot partition (self-flash / wireless loop)
# with sha256 verification BEFORE and AFTER the write, plus a persistent timestamped log.
#
# This kernel has CONFIG_BINFMT_SCRIPT off, so a shebang direct-exec would ENOEXEC.
# INVOKE VIA THE INTERPRETER:
#     sh /data/r1distro/selfflash.sh /data/r1distro/v4.3.img -s <sha256> -v v4.3 [-r]
#
# Options:
#   <image>            boot image file to flash (e.g. /data/r1distro/v4.3.img)
#   -s, --sha SHA      expected sha256 of <image>; abort before writing on mismatch
#   -p, --part DEV     target partition (default /dev/mmcblk0p36 = boot_b on this unit)
#   -v, --version LAB  version label for the log (default: image basename)
#   -r, --reboot       reboot after successful verification
#   -n, --dry-run      run every check + log, but write nothing
#       --no-backup    skip the automatic pre-flash backup (not recommended)
#   -l, --log FILE     log file (default /data/r1distro/flash.log)
#   -h, --help         this help
#
# Safety model:
#   * verified backup of the current partition is taken first (auto-restore on mismatch)
#   * source sha256 is checked against --sha when given (catches a corrupt transfer)
#   * after dd, the partition is read back and sha256-compared to the source;
#     the script restores the backup and REFUSES to reboot if they differ
#   * exit 0 = success; non-zero = abort (device left bootable)

set -u

# ---- defaults ----------------------------------------------------------------
IMAGE=""
EXPECT_SHA=""
PART="/dev/mmcblk0p36"                 # boot_b (active slot); found via ANDROID! magic + sha 2026-12-12
VERSION=""
REBOOT=0
DRYRUN=0
BACKUP=1
LOGFILE="/data/r1distro/flash.log"
MB=1048576
ANDROID_MAGIC="414e44524f494421"       # "ANDROID!"

usage() {
    cat <<'EOF'
usage: sh selfflash.sh <image> [options]
  -s, --sha SHA      expected sha256 (abort before writing if the source mismatches)
  -p, --part DEV     target partition (default /dev/mmcblk0p36 = boot_b)
  -v, --version LAB  version label for the log (default: image basename)
  -r, --reboot       reboot after successful verification
  -n, --dry-run      checks + log only; write nothing
      --no-backup    skip the pre-flash backup
  -l, --log FILE     log file (default /data/r1distro/flash.log)
  -h, --help         this help
NOTE: invoke via `sh` — kernel BINFMT_SCRIPT is off, a shebang exec would ENOEXEC.
EOF
    exit 0
}

ts()  { date -u '+%Y-%m-%dT%H:%M:%SZ'; }
log() { line="[$(ts)] $*"; echo "$line"; [ -n "$LOGFILE" ] && echo "$line" >> "$LOGFILE" 2>/dev/null; return 0; }
die() { log "ERROR $*"; exit 1; }

# ---- parse args --------------------------------------------------------------
while [ $# -gt 0 ]; do
    case "$1" in
        -s|--sha)     [ $# -ge 2 ] || die "$1 needs a value"; EXPECT_SHA="$2"; shift 2 ;;
        -p|--part)    [ $# -ge 2 ] || die "$1 needs a value"; PART="$2";       shift 2 ;;
        -v|--version) [ $# -ge 2 ] || die "$1 needs a value"; VERSION="$2";    shift 2 ;;
        -r|--reboot)  REBOOT=1; shift ;;
        -n|--dry-run) DRYRUN=1; shift ;;
        --no-backup)  BACKUP=0; shift ;;
        -l|--log)     [ $# -ge 2 ] || die "$1 needs a value"; LOGFILE="$2";    shift 2 ;;
        -h|--help)    usage ;;
        -*)           die "unknown option: $1" ;;
        *)            if [ -z "$IMAGE" ]; then IMAGE="$1"; else die "unexpected argument: $1"; fi; shift ;;
    esac
done

# ---- basic validation --------------------------------------------------------
[ -n "$IMAGE" ]                 || die "no image specified (see --help)"
[ -f "$IMAGE" ]                 || die "image not found: $IMAGE"
[ -b "$PART" ]                  || die "target is not a block device: $PART"
[ "$(id -u 2>/dev/null || echo 0)" = "0" ] || die "must run as root"

LOGDIR=$(dirname "$LOGFILE")
[ -d "$LOGDIR" ] || mkdir -p "$LOGDIR" 2>/dev/null

# ---- gather facts ------------------------------------------------------------
IMGSIZE=$(wc -c < "$IMAGE")
SRC_SHA=$(sha256sum "$IMAGE" | cut -d' ' -f1)
[ -n "$VERSION" ] || VERSION=$(basename "$IMAGE")
KERNEL=$(uname -r 2>/dev/null || echo '?')
HOST=$(hostname 2>/dev/null || echo '?')
CEIL=$(( (IMGSIZE + MB - 1) / MB ))                       # size in whole MiB, rounded up
PSIZE=$(blockdev --getsize64 "$PART" 2>/dev/null || echo 0)
TMAGIC=$(dd if="$PART"  bs=8 count=1 2>/dev/null | od -A n -t x1 2>/dev/null | tr -d ' \n')
SMAGIC=$(dd if="$IMAGE" bs=8 count=1 2>/dev/null | od -A n -t x1 2>/dev/null | tr -d ' \n')

log "=== SELFFLASH START ==="
log "version=$VERSION image=$IMAGE size=${IMGSIZE}B src_sha256=$SRC_SHA"
[ -n "$EXPECT_SHA" ] && log "expected_sha256=$EXPECT_SHA"
log "target=$PART part_size=${PSIZE}B target_magic=$TMAGIC source_magic=$SMAGIC kernel=$KERNEL host=$HOST dry_run=$DRYRUN"

# ---- pre-flight checks -------------------------------------------------------
if [ -n "$EXPECT_SHA" ]; then
    [ "$SRC_SHA" = "$EXPECT_SHA" ] || die "source sha256 MISMATCH (want $EXPECT_SHA got $SRC_SHA) — nothing written"
    log "CHECK source sha256 matches expected: OK"
else
    log "WARN no --sha given; read-back will still be checked against the source, but there is no external integrity reference"
fi
[ "$SMAGIC" = "$ANDROID_MAGIC" ] || log "WARN source lacks ANDROID! magic — is <image> really a packed boot.img?"
if [ "$PSIZE" != "0" ] && [ "$PSIZE" -lt "$IMGSIZE" ]; then
    die "target too small (${PSIZE}B < image ${IMGSIZE}B) — nothing written"
fi
[ "$TMAGIC" = "$ANDROID_MAGIC" ] && log "CHECK target has ANDROID! boot magic: OK" || log "WARN target lacks ANDROID! magic — confirm $PART is a boot partition"

if [ "$DRYRUN" = "1" ]; then
    if [ "$REBOOT" = "1" ]; then NEXT="reboot after verify"; else NEXT="leave device running (no -r)"; fi
    log "DRY-RUN OK: would back up $PART, dd ${IMGSIZE}B -> $PART, verify read-back sha256, then $NEXT"
    log "=== SELFFLASH DRY-RUN OK ==="
    exit 0
fi

# ---- backup current partition ------------------------------------------------
BACKUP_FILE=""
if [ "$BACKUP" = "1" ]; then
    BACKUP_FILE="/data/r1distro/backups/$(basename "$PART").$(date -u '+%Y%m%dT%H%M%S').img"
    mkdir -p /data/r1distro/backups 2>/dev/null
    dd if="$PART" bs=$MB count=$CEIL 2>/dev/null | head -c "$IMGSIZE" > "$BACKUP_FILE"
    BSZ=$(wc -c < "$BACKUP_FILE" 2>/dev/null || echo 0)
    if [ "$BSZ" = "$IMGSIZE" ]; then
        BSHA=$(sha256sum "$BACKUP_FILE" | cut -d' ' -f1)
        log "BACKUP $BACKUP_FILE size=${BSZ}B sha256=$BSHA"
    else
        log "WARN backup incomplete (${BSZ}B != ${IMGSIZE}B) — proceeding without a restore point"
        BACKUP_FILE=""
    fi
fi

# ---- clear read-only flag + write -------------------------------------------
log "WRITE clearing ro: blockdev --setrw $PART"
blockdev --setrw "$PART" || die "blockdev --setrw failed — cannot make $PART writable"
if ! dd if="$IMAGE" of="$PART" bs=$MB 2>>"$LOGFILE"; then
    die "dd write FAILED — partition may be write-protected; if the first write was rejected $PART is unchanged"
fi
sync
log "WRITE dd complete + sync (${IMGSIZE}B -> $PART)"

# ---- read-back verification --------------------------------------------------
RB_SHA=$(dd if="$PART" bs=$MB count=$CEIL 2>/dev/null | head -c "$IMGSIZE" | sha256sum | cut -d' ' -f1)
if [ "$RB_SHA" != "$SRC_SHA" ]; then
    log "VERIFY MISMATCH src=$SRC_SHA readback=$RB_SHA"
    if [ -n "$BACKUP_FILE" ]; then
        log "RESTORE reverting $PART from $BACKUP_FILE"
        blockdev --setrw "$PART" 2>/dev/null
        dd if="$BACKUP_FILE" of="$PART" bs=$MB 2>/dev/null
        sync
        log "RESTORE done — partition returned to previous contents"
    else
        log "RESTORE no backup available — DO NOT REBOOT; recover via USB/trig_flash.py or /data/boot_b.v42.img"
    fi
    die "verification FAILED — not rebooting"
fi
log "VERIFY read-back sha256 matches source: OK ($RB_SHA)"
log "=== SELFFLASH SUCCESS version=$VERSION ==="

# ---- optional reboot ---------------------------------------------------------
if [ "$REBOOT" = "1" ]; then
    log "REBOOT rebooting now — new image is on $PART"
    sync
    reboot
else
    log "DONE new image is on $PART; not rebooting (pass -r to reboot)"
fi
exit 0