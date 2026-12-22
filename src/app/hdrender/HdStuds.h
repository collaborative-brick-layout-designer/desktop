#pragma once

// Clear outlines around the studs of a baseplate.
//
// The importer's renderer draws a stud's edge one thin line wide, which all
// but disappears on a big plate and on a zoomed-out map, where the old
// pictures have bold rings. Plates with many studs get a wider ring here,
// darker than the stud, or lighter on a dark one.

#include "HdRelief.h"
#include "geom/Mesh.h"

#include <QImage>
#include <QList>
#include <QPointF>
#include <QRectF>

namespace bld::hdrender {

struct Stud {
    QPointF center;  // LDU, on the picture's x and y
    double radius = 0.0;
    double top = 0.0;
};

// The studs that can be seen from above: round, level rims the size of a
// stud, with nothing over them.
QList<Stud> studsOf(const geom::Mesh& mesh, const QRectF& canvasStuds, const HeightMap& heights);

// Fewer than this and it isn't a plate: a track's few studs stay as they are.
inline constexpr int kMinPlateStuds = 16;

// `plain` with a ring around each stud.
QImage outlineStuds(const QImage& plain, const QList<Stud>& studs, const QRectF& canvasStuds);

}  // namespace bld::hdrender
