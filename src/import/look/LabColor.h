#pragma once

// CIE Lab colors: a step in lightness that looks the same in every color.

#include <QColor>

#include <array>

namespace bld::import::look {

using Lab = std::array<double, 3>;
Lab toLab(double r, double g, double b);  // from sRGB, 0..255
inline Lab toLab(QRgb c) { return toLab(qRed(c), qGreen(c), qBlue(c)); }
QRgb fromLab(const Lab& lab, int alpha);

}  // namespace bld::import::look
