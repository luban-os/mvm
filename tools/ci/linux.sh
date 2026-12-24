#!/usr/bin/env bash
# The x86_64 Linux a machine is started with in CI: the file of the package linux-kernel-virt, fetched from
# its release and checked, so that a system xlings has no such package for takes the same one.
# tools/ci/linux.sh <directory> says where the kernel is.
set -euo pipefail
into="${1:?usage: linux.sh <directory>}"
version=6.12.112-r3
digest=6d009f49f23554d61239deea0bca9389c5cb42cb8cbbc2f1171dc46e7ec1ef44
mkdir -p "$into"
curl -fsSL --retry 5 --retry-all-errors -o "$into/linux.tar.gz" \
  "https://github.com/xlings-res/linux-kernel-virt/releases/download/$version/linux-kernel-virt-$version-linux-x86_64.tar.gz"
echo "$digest  $into/linux.tar.gz" | sha256sum -c --quiet - >&2
tar -xzf "$into/linux.tar.gz" -C "$into"
echo "$into/linux-kernel-virt-$version/lib/modules/${version%-r*}-virt/vmlinuz"
