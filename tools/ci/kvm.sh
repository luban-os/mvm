#!/usr/bin/env bash
# What the cases with KVM need, on a Linux runner: the processors' provider, built from ohal at the commit
# the program's manifest names; a Linux, from xlings; openarch's sample kernel. Says where each is in
# GITHUB_ENV.
set -euo pipefail
work="$(mktemp -d)"
kernel=6.12.112-r3 openarch=0.9.0

rev=$(sed -n 's/^openhal\.openhal-virtio *=.*rev *= *"\([0-9a-f]*\)".*/\1/p' apps/mvm/mcpp.toml)
git clone -q https://github.com/luban-os/ohal.git "$work/ohal"
git -C "$work/ohal" checkout -q "$rev"
(cd "$work/ohal" && mcpp build -p openhal-cpu-kvm)

xlings install -y "linux-kernel-virt@$kernel"

git clone -q --depth 1 --branch "$openarch" https://github.com/openlifa/openarch.git "$work/openarch"
(cd "$work/openarch/examples/switch" && mcpp build --target x86_64-none-elf)

found() {   # what, directory, find's expression
  local file
  file=$(find "$2" "${@:3}" | head -n 1)
  [ -n "$file" ] || { echo "::error::no $1 beneath $2"; exit 1; }
  echo "$file"
}
{
  echo "MVM_E2E_PROVIDER=$(found provider "$work/ohal/target" -type f -name openhal-cpu-kvm -path '*/bin/*')"
  echo "MVM_E2E_KERNEL=$(found kernel "$HOME/.xlings/data/xpkgs/xim-x-linux-kernel-virt/$kernel" -type f -name vmlinuz)"
  echo "MVM_E2E_OPENARCH=$(found "openarch's kernel" "$work/openarch" -type f -path '*/bin/*' -name switch)"
  echo "MTEST_HOST=linux-kvm"
} >> "$GITHUB_ENV"
