#pragma once

#include <QColor>
#include <QImage>

#include <array>

namespace bld::hdrender {

using Lab = std::array<double, 3>;
Lab toLab(double r, double g, double b);  // from sRGB, 0..255
inline Lab toLab(QRgb c) { return toLab(qRed(c), qGreen(c), qBlue(c)); }
QRgb fromLab(const Lab& lab, int alpha);

// `image` at `size`, each pixel the mean of the pixels it covers (the sizes
// divide evenly).
QImage shrunk(const QImage& image, QSize size);

}  // namespace bld::hdrender
