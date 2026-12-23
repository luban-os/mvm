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
