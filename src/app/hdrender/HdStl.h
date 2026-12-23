#pragma once

// STL models for bld-hd-render: parts LDraw doesn't have, from the files
// their maker sells for 3D printing. An STL is bare triangles in millimeters
// with z up; colors come from the overrides, and outlines from the shape.
// The files are somebody's download, so sizes and numbers are bounded.

#include "geom/Mesh.h"

#include <QByteArray>
#include <QColor>
#include <QString>

#include <optional>

namespace bld::hdrender {

inline constexpr double kLduPerMm = 2.5;  // a stud is 8 mm and 20 LDU
inline constexpr qint64 kMaxStlTriangles = 1'000'000;
inline constexpr double kMaxStlMm = 2000.0;  // any side of the model

struct StlLook {
    QColor color;
    QColor rails{};     // the faces on top, if valid: railheads
    QColor lines{ Qt::black };
    double roll = 0.0;  // degrees it is turned about its x axis first: +y goes up
    double tilt = 0.0;  // degrees: then the +x end is raised by this
};

// A binary STL as a mesh in raw LDraw coordinates, as LDrawMeshLoader gives
// parts, so it is placed the same way: x stays, y points down with the lowest
// point at 0, z is the model's y; the middle of its box is at the origin.
// Its outlines are the sharp creases and the open borders, but for steps too
// low to see, such as a part number on its side. Nothing, with the
// reason in *error, when the file isn't a sound STL.
std::optional<geom::Mesh> meshFromStl(const QByteArray& bytes, const StlLook& look, QString* error = nullptr);

// `name` in `folder`, or empty when it isn't a plain file in there.
QString stlFile(const QString& folder, const QString& name);

}  // namespace bld::hdrender
