#!/bin/sh
set -eu
if [ "$#" -ne 3 ]; then
  echo "Usage: package.sh BUILD_DIR VERSION OUTPUT_DIR" >&2
  exit 2
fi
bundle=FilmGateStabilizer.ofx.bundle
codesign --verify --strict "$1/$bundle"
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/Library/OFX/Plugins" "$3"
ditto "$1/$bundle" "$stage/Library/OFX/Plugins/$bundle"
# An empty component list installs strictly by payload path.
cat > "$stage/components.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><array/></plist>
PLIST
mkdir "$stage/root"
mv "$stage/Library" "$stage/root/"
pkgbuild --root "$stage/root" --component-plist "$stage/components.plist" \
  --identifier com.fabiocolor.filmgatestabilizer.pkg --version "$2" \
  --install-location / "$3/FilmGateStabilizer-$2-macOS.pkg"
