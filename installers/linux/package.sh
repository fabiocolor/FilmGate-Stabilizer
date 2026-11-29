#!/bin/sh
set -eu
if [ "$#" -ne 3 ]; then
  echo "Usage: package.sh BUILD_DIR VERSION OUTPUT_DIR" >&2
  exit 2
fi
bundle=FilmGateStabilizer.ofx.bundle
test -f "$1/$bundle/Contents/Linux-x86-64/FilmGateStabilizer.ofx"
name=FilmGateStabilizer-$2-linux-x86_64
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/$name" "$3"
cp -R "$1/$bundle" "$stage/$name/"
cp -R "$(dirname "$0")/../notices/linux" "$stage/$name/runtime-licences"
cp "$(dirname "$0")/install.sh" "$stage/$name/install.sh"
chmod 755 "$stage/$name/install.sh"
COPYFILE_DISABLE=1 tar --format=ustar -C "$stage" -czf "$3/$name.tar.gz" "$name"
