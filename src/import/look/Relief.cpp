#include "Relief.h"

#include "LabColor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace bld::import::look {

namespace {

constexpr double kLduPerStud = 20.0;
constexpr double kMapPxPerStud = 8.0;

// The lowest (or highest) value within `reach` pixels each way, over the
// pixels that have one.
template <typename Better>
std::vector<float> spread(const std::vector<float>& in, int w, int h, int reach, Better better) {
    const auto pass = [&](const std::vector<float>& from, bool alongX) {
        std::vector<float> to(from.size(), HeightMap::kNothing);
        const int n = alongX ? w : h, lines = alongX ? h : w;
        const auto at = [&](int line, int i) { return alongX ? size_t(line) * size_t(w) + size_t(i) : size_t(i) * size_t(w) + size_t(line); };
        std::vector<int> queue(size_t(n), 0);  // places still in reach, best first
        for (int line = 0; line < lines; ++line) {
            size_t first = 0, last = 0;
            int next = 0;
            for (int i = 0; i < n; ++i) {
                for (; next < n && next <= i + reach; ++next) {
                    const float v = from[at(line, next)];
                    if (v < HeightMap::kNothing / 2) continue;
                    while (last > first && !better(from[at(line, queue[last - 1])], v)) --last;
                    queue[last++] = next;
                }
                while (first < last && queue[first] < i - reach) ++first;
                if (first < last) to[at(line, i)] = from[at(line, queue[first])];
            }
        }
        return to;
    };
    return pass(pass(in, true), false);
}
std::vector<float> lowest(const std::vector<float>& in, int w, int h, int reach) {
    return spread(in, w, h, reach, [](float a, float b) { return a < b; });
}
std::vector<float> highest(const std::vector<float>& in, int w, int h, int reach) {
    return spread(in, w, h, reach, [](float a, float b) { return a > b; });
}

double median(std::vector<float>& v) {
    if (v.empty()) return HeightMap::kNothing;
    const auto mid = v.begin() + std::ptrdiff_t(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return double(*mid);
}

// A ramp along the picture's x (or y): the rise from its start to its end,
// signed, or nothing.
std::optional<double> climb(const HeightMap& m, bool alongX) {
    const int n = alongX ? m.width : m.height, across = alongX ? m.height : m.width;
    const auto at = [&](int i, int j) { return alongX ? size_t(j) * size_t(m.width) + size_t(i) : size_t(i) * size_t(m.width) + size_t(j); };
    int first = n, last = -1;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < across; ++j)
            if (m.has(at(i, j))) {
                first = std::min(first, i);
                last = std::max(last, i);
                break;
            }
    constexpr int kSteps = 8;
    if (last - first < 4 * kSteps) return std::nullopt;
    std::array<double, kSteps> step{};
    std::array<std::vector<float>, kSteps> in;
    for (int i = first; i <= last; ++i) {
        const auto s = size_t((i - first) * kSteps / (last - first + 1));
        for (int j = 0; j < across; ++j)
            if (m.has(at(i, j))) in[s].push_back(m.ground[at(i, j)]);
    }
    for (size_t s = 0; s < kSteps; ++s) step[s] = median(in[s]);
    const double rise = step[kSteps - 1] - step[0];
    // From middle to middle of the outer steps: 7/8 of the way.
    const double whole = rise * kSteps / (kSteps - 1);
    if (std::abs(whole) < kMinRiseLdu) return std::nullopt;
    // Steadily: never back down, and not all at once (a signal or a box at
    // one side of a level track).
    for (size_t s = 1; s < kSteps; ++s) {
        const double up = (step[s] - step[s - 1]) * (rise > 0 ? 1 : -1) / std::abs(rise);
        if (up < -0.1 || up > 0.5) return std::nullopt;
    }
    // Most of each step is that high: not a hill beside a plain.
    for (size_t s = 0; s < kSteps; ++s) {
        size_t near = 0;
        for (const float v : in[s])
            if (std::abs(double(v) - step[s]) <= 0.3 * std::abs(rise)) ++near;
        constexpr double kShare = 0.6;
        if (double(near) < kShare * double(in[s].size())) return std::nullopt;
    }
    return whole;
}

}  // namespace

double steepness(const HeightMap& m, size_t i) { return std::hypot(double(m.nx[i]), double(m.ny[i])); }

double stepFor(double rise, bool darkenUp) {
    constexpr double kPerBrick = 2.0, kMost = 10.0;
    if (std::abs(rise) <= kMinRiseLdu / 3) return 0.0;
    const double step = std::clamp(rise / 24.0 * kPerBrick, -kMost, kMost);
    return darkenUp ? -step : step;
}

bool isLight(const QImage& picture) {
    double sum = 0, n = 0;
    for (int y = 0; y < picture.height(); y += 4) {
        const auto* row = reinterpret_cast<const QRgb*>(picture.constScanLine(y));
        for (int x = 0; x < picture.width(); x += 4) {
            if (qAlpha(row[x]) < 128) continue;
            sum += toLab(row[x])[0];
            n += 1;
        }
    }
    constexpr double kLight = 80.0;
    return n > 0 && sum / n > kLight;
}

HeightMap heightsOf(const geom::Mesh& mesh, const QRectF& canvas, double pxPerStud) {
    HeightMap m;
    m.width = qRound(canvas.width() * pxPerStud);
    m.height = qRound(canvas.height() * pxPerStud);
    m.pxPerStud = pxPerStud;
    const size_t n = size_t(m.width) * size_t(m.height);
    m.top.assign(n, HeightMap::kNothing);
    m.nx.assign(n, 0.0F);
    m.ny.assign(n, 0.0F);
    const double k = pxPerStud / kLduPerStud;
    for (const geom::Triangle& t : mesh.tris) {
        std::array<double, 3> px{}, py{};
        for (size_t i = 0; i < 3; ++i) {
            px[i] = t.v[i].x * k - canvas.left() * pxPerStud;
            py[i] = t.v[i].z * k - canvas.top() * pxPerStud;
        }
        const double ax = px[1] - px[0], ay = py[1] - py[0], bx = px[2] - px[0], by = py[2] - py[0];
        const double area = ax * by - ay * bx;
        if (std::abs(area) < 1e-9) continue;
        const double h0 = t.v[0].y, h1 = t.v[1].y - h0, h2 = t.v[2].y - h0;
        // How much it rises for each LDU right and down; its normal leans the other way.
        const double gx = (h1 * by - h2 * ay) / area * k, gy = (h2 * ax - h1 * bx) / area * k;
        const double length = std::sqrt(gx * gx + gy * gy + 1.0);
        const auto [xLo, xHi] = std::minmax({ px[0], px[1], px[2] });
        const auto [yLo, yHi] = std::minmax({ py[0], py[1], py[2] });
        const int x0 = std::max(0, int(std::floor(xLo))), x1 = std::min(m.width - 1, int(std::ceil(xHi)));
        const int y0 = std::max(0, int(std::floor(yLo))), y1 = std::min(m.height - 1, int(std::ceil(yHi)));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double dx = x + 0.5 - px[0], dy = y + 0.5 - py[0];
                const double u = (dx * by - dy * bx) / area, v = (dy * ax - dx * ay) / area;
                if (u < -1e-7 || v < -1e-7 || u + v > 1 + 1e-7) continue;
                const size_t i = size_t(y) * size_t(m.width) + size_t(x);
                const auto height = float(h0 + u * h1 + v * h2);
                if (height <= m.top[i]) continue;
                m.top[i] = height;
                m.nx[i] = float(-gx / length);
                m.ny[i] = float(-gy / length);
            }
    }
    // A stud is 0.6 stud wide: what is narrower than 0.75 is not ground.
    const int reach = std::max(1, qRound(0.375 * pxPerStud));
    m.ground = highest(lowest(m.top, m.width, m.height, reach), m.width, m.height, reach);
    for (size_t i = 0; i < n; ++i)
        if (!m.has(i)) m.ground[i] = HeightMap::kNothing;
    return m;
}

Relief reliefOf(const geom::Mesh& mesh, const QRectF& canvas) {
    Relief r;
    const HeightMap m = heightsOf(mesh, canvas, kMapPxPerStud);
    std::vector<float> all;
    for (size_t i = 0; i < m.top.size(); ++i)
        if (m.has(i)) all.push_back(m.ground[i]);
    if (all.empty()) return r;
    std::sort(all.begin(), all.end());
    const auto share = [&](double s) { return double(all[size_t(s * double(all.size() - 1))]); };

    const auto x = climb(m, true), y = climb(m, false);
    if (x || y) {
        const bool alongX = x && (!y || std::abs(*x) >= std::abs(*y));
        const double rise = alongX ? x.value_or(0.0) : y.value_or(0.0);
        r.kind = Relief::Kind::Ramp;
        r.riseLdu = std::abs(rise);
        r.baseLdu = share(0.02);
        r.uphill = alongX ? (rise > 0 ? Uphill::Right : Uphill::Left) : (rise > 0 ? Uphill::Down : Uphill::Up);
        return r;
    }

    // The base: the lowest height a good share of the part has.
    constexpr double kBase = 0.15, kBand = 4.0;
    r.baseLdu = share(0.02);
    for (size_t i = 0, j = 0; i < all.size(); ++i) {
        while (j < all.size() && double(all[j]) <= double(all[i]) + kBand) ++j;
        if (double(j - i) >= kBase * double(all.size())) {
            r.baseLdu = double(all[i]);
            break;
        }
    }
    r.riseLdu = share(0.98) - std::min(r.baseLdu, share(0.02));
    constexpr double kRaised = 0.25;
    const auto off = std::count_if(all.begin(), all.end(), [&](float h) { return std::abs(double(h) - r.baseLdu) >= kMinRiseLdu; });
    if (double(off) < kRaised * double(all.size())) return r;
    r.kind = Relief::Kind::Raised;
    return r;
}

QImage shadeRelief(const QImage& plain, const HeightMap& m, const Relief& relief) {
    QImage out = plain.convertToFormat(QImage::Format_ARGB32);
    if (relief.kind == Relief::Kind::Level) return out;
    const bool darkenUp = isLight(out);

    // The soft shadow at the foot of a drop: how much higher it gets within a
    // few distances, beyond what a slope does.
    struct Ring {
        double studs;
        double strength;
    };
    constexpr std::array<Ring, 4> kRings{ { { 0.1, 9.0 }, { 0.2, 7.0 }, { 0.32, 5.0 }, { 0.45, 4.0 } } };
    std::vector<float> shadow(m.top.size(), 0.0F);
    for (const Ring& ring : kRings) {
        const std::vector<float> up = highest(m.ground, m.width, m.height, std::max(1, qRound(ring.studs * m.pxPerStud)));
        for (size_t i = 0; i < shadow.size(); ++i) {
            if (!m.has(i)) continue;
            const double drop = double(up[i]) - double(m.ground[i]) - 2.0 * ring.studs * kLduPerStud;
            shadow[i] += float(ring.strength * std::clamp((drop - 8.0) / 32.0, 0.0, 1.0));
        }
    }

    for (int y = 0; y < out.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < out.width(); ++x) {
            const size_t i = size_t(y) * size_t(m.width) + size_t(x);
            if (qAlpha(row[x]) == 0 || !m.has(i)) continue;
            double change = (relief.steps ? stepFor(double(m.ground[i]) - relief.baseLdu, darkenUp) : 0.0) - double(shadow[i]);
            const double steep = steepness(m, i);
            constexpr double kSteep = 0.08;  // 5 degrees
            if (steep > kSteep) {
                // Mostly by how steep it is, whichever way it faces; a little by
                // whether it faces the light at the top left.
                constexpr double kDark = 12.0, kLight = 5.0;
                change += kLight * (-double(m.nx[i]) - double(m.ny[i])) / std::sqrt(2.0) - kDark * steep;
            }
            if (std::abs(change) < 0.05) continue;
            Lab lab = toLab(row[x]);
            lab[0] = std::clamp(lab[0] + change, 0.0, 100.0);
            row[x] = fromLab(lab, qAlpha(row[x]));
        }
    }
    return out;
}

}  // namespace bld::import::look
