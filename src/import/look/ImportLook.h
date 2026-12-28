#pragma once

// What the import dialog can add to an imported model's picture. Only the
// colors change: the picture keeps its size and its see-through parts, so
// the part's footprint, connection points and pick shape stay the same.

#include "../../geom/Mesh.h"

#include <QImage>
#include <QRectF>

namespace bld::import {

struct ImportLook {
    bool studOutlines = false;   // a clear ring around every stud
    bool heightShading = false;  // darker slopes, soft shadows, a little lighter when higher
    bool any() const { return studOutlines || heightShading; }
    bool operator==(const ImportLook&) const = default;
};

// Shading keeps some twenty bytes a pixel, so not for a model bigger than
// 200 x 200 studs at the 32 px/stud of an import.
bool canShadeHeights(QSize picture);

// `plain` (the rasterizer's picture of `mesh`, covering `canvasStuds`) with
// that look. Heights are left out when canShadeHeights() says no.
QImage withLook(const QImage& plain, const geom::Mesh& mesh, const QRectF& canvasStuds, const ImportLook& look);

}  // namespace bld::import
