#!/usr/bin/env bash
# What the cases with KVM need, on a Linux runner: the processors' provider, built from ohal at the commit
# the program's manifest names; a Linux (linux.sh); openarch's sample kernel; a static okrun (the one
# tools.sh installed) and this program's test image, for the Linux whose first program is the loader. Says
# where each is in GITHUB_ENV.
set -euo pipefail
work="$(mktemp -d)"

bash tools/ci/ohal.sh "$work/ohal"
(cd "$work/ohal" && mcpp build -p cpu-kvm)

kernel=$(bash tools/ci/linux.sh "$work/linux")
bash tools/ci/openarch.sh "$work/switch"

# The program itself, not the entry on PATH that starts it: it is the whole of a machine's initial files.
okrun="$HOME/.xlings/data/xpkgs/xim-x-okrun/$(sed -n 's/^ *"okrun": *"\([^"]*\)".*/\1/p' .xlings.json)"

mcpp test --no-run -p apps/mvm --target x86_64-openkal

found() {   # what, directory, find's expression
  local file
  file=$(find "$2" "${@:3}" | head -n 1)
  [ -n "$file" ] || { echo "::error::no $1 beneath $2"; exit 1; }
  echo "$file"
}
{
  echo "MVM_E2E_PROVIDER=$(found provider "$work/ohal/target" -type f -name openhal-cpu-kvm -path '*/bin/*')"
  echo "MVM_E2E_KERNEL=$kernel"
  echo "MVM_E2E_OPENARCH=$work/switch"
  echo "MVM_E2E_OKRUN=$(found okrun "$okrun" -type f -path '*/bin/okrun')"
  echo "MVM_E2E_IMAGE=$(found "test image" "$PWD/target/x86_64-openkal" -type f -path '*/bin/mvm-program/e2e.oke')"
  echo "MTEST_HOST=linux-kvm"
} >> "$GITHUB_ENV"
