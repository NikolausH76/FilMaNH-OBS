#!/bin/zsh
# Fetches the headers the plugin is built against into .deps/:
#   - libobs and frontend/api from obs-studio, matching the installed OBS.app version
#   - SIMDe (headers only; libobs needs them on Apple Silicon)
# Re-run after updating OBS.
set -euo pipefail

root="${0:A:h:h}"
deps="$root/.deps"
app="${OBS_APP:-/Applications/OBS.app}"
simde_tag="v0.8.2"

version="$(defaults read "$app/Contents/Info.plist" CFBundleShortVersionString)"
echo "OBS Studio $version ($app)"
mkdir -p "$deps"

if [[ -d "$deps/obs-studio" ]]; then
  have="$(git -C "$deps/obs-studio" describe --tags --exact-match 2>/dev/null || true)"
  if [[ "$have" != "$version" ]]; then
    echo "Header sind für ${have:-?}, gebraucht wird $version – neu holen"
    rm -rf "$deps/obs-studio"
  fi
fi
if [[ ! -d "$deps/obs-studio" ]]; then
  git clone --quiet --depth 1 --branch "$version" --filter=blob:none --sparse \
    https://github.com/obsproject/obs-studio.git "$deps/obs-studio"
fi
git -C "$deps/obs-studio" sparse-checkout set libobs frontend/api

if [[ ! -d "$deps/simde" ]]; then
  git clone --quiet --depth 1 --branch "$simde_tag" https://github.com/simd-everywhere/simde.git "$deps/simde"
fi

echo "Fertig: $deps/obs-studio ($version), $deps/simde ($simde_tag)"
