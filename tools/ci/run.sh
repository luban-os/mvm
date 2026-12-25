#!/usr/bin/env bash
# Runs every test image of a directory with okrun: tools/ci/run.sh <directory>. One that fails does not keep
# the others from running. The program `mvm` beside them (programs/) is the one the program's tests start. Where
# $RUN_LIMIT is set, an image that has not ended after that many seconds is ended, and has failed.
set -uo pipefail
if [ -f "${1:-}/programs/mvm.oke" ]; then
  export MCPP_BIN_MVM="$(cd "$1" && pwd)/programs/mvm.oke"
fi
# What carried them here keeps no permissions, and a program may start an image by its name.
find "${1:?usage: run.sh <directory>}" -name '*.oke' -exec chmod +x {} +
status=0; ran=0
for image in "${1:?usage: run.sh <directory>}"/*.oke; do
  [ -f "$image" ] || continue
  echo "== $(basename "$image")"; ran=$((ran + 1))
  ${RUN_LIMIT:+timeout "$RUN_LIMIT"} okrun "$image" || { echo "::error::$(basename "$image") failed on $(uname -sm)"; status=1; }
done
[ "$ran" -gt 0 ] || { echo "::error::no image in $1"; exit 1; }
exit $status
