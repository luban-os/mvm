#!/usr/bin/env bash
# What the cases with KVM need, on a Linux runner: the processors' provider, built from ohal at the commit
# the program's manifest names; a Linux (linux.sh); openarch's sample kernel; a static okrun (the one
# tools.sh installed) and this program's test image, for the Linux whose first program is the loader; and for
# a machine's graphics card ohal's provider of them, Mesa's driver that needs no card, and its driver for a
# machine's, in the system the machine has as its root. Says where each is in GITHUB_ENV.
set -euo pipefail
work="$(mktemp -d)"

bash tools/ci/ohal.sh "$work/ohal"
(cd "$work/ohal" && mcpp build -p cpu && mcpp build -p gpu)
# The machine's own root has Mesa's driver for a machine's card; the driver out here is one the provider can load, xlings'.
sudo apt-get update -q && sudo apt-get install -q -y mesa-vulkan-drivers vulkan-tools
xlings install -y mesa-lavapipe
software=$(find "$HOME/.xlings/data/xpkgs/xim-x-mesa-lavapipe" -name 'lvp_icd*.json' | head -n 1)

kernel=$(bash tools/ci/linux.sh "$work/linux")
bash tools/ci/openarch.sh "$work/switch"

# The program itself, not the entry on PATH that starts it: it is the whole of a machine's initial files.
okrun="$HOME/.xlings/data/xpkgs/xim-x-okrun/$(sed -n 's/^ *"okrun": *"\([^"]*\)".*/\1/p' .xlings.json)"

mcpp test --no-run -p apps/mvm --target x86_64-openkal
(cd tests/guest && mcpp build --target x86_64-linux-musl --static)
mkdir -p "$work/guest"

found() {   # what, directory, find's expression
  local file
  file=$(find "$2" "${@:3}" | head -n 1)
  [ -n "$file" ] || { echo "::error::no $1 beneath $2"; exit 1; }
  echo "$file"
}
for one in openhal-display openhal-audio; do cp "$(found "$one of a machine" "$PWD/tests/guest/target" -type f -name "$one" -path '*/bin/*')" "$work/guest/"; done
bash tools/ci/osal.sh "$work/guest"
{
  echo "MVM_E2E_GUEST=$work/guest"
  if grep -q '^CONFIG_SND_VIRTIO=y' "$(dirname "$kernel")/config"; then echo "MVM_E2E_SOUND=1"; fi
  echo "MVM_E2E_PROVIDER=$(found provider "$work/ohal/target" -type f -name openhal-cpu -path '*/bin/*')"
  echo "MVM_E2E_CARD=$(found "provider of cards" "$work/ohal/target" -type f -name openhal-gpu -path '*/bin/*')"
  echo "VK_DRIVER_FILES=$software"
  echo "MVM_E2E_KERNEL=$kernel"
  echo "MVM_E2E_OPENARCH=$work/switch"
  echo "MVM_E2E_OKRUN=$(found okrun "$okrun" -type f -path '*/bin/okrun')"
  echo "MVM_E2E_IMAGE=$(found "test image" "$PWD/target/x86_64-openkal" -type f -path '*/bin/mvm-program/e2e.oke')"
  echo "MTEST_HOST=linux-kvm"
} >> "$GITHUB_ENV"
