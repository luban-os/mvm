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

git config --global core.autocrlf false
bash tools/ci/ohal.sh "$work/ohal"
git -C "$work/ohal" apply "$PWD/tools/ci/whp-trace.patch"
(cd "$work/ohal" && mcpp build -p cpu-whp)
provider=$(find "$work/ohal/target" -type f -name openhal-cpu-whp.exe -path '*/bin/*' | head -n 1)
[ -n "$provider" ] || { echo "::error::openhal-cpu-whp was not built"; exit 1; }
kernel=$(bash tools/ci/linux.sh "$work/linux")
curl -fsSL --retry 5 --retry-all-errors -o "$work/okrun.zip" \
  "https://github.com/openkal-org/openkal-image/releases/download/$okrun/okrun-$okrun-linux-x86_64.zip"
bash tools/ci/checked.sh "$work/okrun.zip" ade50eb2c93b9924f11735e3dc9eb57f608a7049bc88656d87e616cca72f1391
# Windows' own tar reads a zip; Git Bash, where this runs, has no unzip.
mkdir "$work/loader"
"$(cygpath -u "$SYSTEMROOT")/System32/tar.exe" -xf "$(cygpath -w "$work/okrun.zip")" -C "$(cygpath -w "$work/loader")" \
  --strip-components=2 '*/bin/okrun'

export MVM_E2E_PROVIDER=$(cygpath -w "$provider")
export MVM_E2E_KERNEL=$(cygpath -w "$kernel")
export MVM_E2E_OKRUN=$(cygpath -w "$work/loader/okrun")
export MVM_E2E_IMAGE=$(cygpath -w "$images/mvm-program-e2e.oke")
export MVM_E2E_OPENARCH=$(cygpath -w "$images/programs/openarch-switch")

chmod +x "$images"/programs/*.oke
base="console=ttyS0 reboot=k panic=-1 ignore_loglevel apic=verbose"
for more in "" "tsc_early_khz=2000000" "lpj=8000000"; do
  echo "===== $base $more"
  began=$SECONDS
  timeout 60 okrun "$images/programs/mvm.oke" run --kernel "$MVM_E2E_KERNEL" --processors 2 --memory 256M \
    --provider "$MVM_E2E_PROVIDER" --append "$base $more" < /dev/null 2>&1 || echo "status $?"
  echo "===== took $((SECONDS - began)) s"
done
