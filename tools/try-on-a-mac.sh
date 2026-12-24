#!/usr/bin/env bash
# What a person runs on a Mac with Apple silicon and macOS 15 or later to see mvm start a Linux with
# Hypervisor.framework: builds openhal-cpu-hvf from ohal at the commit apps/mvm/mcpp.toml names and signs it,
# builds mvm, fetches our arm64 linux-kernel-virt and a small userland, starts them and prints what held. Needs
# mcpp, git, curl and cpio.
# Status: 0 everything held; 3 this Mac gives no virtual machine (what the provider said is printed); 1 not.
set -euo pipefail
cd "$(dirname "$0")/.."
[ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] || { echo "try-on-a-mac: a Mac with Apple silicon is needed" >&2; exit 2; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work"/{bin,share,linux}

bash tools/ci/ohal.sh "$work/ohal"
(cd "$work/ohal" && mcpp build -p cpu-hvf)
mcpp build -p apps/mvm
newest() { ls -t $(find "$1" -type f -name "$2" -path '*/bin/*') | head -n 1; }
cp "$(newest target mvm)" "$work/bin/mvm"
cp "$(newest "$work/ohal/target" openhal-cpu-hvf)" "$work/bin/"    # beside mvm, where mvm finds it
bash "$work/ohal/tools/sign-macos.sh" "$work/bin/openhal-cpu-hvf"

kernel=$(bash tools/ci/linux.sh "$work/linux" aarch64)
curl -fsSL --retry 5 --retry-all-errors -o "$work/rootfs.tar.gz" \
  https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64/alpine-minirootfs-3.22.8-aarch64.tar.gz
bash tools/ci/checked.sh "$work/rootfs.tar.gz" 36091efacd083c1cf5a8c837272530bff4fc72db1fbfdef559f52de0d890bca4
bash tools/ci/guest.sh "$work/rootfs.tar.gz" "$work/guest.cpio"
echo "said outside" > "$work/share/said"

status=0
"$work/bin/mvm" run --kernel "$kernel" --initrd "$work/guest.cpio" --processors 2 --share "work=$work/share" \
  --append "console=hvc0 quiet panic=-1" < /dev/null 2>&1 | tr -d '\r' | tee "$work/console" || status=$?
if grep -q 'this Mac gives no virtual machine' "$work/console"; then
  echo "refused: $(grep -m 1 'this Mac gives no virtual machine' "$work/console")"
  exit 3
fi

failed=0
held() {   # what, and whether it did
  if "${@:2}"; then echo "held: $1"; else echo "not held: $1"; failed=1; fi
}
held "a Linux started" grep -q '^inner: aarch64' "$work/console"
held "two processors" grep -q '^inner: aarch64, 2 processors' "$work/console"
held "the random source" grep -Eq 'random +[0-9a-f]{2} ' "$work/console"
held "the shared directory, read inside" grep -q '^said outside$' "$work/console"
held "the shared directory, written inside" test -s "$work/share/date"
away=$(($(date +%s) - $(cat "$work/share/date" 2> /dev/null || echo 0)))
held "the date" test "$away" -ge 0 -a "$away" -le 120
held "power-off" test "$status" = 0
exit "$failed"
