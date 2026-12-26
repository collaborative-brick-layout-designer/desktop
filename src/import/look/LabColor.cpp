#include "LabColor.h"

#include <algorithm>
#include <cmath>

namespace bld::import::look {

Lab toLab(double r, double g, double b) {
    const auto linear = [](double c) {
        c /= 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double lr = linear(r), lg = linear(g), lb = linear(b);
    const auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
    const double x = f((0.4124564 * lr + 0.3575761 * lg + 0.1804375 * lb) / 0.95047);
    const double y = f(0.2126729 * lr + 0.7151522 * lg + 0.0721750 * lb);
    const double z = f((0.0193339 * lr + 0.1191920 * lg + 0.9503041 * lb) / 1.08883);
    return { 116.0 * y - 16.0, 500.0 * (x - y), 200.0 * (y - z) };
}

QRgb fromLab(const Lab& lab, int alpha) {
    const double fy = (lab[0] + 16.0) / 116.0, fx = fy + lab[1] / 500.0, fz = fy - lab[2] / 200.0;
    const auto back = [](double t) { return t > 6.0 / 29.0 ? t * t * t : (116.0 * t - 16.0) * 27.0 / 24389.0; };
    const double x = back(fx) * 0.95047, y = back(fy), z = back(fz) * 1.08883;
    const auto channel = [](double c) {
        c = std::clamp(c, 0.0, 1.0);
        c = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
        return int(std::lround(c * 255.0));
    };
    return qRgba(channel(3.2404542 * x - 1.5371385 * y - 0.4985314 * z), channel(-0.9692660 * x + 1.8760108 * y + 0.0415560 * z),
                 channel(0.0556434 * x - 0.2040259 * y + 1.0572252 * z), alpha);
}

}  // namespace bld::import::look
