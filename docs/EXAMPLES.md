# Film examples

## Ellis Island landing

The Library of Congress transfer of this 1903 film retains a narrow, uneven black strip along the bottom. FilmGate followed the boundary between that strip and the picture. The passengers and the gangway were outside the area used for tracking. [Library of Congress film record](https://www.loc.gov/item/00694367/)

The comparison shows frames 1480–1575 of the supplied 1440 × 1080 transfer at its encoded 24 fps. Both sides show the full frame. Watch the railings above the passengers. About half a second in, the railings jump up by 51.9 pixels and then back down by 52.5 pixels two frames later. With FilmGate enabled, those same jumps measure 1.7 and 5.1 pixels. Across all 95 consecutive frame pairs, the 95th percentile of vertical movement fell from 10.2 to 5.7 pixels. Smaller jumps remain.

![Ellis Island landing, full frame before and after](../assets/examples/ellis-island-lower-edge.webp)

[Play the comparison](../assets/examples/ellis-island-lower-edge.mp4) · [Lower frame edge settings](../presets/ellis-island-lower-edge.json)

## Using a surviving film edge

[Watch both setups and their results](../assets/examples/using-a-surviving-film-edge.mp4). The green strip shows where the analyzer looks. The yellow circle marks a detail to watch during playback.

### A right edge for sideways weave

In *Steam whistle, Westinghouse works*, the right edge of the scan moves sideways while steam rises through the picture. Choose **Right**, set the surround to **Dark** and correct **Horizontal** movement. Keep the measuring area above the roof, where the sky and film margin are easy to tell apart. The preset allows the edge to move up to 72 pixels either side of its starting position. [Library of Congress film record](https://www.loc.gov/item/96521939/)

![The marked search area follows the right film edge above the roof. The whistle rim is circled.](../assets/examples/steam-whistle-right-edge-setup.jpg)

Watch the rim of the whistle. Horizontal movement of the whistle and roof fell from 9.7 to 1.3 pixels at the 95th percentile, measured on 118 of 119 consecutive frame pairs. The vertical movement is still visible.

[Play the five-second comparison](../assets/examples/steam-whistle-right-edge.mp4) · [Right-edge preset](../presets/steam-whistle-right-edge.json) · [Original transfer](https://tile.loc.gov/storage-services/service/mbrs/westhpp/2207/2207.mp4)

### A picture edge on a colour print

In *Al son de los diablos*, dancers in devil masks cross a street on 16 mm colour film. The picture drifts from side to side. Its right edge meets the clear film base, so choose **Right**, set the surround to **Bright** and correct **Horizontal** movement. Keep the search area between the frame lines. This preset allows 48 pixels either side of the reference edge.

![The search area follows the right edge of the picture. The window of the white house is circled.](../assets/examples/al-son-de-los-diablos-right-edge-setup.jpg)

Watch the window of the white house as the dancers pass. The thin dark border on the left of the picture, which the analyzer does not measure, moved 5.0 pixels between frames in the scan and 1.5 pixels with FilmGate enabled (95th percentile, all 119 frame pairs). Its largest jump, about 3.5 seconds in, fell from 8.5 to 4.2 pixels.

[Play the five-second comparison](../assets/examples/al-son-de-los-diablos-right-edge.mp4) · [Right picture-edge preset](../presets/al-son-de-los-diablos-right-edge.json)

### Run the examples

Copy the matching preset to your working folder. Both clips play at the supplied 24 fps. Use the first command with the full Library of Congress file. The second shows the settings used for *Al son de los diablos*; use it as a model for your own colour scan. Set up the [installed analyzer](USER_GUIDE.md#analyzer-setup) first.

```sh
python3 film_gate_stabilizer.py --input 2207.mp4 --config steam-whistle-right-edge.json --start 204 --length 120 --reference 60 --output steam-analysis
python3 film_gate_stabilizer.py --input al-son-de-los-diablos.mov --config al-son-de-los-diablos-right-edge.json --start 4519 --length 120 --reference 60 --output diablos-analysis
```

In Resolve, trim to the same source frames (204–323 or 4519–4638, counting from zero). Add **FilmGate Stabilizer** before resizing. Open **Scan Analysis File** and select `FilmGateStabilizer.ofx.txt` from the output folder. In a Fusion composition whose first rendered frame is 0, use **Use Frame Numbers** and set **Tracking Frame Offset** to **1**.

For your own scan, change the preset coordinates to fit its original resolution and choose a search range wide enough to cover the largest movement you see. Preview a detail away from the measured edge to check the result.

## Tracking a visible aperture

### A hillside scene with rounded corners

This five-second excerpt uses the full 3656 × 3112 frame as supplied, including the preview watermark. The top and left aperture edges stay visible while the two figures move. FilmGate tracked those two edges for 120 frames at 24 fps.

Across the shot, the lower edge drifted through 17.6 pixels vertically before correction and 7.3 pixels after. The change is smaller at the right edge. On the hillside itself, vertical movement from one frame to the next fell from 2.3 to 0.9 pixels at the 95th percentile.

![Full archive preview and a detail of the lower aperture edge](../assets/examples/hillside-aperture.webp)

[Play the comparison](../assets/examples/hillside-aperture.mp4) · [Aperture settings](../presets/hillside-aperture.json)

## Tracking perforations

Both clips play at the original 24 frames per second. The top row shows the
full scan. The lower row shows the same crop on both sides, one source pixel
per video pixel when viewed at the file's native size. For each clip, Resolve
Studio 21.1.1 rendered the same frames twice, with the effect bypassed and
then enabled. There is no added shake, zoom or smoothing.

| Scan | Excerpt (first source frame is 0) | Tracking marks | Movement before → after |
|---|---|---|---|
| *La muralla verde*, 35 mm trailer, 4096 × 3072 | 1488–1583, 4 seconds | Two perforations, vertical correction | Upper frame line, 15.8 → 2.1 px |
| *Al son de los diablos*, 16 mm night scene, 2368 × 1712 | 2712–2831, 5 seconds | Two left perforations, horizontal and vertical correction | Right picture edge, 4.0 → 1.1 px |

The measurement uses an edge outside the tracking rectangles. It is the 95th
percentile of the absolute movement between consecutive frames in the full-size
render. All 95 frame pairs in the trailer and all 119 in the dance are included.

### *La muralla verde*

The upper frame line jumps while the man and passing traffic move through the
shot. The two tracking rectangles sit on perforations to the left of the
soundtrack. The faded colour is present in the scan.

![Trailer scan and upper frame line before and after](../assets/examples/la-muralla-verde.webp)

[Play the comparison](../assets/examples/la-muralla-verde.mp4) · [Use this preset](../presets/trailer-35mm-perforations-y.json)

### *Al son de los diablos*

The dark sky makes the picture boundary hard to follow in parts of the shot.
The perforations stay visible while the dancers cross the frame. Four frames
used estimates from the other measurements. The analyzer lists them in
`review.txt`.

![Night scene and right picture edge before and after](../assets/examples/al-son-de-los-diablos.webp)

[Play the comparison](../assets/examples/al-son-de-los-diablos.mp4) · [Use this preset](../presets/perforations-dark-scene.json)

### *Tacna-Arica*, 35 mm silent print

For larger slips, this earlier example uses the perforation strip and printed
frame lines. The time slice follows a single column through 300 frames spanning
an intertitle and the start of a street shot. Read it from left to right.

![Tacna-Arica before and after](../assets/examples/tacna-arica.gif)

![Time slice through the intertitle and street shot](../assets/examples/tacna-arica-slice.jpg)

[Perforation-strip preset](../presets/silent-35mm-print-perforation-strip.json)

## Footage it handles

| Footage | What makes it hard | Setup | Result |
|---|---|---|---|
| *Tacna-Arica*, 35 mm silent print, full reel | Slips of up to 200 px; picture moves against the perforations | Marks on the printed frame line, separate horizontal marks, named shots, recentring and picture fallback ([preset](../presets/slipping-print-full-reel.json)) | Every shot stabilized except the first three frames of the reel |
| *La muralla verde*, 35 mm trailer | Vertical weave | Two perforations | Upper frame line 15.8 → 2.1 px in the excerpt above |
| *Al son de los diablos*, 16 mm, night dance | Black sky runs into the frame line | Perforations ([preset](../presets/perforations-dark-scene.json)) | Right edge 4.0 → 1.1 px in the excerpt above |
| *La Venus Negra*, 16 mm, dancer on a black stage | Black picture meets the dark film margin | Perforations | Already steady (1.0 px); left unchanged, no frame thrown |
| *The Frontier Experience*, portrait against black | Rounded corners, dark background | Perforations, vertical only | Already steady (1.2 px); left unchanged |
| *Miss Universo*, 16 mm colour | Rounded aperture corners | Frame edges ([preset](../presets/aperture-edges-16mm.json)) | Clearly steadier horizontally |
| *El Tinterillo*, 16 mm | The print bends, so top and bottom perforations drift up to 6 px apart | Perforations with continuity on ([preset](../presets/perforations-xy-16mm.json)) | Continuity solves the frames where the marks disagree instead of dropping them, which removes the jumps this caused |
| Wong family films, Regular 8 | Holes vary 2–10 px from frame to frame | Perforations, vertical only ([preset](../presets/perforations-y-regular-8mm.json)) | Vertical weave removed. There is no clean feature to measure here, so judge by eye. Keep the strength at 1. |
| WWII archive excerpts, 16 mm and 35 mm ([HISTORIAN dataset](https://github.com/dahe-cvl/historian_dataset)) | Narrow picture borders | Frame line for vertical, printed side edges for horizontal ([preset](../presets/frame-line-y-picture-edge-x.json)) | Horizontal movement reduced on all five clips (for example 1.15 → 0.52 px); vertical about the same |
| *Rebelión de las tapadas*, 35 mm cut reel | Shots printed at different positions | Per-shot reference ([preset](../presets/cut-reel-per-shot-reference.json)) | Inside the street shot 2.9 → 2.2 px, largest step 14.9 → 6.9 px. Each shot keeps its own framing. |
| 35 mm archive file, 1440×1080 | Very little weave, small perforations | `"exterior_mark_gain": "auto"` ([preset](../presets/low-weave-auto-strength.json)) | Left as steady as the source (0.8 px). At full strength the marks' own noise would have added movement (2.8 px). |
| *Rosaura*, 35 mm | Perforations partly cropped by the scanner | Two partial perforations ([preset](../presets/cropped-perforations-35mm.json)) | Untracked picture side edge 4.5 → 2.3 px, while the camera pans |

## Where it does not help yet

- **Dark scans with tight borders and no perforations.** When the only
  physical feature is a faint picture edge that merges into a dark border, little weave may be removed. Check the result at playback speed.
- **Picture-only transfers.** A door frame, tree line or other edge in the scene can give a false reading. Use a picture-based stabilizer when the transfer has no visible film mark.
- **Rotation, scale changes and warping.** Only horizontal and vertical
  movement is corrected. Rotation and uniform scale from two marks is
  available as an experimental setting.

## Making your own comparison

```sh
python3 tools/make_comparison.py original.mov stabilized.mov out/myclip \
    --start 100 --frames 48 --slice-x 1024 --log
```

This writes `out/myclip.gif` (side by side) and `out/myclip-slice.png` (time
slice). Use `--slice-range` to enlarge a narrow band around an edge, `--crop` to
show part of the frame and `--log` for Cineon or ACEScct scans. Render the
stabilized clip from your host, or with `python3 render.py ANALYSIS_DIR OUT_DIR`.
