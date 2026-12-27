#!/usr/bin/env bash
# openarch's sample kernel `examples/switch`, a kernel that is not Linux: tools/ci/openarch.sh <file>.
set -euo pipefail
into="${1:?usage: openarch.sh <file>}"
work=$(mktemp -d)
git clone -q --depth 1 --branch 0.9.0 https://github.com/openlifa/openarch.git "$work/openarch"
rm -f "$work/openarch/xlings.toml"    # as in ohal.sh
(cd "$work/openarch/examples/switch" && mcpp build --target x86_64-none-elf)
built=$(find "$work/openarch" -type f -path '*/bin/*' -name switch | head -n 1)
[ -n "$built" ] || { echo "::error::openarch's kernel was not built"; exit 1; }
mkdir -p "$(dirname "$into")"
cp "$built" "$into"
