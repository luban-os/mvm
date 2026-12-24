#!/usr/bin/env bash
# The initial files of a small arm64 Linux that says what it was given: tools/ci/guest.sh <rootfs> <out>, from
# Alpine's minirootfs for aarch64. It loads the drivers its kernel has as modules where <modules> (a third
# argument) holds them, says its processors and reads the random source, reads `said` of the directory shared as
# `work` and writes its date there, and powers the machine off.
set -euo pipefail
rootfs="${1:?usage: guest.sh <rootfs.tar.gz> <out.cpio> [<modules>]}" out="${2:?usage: guest.sh <rootfs.tar.gz> <out.cpio> [<modules>]}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work"/{all,guest/{bin,lib,dev,proc,sys,mnt}}
tar -xzf "$rootfs" -C "$work/all"
cp "$work/all/bin/busybox" "$work/guest/bin/"
cp "$work/all/lib/ld-musl-aarch64.so.1" "$work/guest/lib/"
modules="virtio_mmio rng-core virtio-rng fuse virtiofs"
if [ -n "${3:-}" ]; then
  for module in $modules; do find "$3" -name "$module.ko" -exec cp {} "$work/guest/lib/" \; ; done
fi
cat > "$work/guest/init" <<INIT
#!/bin/busybox sh
b=/bin/busybox
\$b mount -t devtmpfs dev /dev; \$b mount -t proc proc /proc; \$b mount -t sysfs sys /sys
exec > /dev/kmsg 2>&1
for module in $modules; do [ ! -f /lib/\$module.ko ] || \$b insmod /lib/\$module.ko; done
exec > /dev/hvc0 2>&1
echo "inner: \$(\$b uname -m), \$(\$b nproc) processors, random \$(\$b head -c 4 /dev/hwrng | \$b od -An -tx1)"
\$b mount -t virtiofs work /mnt && \$b cat /mnt/said && \$b date +%s > /mnt/date
\$b umount /mnt
\$b poweroff -f
INIT
chmod +x "$work/guest/init"
(cd "$work/guest" && find . | cpio -o -H newc) > "$out" 2> "$work/cpio.said" || { cat "$work/cpio.said" >&2; exit 1; }
