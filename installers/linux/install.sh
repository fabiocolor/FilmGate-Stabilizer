#!/bin/sh
set -eu
case $(uname -m) in
  x86_64) ;;
  *) echo "FilmGate Stabilizer requires x86-64 Linux." >&2; exit 1 ;;
esac
src=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
plugins=${1:-/usr/OFX/Plugins}
bundle=FilmGateStabilizer.ofx.bundle
mkdir -p "$plugins"
stage=$(mktemp -d "$plugins/.filmgate.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
cp -R "$src/$bundle" "$stage/$bundle"
# Replace each shipped file with a rename on the destination filesystem.
# Additional files in the user's bundle are left alone.
(cd "$stage" && find "$bundle" -type d) | while IFS= read -r dir; do
  mkdir -p "$plugins/$dir" || exit 1
done
(cd "$stage" && find "$bundle" -type f) | while IFS= read -r file; do
  mv -f "$stage/$file" "$plugins/$file" || exit 1
done
echo "Installed $plugins/$bundle"
