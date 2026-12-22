# HD pictures for the old part libraries

`bld-hd-render` (`src/app/bld_hd_render.cpp`) draws 32 px/stud `.png` pictures for BlueBrick's 8 px/stud parts from the [LDraw parts library](https://www.ldraw.org/), and compares each with its `.gif`. It is a maintainer's tool: the installers don't contain it.

```sh
cmake --build build --target bld_hd_render
build/src/app/bld-hd-render \
    --library parts/BlueBrickParts/parts --ldraw <ldraw folder> \
    --overrides scripts/hd-parts/overrides.json \
    --out <folder outside the libraries> --folder Track --folder Road --check
```

It writes `<folder>/<part>.png` (exactly 4 times the `.gif`'s size), `<folder>/<part>.xml` (the old one plus a `<PixelsPerStud>32</PixelsPerStud>` line), `report.json`, and `review/index.html`, a page with the old and new pictures side by side. The library it reads is never changed. It exits with 3 when a part failed.

LDraw's parts are CC BY 2.0 and CC BY 4.0: whatever ships these pictures must credit ldraw.org. Don't commit the LDraw library or the pictures here.

## overrides.json

By default `2865.8` is drawn from LDraw's `2865.dat` in color 8, placed by the part's own `<LDraw>` block, with the `<SleeperID>` under each end. `parts` holds what differs, by part:

| Field | Meaning |
|---|---|
| `ldraw` | The LDraw file to draw instead |
| `why` | How that match was confirmed (needed with `ldraw`) |
| `color` | LDraw color code instead of the one in the name |
| `angle`, `x`, `z`, `height` | Placement instead of the whole `<LDraw>` block's: degrees, and LDU from the picture's center in LDraw's directions (a bigger `z` is up the picture) |
| `sleeper` | Part and color instead of `<SleeperID>`; `""` for none |
| `add` | More LDraw parts on this one, such as the tiles in a road plate's recesses: a list of `ldraw`, `color`, `angle`, `x`, `z`, `height`, placed in the main part's own LDraw coordinates |
| `heights` | `level`, `raised` or `ramp` instead of what the mesh says (needs `why`) |
| `skip` | Don't draw it, and why |
| `look` | What looked wrong by eye; the review page shows these parts first |

Never guess a match: a part LDraw doesn't have is a `skip`.

A set or a model from one (`158-1.set`, `6392-1.runway`) is skipped unless it has an `ldraw` here, which also needs a `color`. Only pictures of a few parts in plain sight belong here, with the set's inventory as evidence in `why`; buildings, vehicles and trains need a model of the set.

## Colors

Colors are LDraw's, which are LEGO's own. LEGO retired its Grey and Dark Grey (7 and 8), and the old pictures are in the neutral grays that replaced them, so those two are drawn as Medium and Dark Stone Grey (71 and 72). Monorail track is lighter in the old pictures and has Light Stone Grey (151) in the overrides.

## Studs

LDraw's thin stud outlines all but disappear on a zoomed-out map. A part with 16 studs or more in sight gets a wider ring around each, darker than the stud, or lighter on a dark one. Parts in `Track` don't, and the importer doesn't use this.

## Heights and slopes

A part with a height difference of a brick or more over at least a quarter of it is `raised`: higher levels are a little lighter, slopes darker, and drops have a soft shadow at their foot. A part that climbs from one end to the other is a `ramp`, and gets white arrows pointing uphill. Both come from the mesh, and `report.json` lists them with their rise and direction. Level parts, and level ground, keep LDraw's exact colors. The importer doesn't use any of this.

## Checks

- Shape: overlap at least 0.95, bounding box within 1 `.gif` pixel and center within 0.5.
- Holes: nothing see-through inside the part where the old picture is solid.
- Connections: each within 0.25 stud of the picture.
- Color: each color covering a tenth of the picture must be the same kind of color as in the old one (gray or not, hue within 45 degrees, lightness within 40). LDraw's official shades differ from the old brighter ones; the mean difference is reported, but doesn't fail a part.
- Orientation: the picture must not match the old one better when turned or mirrored.
- Heights: levels and slopes must be visible, and a ramp's arrows must point uphill, at 32 and at 8 px/stud.
