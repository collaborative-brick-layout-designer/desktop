#pragma once

// What only the HD part pictures have on top of the importer's shading
// (src/import/look/Relief.h): arrows pointing uphill on a part that climbs
// from one end to the other, and the checks that the heights can be seen.

#include "import/look/Relief.h"

#include <QImage>
#include <QString>
#include <QStringList>

namespace bld::hdrender {

using import::look::HeightMap;
using import::look::Relief;
using import::look::Uphill;
using import::look::heightsOf;
using import::look::isLight;
using import::look::kMinRiseLdu;
using import::look::reliefOf;
using import::look::shadeRelief;
using import::look::steepness;
using import::look::stepFor;

QString uphillId(Uphill way);
QString reliefId(Relief::Kind kind);

// Arrows pointing uphill, inside the part's outline and clear of its ends.
void drawArrows(QImage& picture, Uphill uphill);

// Which way the arrows on a picture point, by the shape of the arrows: the
// white shapes of `after`, without what `before` (may be null) has already.
Uphill readArrows(const QImage& after, const QImage& before, double pxPerStud);

// The same for a ramp's old .gif along x or y: its white arrows are thin and
// cut in two by the rail down the middle, so each half counts by itself.
Uphill readOldArrows(const QImage& gif, bool alongX);

// What can't be seen on the finished picture, at 32 px a stud and at the 8 of
// a zoomed-out map. `shaded` is the picture before the arrows. Empty when all
// is well.
QStringList checkRelief(const QImage& plain, const QImage& shaded, const QImage& finished, const HeightMap& heights,
                        const Relief& relief);

}  // namespace bld::hdrender
