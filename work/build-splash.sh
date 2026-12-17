#!/bin/sh
# build-splash.sh — build the screen helpers (static aarch64) and stage them
# + the Spleen font into the initramfs: splash (screen) and mon (mic/buttons). Ephemeral toolchain only (the
# project rule): nothing is installed system-wide.
#
# Output:  ../initramfs/root/sbin/splash          (mode 755)
#          ../initramfs/root/etc/spleen-12x24.psfu
set -e
cd "$(dirname "$0")"

docker run --rm --platform linux/arm64 -v "$PWD":/work -w /work alpine:latest \
    sh -c 'apk add --no-cache gcc musl-dev linux-headers >/dev/null && \
           gcc -static -no-pie -Os -Wall -s -o splash splash.c && \
           gcc -static -no-pie -Os -Wall -s -o mon mon.c'

cp -f splash ../initramfs/root/sbin/splash
cp -f mon ../initramfs/root/sbin/mon
chmod 755 ../initramfs/root/sbin/splash ../initramfs/root/sbin/mon
cp -f spleen/spleen-12x24.psfu ../initramfs/root/etc/spleen-12x24.psfu

ls -l ../initramfs/root/sbin/splash ../initramfs/root/sbin/mon ../initramfs/root/etc/spleen-12x24.psfu
echo "splash + mon staged — rebuild the image (work/pack_r1distro.py) to ship it"