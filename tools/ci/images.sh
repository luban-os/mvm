#!/usr/bin/env bash
# Builds the test programs as ok images for both processors: tools/ci/images.sh <out>
# gives <out>/<processor>/<program>.oke.
set -euo pipefail
out="${1:?usage: images.sh <out>}"
for arch in x86_64 aarch64; do
  mcpp test --no-run --target "$arch-openkal"
  mkdir -p "$out/$arch"
  find "target/$arch-openkal" -path '*/bin/*.oke' -exec cp {} "$out/$arch/" \;
  ls -l "$out/$arch"
done
