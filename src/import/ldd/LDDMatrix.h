#pragma once

#include <array>
#include <cmath>

namespace bld::import {

using Mat3 = std::array<double, 9>;  // row-major, column-vector convention

inline Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) r[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
    return r;
}

// Right-handed rotation about (x, y, z) by `radians` (Rodrigues).
inline Mat3 axisAngle(double x, double y, double z, double radians) {
    const double len = std::sqrt(x * x + y * y + z * z);
    if (len == 0.0 || radians == 0.0) return { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    x /= len; y /= len; z /= len;
    const double c = std::cos(radians), s = std::sin(radians), ic = 1.0 - c;
    Mat3 m{ x * x * ic + c,     x * y * ic - z * s, x * z * ic + y * s,
            y * x * ic + z * s, y * y * ic + c,     y * z * ic - x * s,
            x * z * ic - y * s, y * z * ic + x * s, z * z * ic + c };
    // The files' angles are rounded; snap the noise so quarter turns come
    // out as exact 0 / ±1 like LDraw files expect.
    for (double& v : m) {
        if (std::abs(v) < 1e-6) v = 0.0;
        else if (std::abs(std::abs(v) - 1.0) < 1e-6) v = std::copysign(1.0, v);
    }
    return m;
}

}  // namespace bld::import
