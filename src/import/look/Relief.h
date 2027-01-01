#pragma once

// Height and slope on a part's picture, worked out from its mesh: "Shading
// for height" in the import dialog, and the HD part pictures
// (src/app/hdrender).
//
// The importer's renderer draws every surface in its flat color, so a canyon
// baseplate or a ramp looks level from above. This adds a small lightness
// step by height, darker slopes with a little light from the top left, and a
// soft shadow at the foot of a drop.
//
// Parts turn on the map and the light turns with them, so the light is only
// a small share: steps, slopes and shadows look the same every way round.
// Studs, rails and plates are too low to count.

#include "../../geom/Mesh.h"

#include <QImage>
#include <QRectF>

#include <vector>

namespace bld::import::look {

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

struct Relief {
    enum class Kind { Level, Raised, Ramp };
    Kind kind = Kind::Level;
    double riseLdu = 0.0;  // level and raised: from lowest to highest; ramp: from end to end
    double baseLdu = 0.0;
    Uphill uphill = Uphill::None;
    // A whole set has many small levels, and roofs in colors people know: only
    // its shadows and slopes are shaded, its level parts keep their colors.
    bool steps = true;
};

// What the mesh says: a ramp climbs steadily from one end of the picture to
// the other across most of its width; a raised part has another level or
// slope over a quarter of it or more.
Relief reliefOf(const geom::Mesh& mesh, const QRectF& canvasStuds);

// `plain` with the relief shaded in. Where the part is level at its base, the
// colors stay exactly as they were.
QImage shadeRelief(const QImage& plain, const HeightMap& heights, const Relief& relief);

// The parts shadeRelief() adds up, for the HD pictures' checks: how much the
// surface leans at a pixel (0 level, 1 upright); how much lighter it's drawn
// for its height alone; and whether the picture is so light that height makes
// it darker, there being no room above.
double steepness(const HeightMap& m, size_t i);
double stepFor(double rise, bool darkenUp);
bool isLight(const QImage& picture);

}  // namespace bld::import::look
