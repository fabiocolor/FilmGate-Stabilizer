# Presets

These presets are for the [command-line analyzer](../docs/ANALYZER.md). The plugin itself needs none: it finds the frame edges or perforations by itself.

Starting configurations for common kinds of scan. Each one was made for a
specific scan, so the pixel coordinates (`gate_box`, mark rectangles, search
distances) will need adjusting for yours. Open a frame of your scan, read the
positions in pixels and edit the file.

See [Choosing a setup](../docs/ANALYZER.md#choosing-a-setup) for which one to
start from, and [Settings](../docs/ANALYZER.md#settings) for what each line
does.

| Preset | Made for | Mode |
|---|---|---|
| [aperture-edges-16mm](aperture-edges-16mm.json) | 16 mm, 2048×1470, dark surround | Frame edges |
| [silent-35mm-print-perforation-strip](silent-35mm-print-perforation-strip.json) | 35 mm silent print, 2048×1556, clear side margins, large slips | Frame edges and perforation strip |
| [perforations-xy-16mm](perforations-xy-16mm.json) | 16 mm, 2048×1480 | Marks on two perforations |
| [perforations-dark-scene](perforations-dark-scene.json) | 16 mm night scene, 2368×1712 | Marks on perforations |
| [perforations-y-regular-8mm](perforations-y-regular-8mm.json) | Regular 8, 4096×3112, worn holes | Marks on perforations, vertical only |
| [cropped-perforations-35mm](cropped-perforations-35mm.json) | 35 mm, 4K, perforations partly cropped | Marks on two partial perforations |
| [steam-whistle-right-edge](steam-whistle-right-edge.json) | 1440 × 1080 transfer with a dark right margin | Right edge above the roof, horizontal only |
| [al-son-de-los-diablos-right-edge](al-son-de-los-diablos-right-edge.json) | 2368 × 1712 colour print with a clear film base to the right of the picture | Right picture edge, horizontal only |
| [ellis-island-lower-edge](ellis-island-lower-edge.json) | 1440 × 1080 Ellis Island transfer with a narrow strip below the picture | Lower frame edge, vertical only |
| [hillside-aperture](hillside-aperture.json) | Rounded aperture in a 3656×3112 scan with no visible perforations | Top and left edges |
| [printed-frame-line-y](printed-frame-line-y.json) | 35 mm print, 2048×1556, picture moves against the perforations | Marks on the frame line, vertical only |
| [trailer-35mm-perforations-y](trailer-35mm-perforations-y.json) | 4096 × 3072 trailer scan, two perforations on the left | Vertical movement |
| [trailer-35mm-frame-line-y](trailer-35mm-frame-line-y.json) | 35 mm trailer, 4096×3072 | Marks on the frame line below the picture |
| [frame-line-y-picture-edge-x](frame-line-y-picture-edge-x.json) | 16 mm archive file, 1440×1080 | Frame line for vertical, printed side edges for horizontal |
| [cut-reel-per-shot-reference](cut-reel-per-shot-reference.json) | 35 mm cut reel, 4096×3112 | Marks with a per-shot reference |
| [slipping-print-full-reel](slipping-print-full-reel.json) | Full 35 mm reel, 2048×1556, slips up to 200 px | Frame line, separate horizontal marks, named shots, recentring, picture fallback |
| [low-weave-auto-strength](low-weave-auto-strength.json) | 35 mm file, 1440×1080, very little weave | Marks with `"auto"` strength |

The slipping-print preset lists the shot starts of its own reel in
`exterior_mark_shots`. Replace them with yours, or remove the line.

Run a preset with:

```sh
python3 film_gate_stabilizer.py --input CLIP --config presets/NAME.json --output NEW_FOLDER
```

Exterior-mark presets need **Use Frame Numbers** in the plugin.
