#pragma once

#include "../../geom/Mesh.h"

#include <QImage>
#include <QMargins>
#include <QPointF>
#include <QRectF>

#include <optional>

namespace bld::import {

// Rasterize a geom::Mesh into a top-down (drop-Y) sprite suitable for
// emitting as a BlueBrick part image.
//
// Coordinate convention:
//   * The mesh is in LDraw-equivalent units. 20 LDU = 1 stud (the
//     BlueBrick / vanilla convention).
//   * Output `pxPerStud` defaults to 8 (BlueBrick's sampling rate).
//   * "Top-down" means we drop Y (LDraw up-axis) and project (x, z).
//     Higher-Y triangles draw on top of lower-Y triangles.
//   * Image size is whole studs plus `marginPx` on each side: around
//     the bottom layer's stud lattice when it has one (baseLattice), so
//     the part sits on the grid, else the XZ bounding box padded to
//     whole studs (see RasterizeResult::spriteStuds).
//
// Implementation:
//   * A supersampled z-buffer (highest Y wins), downscaled smoothly at
//     the end. Opaque triangles take the depth buffer; see-through ones
//     blend over it from the lowest up.
//   * Outlines (`wireframe`) are drawn into the same buffer, between the
//     two, depth tested per sample. LDraw type-5 lines aren't drawn.
struct RasterizeOptions {
    int     pxPerStud = 8;
    double  studsPerLdu = 1.0 / 20.0;     // 20 LDU per stud
    int     marginPx = 2;
    bool    antialias = true;

    // Supersampling factor: rasterise at (pxPerStud * ssaa) internally,
    // then smooth-downscale to pxPerStud. ssaa=4 is a good quality/cost
    // sweet spot — visibly cleaner edges than QPainter AA alone, while
    // 16× memory/time stays cheap for typical part sprites.
    int     ssaa = 4;

    // Stroke the mesh's `edges` (LDraw type-2 wireframe lines) over
    // the filled triangles. Without this, flat baseplates and plate
    // tops render as featureless color blobs — the stud outlines,
    // brick seams, and embossed-print silhouettes all live in the
    // type-2 lines. With this on, the sprite reads as a real LEGO
    // top-down rather than a flat fill. A line shows only where it lies
    // on the visible surface: not under a brick, faint under a window.
    bool    wireframe = false;

    // The canvas, in mesh stud coords, instead of the layout above: exactly
    // this area is drawn, whatever sticks out of it is cut off, and it need
    // not be whole studs, only whole pixels at pxPerStud. For drawing a part
    // to the size of a picture it already has (src/app/hdrender).
    std::optional<QRectF> canvasStuds;

    // How many samples may be painted, each face over the others: a damaged
    // file can pile a million bricks on one spot. The biggest sets need a
    // fifteenth of it. Above it, coarser (RasterizeResult::coarser), then
    // no picture.
    double maxPainted = 15e9;
};

struct RasterizeResult {
    QImage  image;
    QRectF  meshBoundsXZ;     // exact mesh bounds, in stud units
    // The sprite's footprint in mesh stud coords, whole studs (excludes
    // marginPx): around the bottom layer's lattice, or meshBoundsXZ padded
    // and centred. Its size
    // is the part's width x height in studs; its centre is the part's
    // origin, which imported connection points are relative to.
    QRectF  spriteStuds;
    QPointF imageOriginInStuds;  // stud coord of the image's (0, 0) pixel
    // Whole studs between the sprite's edges and its bottom layer's
    // footprint (overhangs), for the part's <SnapMargin>; zero when the
    // bottom isn't on a stud lattice.
    QMargins snapMargin;
    // Drawn less finely than asked: too much lies on top of each other
    // (RasterizeOptions::maxPainted). The size stays; edges are rougher.
    bool     coarser = false;
    bool     baseOnGrid = false;  // spriteStuds was laid out around baseLattice()
};

// The footprint of the mesh's bottom layer, in studs, when it is flat
// and whole studs (a baseplate, a plate, a brick, a straight track): the
// sprite is then laid out so these studs line up with the map grid, and
// overhangs above it only add whole studs around it. Nothing otherwise.
// The bottom layer is the lowest level of flat faces covering at least
// 5% of the model's footprint, so a small part hanging below it (a chain,
// a lamp) doesn't count.
std::optional<QRectF> baseLattice(const geom::Mesh& mesh, double studsPerLdu = 1.0 / 20.0);

RasterizeResult rasterizeMeshTopDown(const geom::Mesh& mesh,
                                      const RasterizeOptions& opt = {});

}  // namespace bld::import
