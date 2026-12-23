#!/usr/bin/env bash
# What the cases with KVM need, on a Linux runner: the processors' provider, built from ohal at the commit
# the program's manifest names; a Linux, from xlings; openarch's sample kernel; a static okrun (the one
# tools.sh installed) and this program's test image, for the Linux whose first program is the loader. Says
# where each is in GITHUB_ENV.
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

# The program itself, not the entry on PATH that starts it: it is the whole of a machine's initial files.
if [ -n "${UNRELEASED:-}" ]; then
  okrun="$PWD/.cache/okrun"
else
  okrun="$HOME/.xlings/data/xpkgs/xim-x-okrun/$(sed -n 's/^ *"okrun": *"\([^"]*\)".*/\1/p' .xlings.json)"
fi

mcpp test --no-run -p apps/mvm --target x86_64-openkal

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
  echo "MVM_E2E_OKRUN=$(found okrun "$okrun" -type f -path '*/bin/okrun')"
  echo "MVM_E2E_IMAGE=$(found "test image" "$PWD/target/x86_64-openkal" -type f -path '*/bin/mvm-program/e2e.oke')"
  echo "MTEST_HOST=linux-kvm"
} >> "$GITHUB_ENV"
