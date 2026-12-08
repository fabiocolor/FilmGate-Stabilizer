#!/bin/sh
# Real film-scan sequences for the fgs_cli parity and contract checks, cut from the
# "Original scan" half of the film examples in assets/examples (see SOURCES.md):
#   night      16 mm night scene: four frame edges, left perforations (534x386, 120 frames)
#   muralla    35 mm trailer: left perforations beside a soundtrack, strong vertical weave (530x400, 96)
#   rightedge  16 mm street dance: frame edges, perforations (636x230, 120)
# Each as 10-bit DPX (all frames), 16-bit DPX, half-float ZIP EXR (40 frames) and float
# uncompressed EXR (30 frames), numbered from 86400.
#   sh ofx/tests/make_cli_fixtures.sh OUTPUT_DIR      (needs ffmpeg)
set -eu
out=${1:?usage: make_cli_fixtures.sh OUTPUT_DIR}
here=$(cd "$(dirname "$0")/../.." && pwd)
for spec in night:al-son-de-los-diablos:534:386 muralla:la-muralla-verde:530:400 rightedge:al-son-de-los-diablos-right-edge:636:230; do
  name=${spec%%:*}; rest=${spec#*:}; src=${rest%%:*}; rest=${rest#*:}; w=${rest%%:*}; h=${rest#*:}
  clip="$here/assets/examples/$src.mp4"
  crop="crop=$w:$h:0:41"
  mkdir -p "$out/$name/dpx10" "$out/$name/dpx16" "$out/$name/exr_half" "$out/$name/exr_float"
  ffmpeg -v error -y -i "$clip" -vf "$crop,format=gbrp10le" -start_number 86400 "$out/$name/dpx10/$name.%07d.dpx"
  ffmpeg -v error -y -i "$clip" -vf "$crop,format=gbrp16le" -frames:v 40 -start_number 86400 "$out/$name/dpx16/$name.%07d.dpx"
  ffmpeg -v error -y -i "$clip" -vf "$crop,format=gbrpf32le" -compression zip16 -format half -frames:v 40 -start_number 86400 "$out/$name/exr_half/$name.%07d.exr"
  ffmpeg -v error -y -i "$clip" -vf "$crop,format=gbrpf32le" -compression none -format float -frames:v 30 -start_number 86400 "$out/$name/exr_float/$name.%07d.exr"
done
echo "fixtures in $out"
