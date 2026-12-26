#!/usr/bin/env bash
# Builds every package's programs and test programs as ok images for both processors:
# tools/ci/images.sh <out> gives <out>/<processor>/<test>.oke and <out>/<processor>/programs/<program>.oke.
# A test of the package in a directory of bin/ is named <package>-<test>.
set -euo pipefail
out="${1:?usage: images.sh <out>}"
for arch in x86_64 aarch64; do
  mcpp test --no-run --workspace --target "$arch-openkal"
  mkdir -p "$out/$arch/programs"
  while IFS= read -r image; do
    within="${image##*/bin/}"
    case "${within##*/}" in
      unit.oke | e2e.oke) cp "$image" "$out/$arch/${within//\//-}" ;;
      *) cp "$image" "$out/$arch/programs/" ;;
    esac
  done < <(find "target/$arch-openkal" -path '*/bin/*.oke')
  ls -l "$out/$arch" "$out/$arch/programs"
done
# What drives a machine's monitors and sound in the tests: programs of Linux for x86_64, which a machine of any system runs. Beside
# them a program with windows, and what shows them there.
(cd tests/guest && mcpp build --target x86_64-linux-musl --static)
mkdir -p "$out/x86_64/programs/guest"
for one in openhal-display openhal-audio; do cp "$(find tests/guest/target -type f -name "$one" -path '*/bin/*' | head -n 1)" "$out/x86_64/programs/guest/"; done
bash tools/ci/osal.sh "$out/x86_64/programs/guest"
