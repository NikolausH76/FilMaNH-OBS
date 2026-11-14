#!/bin/zsh
# Builds the plugin and installs it for the current user:
#   ~/Library/Application Support/obs-studio/plugins/filmanh-obs.plugin
# To uninstall, delete that folder.
set -euo pipefail

root="${0:A:h:h}"
dest="$HOME/Library/Application Support/obs-studio/plugins"

app="${OBS_APP:-/Applications/OBS.app}"

OBS_APP="$app" "$root/scripts/fetch-obs-headers.sh"

# Use Ninja if available; an existing build directory keeps its generator
gen=()
if [[ ! -f "$root/build/CMakeCache.txt" ]] && command -v ninja >/dev/null; then
  gen=(-G Ninja)
fi
cmake -S "$root" -B "$root/build" "${gen[@]}" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DOBS_APP="$app" >/dev/null
cmake --build "$root/build" --target filmanh-obs-sign

mkdir -p "$dest"
rm -rf "$dest/filmanh-obs.plugin"
ditto "$root/build/filmanh-obs.plugin" "$dest/filmanh-obs.plugin"
codesign --verify "$dest/filmanh-obs.plugin"
echo "Installiert: $dest/filmanh-obs.plugin"

if pgrep -xq OBS; then
  echo "OBS läuft gerade – das Plugin wird erst nach einem Neustart von OBS geladen."
fi
