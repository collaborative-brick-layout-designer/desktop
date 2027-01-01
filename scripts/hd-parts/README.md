# HD pictures for the old part libraries

`bld-hd-render` (`src/app/bld_hd_render.cpp`) draws 32 px/stud `.png` pictures for BlueBrick's 8 px/stud parts from the [LDraw parts library](https://www.ldraw.org/), and compares each with its `.gif`. It is a maintainer's tool: the installers don't contain it.

```sh
cmake --build build --target bld_hd_render
build/src/app/bld-hd-render \
    --library parts/BlueBrickParts/parts --ldraw <ldraw folder> \
    --svg scripts/hd-parts/svg --stl <folder with 4DBrix's STL files> --models <folder with models of sets> \
    --overrides scripts/hd-parts/overrides.json \
    --out <folder outside the libraries> --folder Track --folder Road --check
```

It writes `<folder>/<part>.png` (exactly 4 times the `.gif`'s size), `<folder>/<part>.xml` (the old one plus a `<PixelsPerStud>32</PixelsPerStud>` line), `report.json`, and `review/index.html`, a page with the old and new pictures side by side. The library it reads is never changed. It exits with 3 when a part failed.

`--svg`, `--stl` and `--models` are for the parts LDraw doesn't have; without them those parts are skipped.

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
| `stl` | A model file to draw instead of an LDraw one, see below (needs `why`); also in `add` |
| `model` | A model of a whole set to draw instead, see below (needs `why`); also in `add` |
| `submodel` | With `model`: draw only this `0 FILE` block of it |
| `without` | With `model`: a list of submodels and parts to leave out; `"name#2"` is the second line of the file that places it |
| `only` | With `model`: a list like `without`, of all that is drawn. Mostly in `add` |
| `rails` | With `stl`: LDraw color of its top faces, the railheads |
| `roll`, `tilt` | With `stl`: degrees it is turned about its long side, then its right end raised |
| `cut` | Leaves out what lies past a line: a list of `[x, y, angle]`, a point in studs from the picture's center (y down) and the direction of "past", clockwise. With `add`, a track LEGO never made is put together from the ends of real ones |
| `detail` | The new picture has more detail than the old one, and what: see Checks (needs `why`) |
| `heights` | `level`, `raised` or `ramp` instead of what the mesh says (needs `why`) |
| `skip` | Don't draw it, and why |
| `look` | What looked wrong by eye; the review page shows these parts first |

Never guess a match: a part LDraw doesn't have is a `skip`.

`colors` gives names to LDraw color codes, for `color` and `rails` to use: the 4DBrix railheads (standard and narrow gauge) and levers have one each, so changing one of them everywhere is one line. `folders` leaves a whole folder out, with the reason: the clubs' logos are theirs and keep their own pictures. Don't redraw them.

A set or a model from one (`158-1.set`, `6392-1.runway`) is skipped unless it has an `ldraw` here, which also needs a `color`. Only pictures of a few parts in plain sight belong here, with the set's inventory as evidence in `why`; buildings, vehicles and trains need a model of the set.

## Drawings (svg/)

A part that is a plain shape, such as a table, is drawn from `svg/<folder>/<part>.svg` when there is one. Its `viewBox` is the `.gif`'s size in studs (pixels / 8), so it lines up by itself. It holds shapes only: no text, which would depend on the fonts installed, and no pictures. The tool needs Qt SVG for these; without it, they fail and say so.

`make_svgs.py` makes the files, so change that instead: tables (with wood of our own, not the old photo), track supports and a road plate. The lettering is outlines from Liberation Sans (SIL OFL 1.1), so only whoever runs the script needs the font; `HD_FONTS` can name the folders to look in.

## 4DBrix parts (`stl`)

The 4DBrix parts are drawn from the maker's own files for 3D printing, which aren't in this repository and can't be: don't commit them, or anything made from their meshes. `--stl` is the folder they are in, and `stl` a file in it. The model's middle goes where `x` and `z` say, its lowest point at `height`. An STL has no colors or outlines: `color` and `rails` give the colors, and outlines are drawn at sharp creases and open borders. Files that aren't sound binary STLs, or are too big, fail the part.

## Sets (`model`)

A set, or a building or wagon of one, is drawn from an LDraw model of it (`.mpd` or `.ldr`), such as those in LDraw's [Official Model Repository](https://library.ldraw.org/omr/sets). `--models` is the folder they are in. They aren't in this repository: each has an author and a license of its own, which its header states and `report.json` and the review page list. Only use models whose license allows it, and credit their authors wherever the pictures go.

The old picture is the reference. `submodel` draws one wagon of a train by itself; `without` leaves out what the old picture doesn't have. A car or minifigure that stands somewhere else in the old picture is left out with `without` and put back with `add`:

```json
"6382-1.set": {
  "model": "6382-1.mpd", "why": "LDraw OMR, set 6382-1", "z": -9.53,
  "without": ["6382 - car 1.ldr"],
  "add": [{ "model": "6382-1.mpd", "submodel": "6382 - car 1.ldr", "angle": 30, "x": 157.5, "z": -130, "height": -48 }]
}
```

Things without a submodel of their own, or that lean, are moved with `only`: it draws them where the model has them, and `angle`, `x` and `z` turn and move that whole model. `"without": ["3626bp01.dat#2", "973.dat#2"]` and `"only"` with the same list move one figure of several.

`color` is for a submodel that takes the color it is placed in (LDraw's color 16). A part LDraw doesn't have fails the set. Sets keep every color as it is, whatever its height: only slopes are darker, and drops have their shadow. All their studs are outlined.

## Colors

Colors are LDraw's, which are LEGO's own. LEGO retired its Grey and Dark Grey (7 and 8), and the old pictures are in the neutral grays that replaced them, so those two are drawn as Medium and Dark Stone Grey (71 and 72). Monorail track is lighter in the old pictures and has Light Stone Grey (151) in the overrides.

## Studs

LDraw's thin stud outlines all but disappear on a zoomed-out map. A part with 16 studs or more in sight gets a wider ring around each, darker than the stud, or lighter on a dark one. Parts in `Track` and those from STL files don't, and the importer doesn't use this.

## Heights and slopes

A part with a height difference of a brick or more over at least a quarter of it is `raised`: higher levels are a little lighter, slopes darker, and drops have a soft shadow at their foot. A part that climbs from one end to the other is a `ramp`, and gets white arrows pointing uphill. Both come from the mesh, and `report.json` lists them with their rise and direction. Level parts, and level ground, keep LDraw's exact colors. The importer doesn't use any of this.

## Checks

- Shape: overlap at least 0.95, bounding box within 1 `.gif` pixel and center within 0.5. For a part with `detail`, whose old picture is a filled shape, the overlap and center would only count the gaps between its ties: instead at least 0.95 of the new picture must lie on the old shape (give or take a pixel), with the same bounding box, and holes aren't checked.
- Holes: nothing see-through inside the part where the old picture is solid.
- Connections: each within 0.25 stud of the picture.
- Color: each color covering a tenth of the picture must be the same kind of color as in the old one (gray or not, hue within 45 degrees, lightness within 40). LDraw's official shades differ from the old brighter ones; the mean difference is reported, but doesn't fail a part.
- Orientation: the picture must not match the old one better when turned or mirrored.
- Heights: levels and slopes must be visible, and a ramp's arrows must point uphill, at 32 and at 8 px/stud.

## HD packs (`make_packs.py`)

`make_packs.py` puts the pictures into HD packs, one zip for each folder of a library, and lists them in `hd-packs.json`. It needs only Python, and refuses to write into this repository.

```sh
python3 scripts/hd-parts/make_packs.py --library parts/BlueBrickParts/parts \
    --parts <bld-hd-render's folder> --ldraw <ldraw folder> \
    --sets <folder with the sets' pictures>/batch2.json \
    --version 1.0 --out <folder outside the repository>
python3 scripts/hd-parts/test_make_packs.py     # its test
```

`--list` takes pictures from anywhere, with credits of their own: a `.json` with `pictures`, a list of `folder`, `part`, `picture` (its path from the `.json`) and `credits` (a list of `author`, `license`, `source`, `changes`). It can be used with the others or alone.

An HD pack belongs to one folder of a parts library, its parent: "Train HD" to `Train`. It works the same for a library of its own, such as TrixBrix: give the folder that holds `TrixBrix/` as `--library`. The zip is flat and holds only `pack.json` and `<part>.png`, named like the part's own picture. There is no part data in it: a part's size, connections and everything saved come from the parent.

| Field of `pack.json` | Meaning |
|---|---|
| `format`, `kind` | `1` and `hd-pictures` |
| `id`, `name`, `version` | `hd-train`, `Train HD`, `1.0` |
| `parent` | The library's folder it has pictures for |
| `minAppVersion` | The oldest `desktop` and `web` that can use it; either may be missing |
| `credits` | Who made what the pictures were drawn from: `author`, `license`, and if there is one the `source` and the `changes` we made (CC BY asks to say so; every set has it) |
| `pictures` | For each part, the numbers of its `credits` (from 0), and `of`: the SHA-256 of the old picture it was drawn from |

A picture is used only for the part it was drawn from: `of` must be the part's own picture, and the new one exactly 4 times its size. So a part somebody changed, or one its library changed later, shows its own picture.

`credits.json` says whom to name for pictures from LDraw's parts, from our own drawings and from 4DBrix's models; LDraw's parts are also credited to their authors, and sets to the author of the model. A picture without a credit stops the tool. The apps show the credits in the pack's details, as the licenses (CC BY) ask, so keep them complete.
