#!/usr/bin/env bash
# The Linux a machine is started with: the file of the package linux-kernel-virt, fetched from its release and
# checked, so that a system xlings has no such package for takes the same one.
# tools/ci/linux.sh <directory> [x86_64|aarch64] says where the kernel is: a bzImage, or an arm64 Image.
set -euo pipefail
into="${1:?usage: linux.sh <directory> [x86_64|aarch64]}"
arch="${2:-x86_64}"
version=6.12.112-r3
case "$arch" in
  x86_64)  digest=6d009f49f23554d61239deea0bca9389c5cb42cb8cbbc2f1171dc46e7ec1ef44 ;;
  aarch64) digest=7bff423eb7f1110bcb59882dd88ce08c5a55f5997938b8110db92f6232511d3f ;;
  *) echo "linux.sh: there is no Linux for $arch here" >&2; exit 2 ;;
esac
mkdir -p "$into"
curl -fsSL --retry 5 --retry-all-errors -o "$into/linux.tar.gz" \
  "https://github.com/xlings-res/linux-kernel-virt/releases/download/$version/linux-kernel-virt-$version-linux-$arch.tar.gz"
bash "$(dirname "$0")/checked.sh" "$into/linux.tar.gz" "$digest" >&2
tar -xzf "$into/linux.tar.gz" -C "$into"
echo "$into/linux-kernel-virt-$version/lib/modules/${version%-r*}-virt/vmlinuz"
