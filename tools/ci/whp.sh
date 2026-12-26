#!/usr/bin/env bash
# The cases of processors on Windows, with the Windows Hypervisor Platform: tools/ci/whp.sh <images>. The
# images are the ones built once on Linux, the sample kernel among them; the provider is built here from
# ohal at the commit the program's manifest names; the Linux, and the loader that is the first program of
# one, are fetched and checked. A case may be skipped only where it is named below.
set -euo pipefail
cd "$(dirname "$0")/../.."
images=$(cd "${1:?usage: whp.sh <images>}" && pwd)
work=$(mktemp -d)
okrun=$(sed -n 's/^ *"okrun": *"\([^"]*\)".*/\1/p' .xlings.json)

bash tools/ci/ohal.sh "$work/ohal"
(cd "$work/ohal" && mcpp build -p cpu)
provider=$(find "$work/ohal/target" -type f -name openhal-cpu.exe -path '*/bin/*' | head -n 1)
[ -n "$provider" ] || { echo "::error::openhal-cpu was not built"; exit 1; }
kernel=$(bash tools/ci/linux.sh "$work/linux")
curl -fsSL --retry 5 --retry-all-errors -o "$work/okrun.zip" \
  "https://github.com/openkal-org/openkal-image/releases/download/$okrun/okrun-$okrun-linux-x86_64.zip"
bash tools/ci/checked.sh "$work/okrun.zip" 573c29b0214b4d120932d0f381612e2c9f72e2dc8805769044a2d8e16429568d
# Windows' own tar reads a zip; Git Bash, where this runs, has no unzip.
mkdir "$work/loader"
"$(cygpath -u "$SYSTEMROOT")/System32/tar.exe" -xf "$(cygpath -w "$work/okrun.zip")" -C "$(cygpath -w "$work/loader")" \
  --strip-components=2 '*/bin/okrun'

export MVM_E2E_PROVIDER=$(cygpath -w "$provider")
export MVM_E2E_KERNEL=$(cygpath -w "$kernel")
export MVM_E2E_OKRUN=$(cygpath -w "$work/loader/okrun")
export MVM_E2E_IMAGE=$(cygpath -w "$images/mvm-program-e2e.oke")
export MVM_E2E_GUEST=$(cygpath -w "$images/programs/guest")
if grep -q '^CONFIG_SND_VIRTIO=y' "$(dirname "$kernel")/config"; then export MVM_E2E_SOUND=1; fi
export MVM_E2E_OPENARCH=$(cygpath -w "$images/programs/openarch-switch")

status=0
export RUN_LIMIT=600    # a machine that hangs is told apart from one that is slow
bash tools/ci/run.sh "$images" 2>&1 | tee "$work/run.txt" || status=1
# They give the machine this system's `/` as its root and run its shell, its compiler and its driver of a card inside.
expected=' Share.ACompilerOfThisSystemCompilesInIt Share.AReadOnlyShareRefusesWrites Card.ALinuxsProgramsHaveOne '
expected+='Share.ATreeIsFoundIdenticalAndChangesReachIt Share.ManyFilesAreOpenedOneAfterAnother '
# It counts the ended programs nobody waited for, which this system does not keep.
expected+='Program.ARefusedStartLeavesNoProvider '
for skipped in $(sed -n 's/^ *skip \([^ ]*\) .*/\1/p' "$work/run.txt" | sort -u); do
  case "$expected" in
    *" $skipped "*) ;;
    *) echo "::error::$skipped was skipped with the Windows Hypervisor Platform here"; status=1 ;;
  esac
done
exit $status
