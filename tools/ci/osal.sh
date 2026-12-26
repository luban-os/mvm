#!/usr/bin/env bash
# The windows of a program in the machine the tests start: osal's images at the commit below, `osal.oke` and its `letter.oke`:
# tools/ci/osal.sh <directory>.
set -euo pipefail
osal=93059e3f65c1cc74e87a9c84935a64a76dad6022
into="$(cd "${1:?usage: osal.sh <directory>}" && pwd)"
work="$(mktemp -d)"
git init -q "$work"; cd "$work"
git fetch -q --depth 1 https://github.com/luban-os/osal.git "$osal"; git checkout -q FETCH_HEAD
mcpp build -p apps/osal -p apps/letter --target x86_64-openkal --release
for one in osal letter; do cp "$(find target/x86_64-openkal -type f -name "$one.oke" -path '*/bin/*' | head -n 1)" "$into/"; done
