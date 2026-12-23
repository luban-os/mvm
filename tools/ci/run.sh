#!/usr/bin/env bash
# Runs every test image of a directory with okrun: tools/ci/run.sh <directory>. One that fails does not keep
# the others from running.
set -uo pipefail
status=0; ran=0
for image in "${1:?usage: run.sh <directory>}"/*.oke; do
  [ -f "$image" ] || continue
  echo "== $(basename "$image")"; ran=$((ran + 1))
  okrun "$image" || { echo "::error::$(basename "$image") failed on $(uname -sm)"; status=1; }
done
[ "$ran" -gt 0 ] || { echo "::error::no image in $1"; exit 1; }
exit $status
