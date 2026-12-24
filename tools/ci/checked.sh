#!/usr/bin/env bash
# Fails unless the file is the one expected: tools/ci/checked.sh <file> <sha256>.
set -euo pipefail
file="${1:?usage: checked.sh <file> <sha256>}"
if command -v sha256sum > /dev/null; then said=$(sha256sum "$file"); else said=$(shasum -a 256 "$file"); fi
[ "${said%% *}" = "${2:?usage: checked.sh <file> <sha256>}" ] || { echo "$file is not the file expected" >&2; exit 1; }
