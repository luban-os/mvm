#!/usr/bin/env bash
# Installs the tools a CI job names (mcpp, mtest, okrun) at the versions of .xlings.json, through xlings, on
# Linux, macOS and Windows. A download that fails is tried again: a mirror answers late after a release.
set -euo pipefail
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*)
    powershell -NoProfile -Command 'irm https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.ps1 | iex'
    bin="$USERPROFILE\\.xlings\\subos\\current\\bin"; export PATH="$(cygpath "$bin"):$PATH" ;;
  *)
    curl -fsSL --retry 5 https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.sh | bash
    bin="$HOME/.xlings/subos/current/bin"; export PATH="$bin:$PATH" ;;
esac
echo "$bin" >> "$GITHUB_PATH"
for tool in "$@"; do
  version=$(sed -n "s/^ *\"$tool\": *\"\\([^\"]*\\)\".*/\\1/p" .xlings.json)
  for attempt in 1 2 3 4 5; do
    if xlings install -y "$tool${version:+@$version}"; then break; fi
    [ "$attempt" = 5 ] && { echo "::error::$tool $version could not be installed"; exit 1; }
    sleep 30
  done
  "$tool" --version
done
