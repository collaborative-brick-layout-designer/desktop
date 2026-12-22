#pragma once

// Height and slope on a part's picture, worked out from its mesh.
//
// The importer's renderer draws every surface in its flat color, so a canyon
// baseplate or a ramp looks level from above. For parts that are clearly not
// level this adds: a small lightness step by height, darker slopes with a
// little light from the top left, a soft shadow at the foot of a drop, and
// arrows pointing uphill on a part that climbs from one end to the other.
//
// Parts turn on the map and the light turns with them, so the light is only
// a small share: steps, slopes and shadows look the same every way round.
// Studs, rails and plates are too low to count.

#include "geom/Mesh.h"

#include <QImage>
#include <QRectF>
#include <QString>
#include <QStringList>

#include <vector>

namespace bld::hdrender {

// Lower than this is a plate or a rail, not a height difference (a brick is 24).
inline constexpr double kMinRiseLdu = 24.0;

// The surface seen from above, one height for each pixel.
struct HeightMap {
    int width = 0, height = 0;
    double pxPerStud = 0;
    std::vector<float> top;     // LDU, up is more; kNothing where the part isn't
    std::vector<float> ground;  // the same without studs, rails and other narrow things
    std::vector<float> nx, ny;  // the surface's lean: its normal's share to the right and down the picture
    static constexpr float kNothing = -1e9F;
    bool has(size_t i) const { return top[i] > kNothing / 2; }
};
HeightMap heightsOf(const geom::Mesh& mesh, const QRectF& canvasStuds, double pxPerStud);

enum class Uphill { None, Right, Left, Up, Down };  // on the picture
QString uphillId(Uphill way);

struct Relief {
    enum class Kind { Level, Raised, Ramp };
    Kind kind = Kind::Level;
    double riseLdu = 0.0;  // level and raised: from lowest to highest; ramp: from end to end
    double baseLdu = 0.0;
    Uphill uphill = Uphill::None;
};
QString reliefId(Relief::Kind kind);

// What the mesh says: a ramp climbs steadily from one end of the picture to
// the other across most of its width; a raised part has another level or
// slope over a quarter of it or more.
Relief reliefOf(const geom::Mesh& mesh, const QRectF& canvasStuds);

// `plain` with the relief shaded in. Where the part is level at its base, the
// colors stay exactly as they were.
QImage shadeRelief(const QImage& plain, const HeightMap& heights, const Relief& relief);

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
