// reboot_bootloader.c — software-reboot the Rabbit R1 into LK fastboot.
//
// Mirrors r1metal's Power::Bootloader (crates/impshell/src/sys/mod.rs):
//   syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
//           LINUX_REBOOT_CMD_RESTART2, "bootloader")
// On the R1's 4.19 kernel this hands the "bootloader" mode to LK, which enters
// fastboot (USB 0e8d:201c) instead of booting a slot. If the running kernel
// ignores the mode, the device simply warm-reboots — harmless.
//
// Build (aarch64 static, matches the distro rootfs ABI):
//   docker run --rm --platform linux/arm64 -v "$PWD":/work -w /work alpine:latest \
//     sh -c 'apk add --no-cache gcc musl-dev linux-headers && \
//            gcc -static -no-pie -Os -s -o reboot_bootloader reboot_bootloader.c'
#include <sys/syscall.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <linux/reboot.h>

int main(void) {
    long r = syscall(SYS_reboot,
                     LINUX_REBOOT_MAGIC1,
                     LINUX_REBOOT_MAGIC2,
                     LINUX_REBOOT_CMD_RESTART2,
                     (void *)"bootloader");
    /* only reached if the kernel refused the command */
    fprintf(stderr, "reboot(RESTART2, \"bootloader\") was refused: %s (ret=%ld)\n",
            strerror(errno), r);
    return 1;
}