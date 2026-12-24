#!/usr/bin/env bash
# A Linux for arm64, started by mvm with KVM. No hosted arm64 runner has KVM: an emulated arm64 machine (QEMU,
# with EL2 and a GICv3) runs a Linux that has it, in it mvm's arm64 image under okrun, with ohal's provider, and
# in mvm a second Linux. That one says how many processors it has and the date, reads the random source, reads
# and writes the shared directory and powers its machine off. Then the program's cases with a Linux of ours run
# there, those that need no program of x86_64 and move little, for emulation within emulation is slow: a
# screen, keys, a pointer and sound, disks, and the network by hand. Needs mcpp, qemu-system-aarch64, cpio,
# curl, unzip and python3. What is downloaded is kept in $MVM_ARM64_DOWNLOADS where that is set, and checked
# each time; $MVM_OHAL is a tree of ohal to take the provider from, instead of the commit apps/mvm/mcpp.toml
# names.
set -euo pipefail
cd "$(dirname "$0")/../.."
alpine=https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64
okrun=$(sed -n 's/^ *"okrun": *"\([^"]*\)".*/\1/p' .xlings.json)

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
downloads=${MVM_ARM64_DOWNLOADS:-$work/downloads}
mkdir -p "$downloads" "$work"/{modules,outer/mvm}

# The file $1 of the downloads, from the address $2, with the digest $3.
fetch() {
  [ -f "$downloads/$1" ] || curl -fsSL --retry 5 -o "$downloads/$1" "$2"
  bash tools/ci/checked.sh "$downloads/$1" "$3" || { rm -f "$downloads/$1"; echo "arm64: $2 is not the file expected" >&2; exit 1; }
}
fetch vmlinuz-virt "$alpine/netboot-3.22.8/vmlinuz-virt" ebf299aa6829b15166008db24b076ac0a8b3e778c72ed66be488742aaf05d741
fetch initramfs-virt "$alpine/netboot-3.22.8/initramfs-virt" 0f7da92ca19e6b87b8f0a250e3ce84cc8335c16b2369b18d96f68cc486d638b8
fetch rootfs.tar.gz "$alpine/alpine-minirootfs-3.22.8-aarch64.tar.gz" 36091efacd083c1cf5a8c837272530bff4fc72db1fbfdef559f52de0d890bca4
fetch "okrun-$okrun.zip" "https://github.com/openkal-org/openkal-image/releases/download/$okrun/okrun-$okrun-linux-aarch64.zip" \
  f6835d5ee138661a0938dcd80c052a16920a47a879e39f7776d8de6b680e295f

# The newest file called $2 beneath $1's programs.
built() {
  local found
  found=$(find "$1" -type f -name "$2" -path '*/bin/*' -printf '%T@ %p\n' | sort -nr | head -n 1 | cut -d' ' -f2-)
  [ -n "$found" ] || { echo "arm64: $2 was not built" >&2; exit 1; }
  echo "$found"
}
if [ -z "${MVM_OHAL:-}" ]; then
  MVM_OHAL="$work/ohal"
  bash tools/ci/ohal.sh "$MVM_OHAL"
fi
(cd "$MVM_OHAL" && mcpp build -p cpu-kvm --target aarch64-linux-musl)
mcpp build -p apps/mvm --target aarch64-openkal
mcpp test --no-run -p apps/mvm --target aarch64-openkal
cp "$(built "$MVM_OHAL/target/aarch64-linux-musl" openhal-cpu-kvm)" "$(built target/aarch64-openkal mvm.oke)" \
  "$(built target/aarch64-openkal e2e.oke)" "$work/outer/mvm/"
cp "$(bash tools/ci/linux.sh "$work/virt" aarch64)" "$work/outer/mvm/virt"
unzip -qjo "$downloads/okrun-$okrun.zip" '*/bin/okrun' -d "$work/outer/mvm"

# The kernel in the file for a firmware, as an arm64 kernel is started: a header names where its gzip lies.
python3 -I - "$downloads/vmlinuz-virt" "$work/outer/mvm/Image" <<'PY'
import struct, sys, zlib
packed = open(sys.argv[1], 'rb').read()
at, size = struct.unpack('<II', packed[8:16])
open(sys.argv[2], 'wb').write(zlib.decompress(packed[at:at + size], 31))
PY

# The second Linux: a shell, and the drivers its kernel has as modules.
tar -xzf "$downloads/rootfs.tar.gz" -C "$work/outer"
(cd "$work/modules" && zcat "$downloads/initramfs-virt" | cpio -idm --quiet)
bash tools/ci/guest.sh "$downloads/rootfs.tar.gz" "$work/outer/mvm/inner.cpio" "$work/modules"
cat > "$work/outer/init" <<'INIT'
#!/bin/sh
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null; mount -t tmpfs tmp /tmp
mkdir /tmp/work; echo "said outside" > /tmp/work/said
cd /tmp
HOME=/tmp /mvm/okrun /mvm/mvm.oke run --kernel /mvm/Image --initrd /mvm/inner.cpio --provider /mvm/openhal-cpu-kvm \
  --processors 2 --share work=/tmp/work --append "console=hvc0 quiet panic=-1"
echo "MVM-ARM64-STATUS $?"
away=$(($(date +%s) - $(cat /tmp/work/date)))
[ "$away" -ge 0 ] && [ "$away" -le 120 ] && echo "MVM-ARM64-DATE right"
ifconfig lo up
grep -q localhost /etc/hosts 2> /dev/null || echo "127.0.0.1 localhost" >> /etc/hosts
HOME=/tmp MCPP_BIN_MVM=/mvm/mvm.oke MVM_E2E_PROVIDER=/mvm/openhal-cpu-kvm MVM_E2E_KERNEL=/mvm/virt MVM_E2E_OKRUN=/mvm/okrun \
  MVM_E2E_IMAGE=/mvm/e2e.oke /mvm/okrun /mvm/e2e.oke Program.ALinuxFindsAScreenKeysAPointerAndSound \
  Program.ALinuxsDisksAreFilesHere Program.ALinuxByHandReachesWhatWasSaid
echo "MVM-ARM64-CASES $?"
poweroff -f
INIT
chmod +x "$work/outer/init"
(cd "$work/outer" && find . | cpio -o -H newc --quiet | gzip -1) > "$work/outer.gz"

timeout 900 "${QEMU:-qemu-system-aarch64}" -M virt,virtualization=on,gic-version=3 -cpu max,pauth-impdef=on -smp 2 -m 4G \
  -nographic -no-reboot -kernel "$downloads/vmlinuz-virt" -initrd "$work/outer.gz" \
  -append "console=ttyAMA0 rdinit=/init panic=-1 quiet" < /dev/null | tr -d '\r' | tee "$work/console"

for line in '^inner: aarch64, 2 processors, random [0-9a-f ]*$' '^said outside$' '^MVM-ARM64-STATUS 0$' '^MVM-ARM64-DATE right$' '^3 passed, 0 failed, 0 skipped$' '^MVM-ARM64-CASES 0$'; do
  grep -q "$line" "$work/console" || { echo "arm64: nothing said \`$line\`" >&2; exit 1; }
done
echo "arm64: PASS"
