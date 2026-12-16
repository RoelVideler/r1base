#!/bin/sh
# build-splash.sh — build the startup-screen helper (static aarch64) and stage
# it + the Spleen font into the initramfs. Ephemeral toolchain only (the
# project rule): nothing is installed system-wide.
#
# Output:  ../initramfs/root/sbin/splash          (mode 755)
#          ../initramfs/root/etc/spleen-12x24.psfu
set -e
cd "$(dirname "$0")"

docker run --rm --platform linux/arm64 -v "$PWD":/work -w /work alpine:latest \
    sh -c 'apk add --no-cache gcc musl-dev linux-headers >/dev/null && \
           gcc -static -no-pie -Os -Wall -s -o splash splash.c'

cp -f splash ../initramfs/root/sbin/splash
chmod 755 ../initramfs/root/sbin/splash
cp -f spleen/spleen-12x24.psfu ../initramfs/root/etc/spleen-12x24.psfu

ls -l ../initramfs/root/sbin/splash ../initramfs/root/etc/spleen-12x24.psfu
echo "splash staged — rebuild the image (work/pack_r1distro.py) to ship it"