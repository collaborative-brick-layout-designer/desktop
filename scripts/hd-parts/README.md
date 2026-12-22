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
| `skip` | Don't draw it, and why |
| `look` | What looked wrong by eye; the review page shows these parts first |

Never guess a match: a part LDraw doesn't have is a `skip`.

## Checks

Shape overlap at least 0.95, bounding box within 1 `.gif` pixel and center within 0.5; every connection within 0.25 stud of the picture; mean color difference (CIE76) at most 15; and the picture must not match the old one better when turned or mirrored.
