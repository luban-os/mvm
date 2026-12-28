#!/usr/bin/env bash
# A tree of ohal at the commit the program's manifest names, for the processors' provider a job builds:
# tools/ci/ohal.sh <directory>.
set -euo pipefail
into="${1:?usage: ohal.sh <directory>}"
rev=$(sed -n 's/^openhal\.virtio *=.*rev *= *"\([0-9a-f]*\)".*/\1/p' "$(dirname "$0")/../../apps/mvm/mcpp.toml")
git clone -q https://github.com/luban-os/ohal.git "$into"
git -C "$into" checkout -q "$rev"
rm -f "$into/xlings.toml"    # it names tools for those who work there, and xlings would want them installed there as well
