#pragma once

// Clear outlines around studs: "Stronger stud outlines" in the import dialog,
// and the baseplates of the HD part pictures (src/app/hdrender).
//
// The importer's renderer draws a stud's edge one thin line wide, which all
// but disappears on a big plate and on a zoomed-out map, where the old
// pictures have bold rings. Here they get a wider ring, darker than the stud,
// or lighter on a dark one.

#include "Relief.h"
#include "../../geom/Mesh.h"

#include <QImage>
#include <QList>
#include <QPointF>
#include <QRectF>

namespace bld::import::look {

struct Stud {
    QPointF center;  // LDU, on the picture's x and y
    double radius = 0.0;
    double top = 0.0;
};

// The studs that can be seen from above: round, level rims the size of a
// stud, with nothing over them.
QList<Stud> studsOf(const geom::Mesh& mesh, const QRectF& canvasStuds, const HeightMap& heights);

// `plain` with a ring around each stud. With `heights`, only where nothing
// covers the ring: a model has flowers and awnings over half a stud.
QImage outlineStuds(const QImage& plain, const QList<Stud>& studs, const QRectF& canvasStuds, const HeightMap* heights = nullptr);

}  // namespace bld::import::look
