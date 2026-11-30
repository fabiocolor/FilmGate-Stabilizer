# Examples

Every example was rendered in DaVinci Resolve Studio 21.1 on the Fusion page,
with the plugin measuring the weave itself. The original and the stabilized
version come from the same project: once with the plugin bypassed and once
enabled.

**How the results were measured.** On each clip we measured something the
plugin did not use, so it could not simply agree with itself: the perforations
when it followed the frame edges, the picture edge when it followed the
perforations, or details in the scene. The number is how far that feature moves
between consecutive frames, at the 95th percentile, in pixels of the original
scan. Lower is steadier. Where an earlier version of FilmGate (the command-line
analyzer, set up by hand for that clip) was run on the same frames, its result
is shown too.

| Clip | Settings | Measured on | Original | FilmGate | Earlier, set up by hand |
|---|---|---|---:|---:|---:|
| Ellis Island landing, 1903 | Search Range 5% | Scene, vertical | 10.4 (one jump of 52) | **4.5** (largest 8.8) | 5.7 |
| Steam whistle, Westinghouse works | Defaults | Scene, sideways | 9.9 | **1.2** | 2.0 |
| *Al son de los diablos*, street dance | Correct: Horizontal Only | Perforations, sideways | 4.2 | **0.9** | 1.0 |
| *La muralla verde*, 35 mm trailer | Track: Perforations | Upper frame line, vertical | 15.1 | **2.1** | 2.0 |
| *Al son de los diablos*, night scene | Track: Perforations | Right picture edge, sideways | 4.1 | **0.9** | 1.1 |

## Ellis Island landing

![Ellis Island transfer, original and stabilized](../assets/examples/ellis-island-lower-edge.webp)

A Library of Congress transfer of a 1903 film ([film record](https://www.loc.gov/item/00694367/)),
frames 1480–1575. There are no sprocket holes; thin strips of the frame edge
survive on the right, at the top and at the bottom. About half a second in, the
film slips 52 pixels for two frames. The plugin sees that both the edge and its
strength are unchanged, so it treats the slip as real and corrects it. Search
Range is raised to 5% so that a 52-pixel jump is within reach.

[Play the comparison](../assets/examples/ellis-island-lower-edge.mp4)

## Steam whistle, Westinghouse works

![Steam whistle, original and stabilized](../assets/examples/steam-whistle-right-edge.webp)

A Library of Congress transfer ([film record](https://www.loc.gov/item/96521939/)),
frames 204–323. Only the right edge of the frame is visible, and only above the
roof. The plugin uses the part of the edge it can read and skips the rest. The
vertical movement stays, because no top or bottom edge is visible.

[Play the comparison](../assets/examples/steam-whistle-right-edge.mp4)

## *Al son de los diablos*, street dance

![Street dance, original and stabilized](../assets/examples/al-son-de-los-diablos-right-edge.webp)

16 mm colour, frames 4519–4638 of the scan. The plugin finds all four frame
edges. This shot weaves sideways only, so **Correct** is set to **Horizontal
Only**; correcting the vertical direction as well would only add a pixel of
measurement noise. The scan is shown as supplied, in Cineon log, so the colours
look flat.

[Play the comparison](../assets/examples/al-son-de-los-diablos-right-edge.mp4)

## *La muralla verde*, 35 mm trailer

![Trailer scan, original and stabilized, with a detail of the top edge](../assets/examples/la-muralla-verde.webp)

A raw 4K trailer scan with heavy vertical weave. The perforations are on the
left, next to an optical soundtrack. The plugin picks the perforations, whose
pattern repeats on every frame, and leaves the soundtrack, whose pattern
changes.

[Play the comparison](../assets/examples/la-muralla-verde.mp4)

## *Al son de los diablos*, night scene

![Night scene, original and stabilized, with a detail of the right picture edge](../assets/examples/al-son-de-los-diablos.webp)

16 mm colour. The night sky runs into the dark border, but the perforations stay
visible on the left. They are faint (the holes are only a little brighter than
the film base), and the plugin still finds them.

[Play the comparison](../assets/examples/al-son-de-los-diablos.mp4)

## Making your own comparison

Render the clip twice, with the plugin bypassed and enabled, then:

```sh
python3 tools/make_comparison.py original.mov stabilized.mov out/myclip \
    --start 100 --frames 48 --slice-x 1024 --log
```

This writes `out/myclip.gif` (side by side) and `out/myclip-slice.png`, a time
slice: one column of pixels per frame, so weave shows as wavy lines and a steady
picture as straight ones. Use `--slice-range` to enlarge a narrow band around an
edge, `--crop` to show part of the frame and `--log` for Cineon or ACEScct scans.
