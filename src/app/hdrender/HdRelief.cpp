#include "HdRelief.h"

#include "HdLab.h"

#include <QPainter>
#include <QPainterPath>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace bld::hdrender {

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

double steepness(const HeightMap& m, size_t i) { return std::hypot(double(m.nx[i]), double(m.ny[i])); }

// How much lighter a surface is drawn for its height alone.
double stepFor(double rise, bool darkenUp) {
    constexpr double kPerBrick = 2.0, kMost = 10.0;
    if (std::abs(rise) <= kMinRiseLdu / 3) return 0.0;
    const double step = std::clamp(rise / 24.0 * kPerBrick, -kMost, kMost);
    return darkenUp ? -step : step;
}

// The lightness the part mostly has: a very light one gets darker as it
// rises, there being no room above.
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

struct Blob {
    std::vector<QPoint> px;
};

// The connected groups of pixels `in` says yes to, at least `least` big.
template <typename In>
std::vector<Blob> blobs(int w, int h, size_t least, In in) {
    std::vector<char> seen(size_t(w) * size_t(h), 0);
    std::vector<Blob> out;
    for (int y0 = 0; y0 < h; ++y0)
        for (int x0 = 0; x0 < w; ++x0) {
            if (seen[size_t(y0) * size_t(w) + size_t(x0)] || !in(x0, y0)) continue;
            Blob b;
            b.px.emplace_back(x0, y0);
            seen[size_t(y0) * size_t(w) + size_t(x0)] = 1;
            for (size_t i = 0; i < b.px.size(); ++i) {
                const QPoint p = b.px[i];
                for (const QPoint d : { QPoint(1, 0), QPoint(-1, 0), QPoint(0, 1), QPoint(0, -1), QPoint(1, 1), QPoint(-1, 1), QPoint(1, -1), QPoint(-1, -1) }) {
                    const QPoint q = p + d;
                    if (q.x() < 0 || q.y() < 0 || q.x() >= w || q.y() >= h) continue;
                    char& s = seen[size_t(q.y()) * size_t(w) + size_t(q.x())];
                    if (s || !in(q.x(), q.y())) continue;
                    s = 1;
                    b.px.push_back(q);
                }
            }
            if (b.px.size() >= least) out.push_back(std::move(b));
        }
    return out;
}

Uphill opposite(Uphill w) {
    switch (w) {
        case Uphill::Right: return Uphill::Left;
        case Uphill::Left: return Uphill::Right;
        case Uphill::Up: return Uphill::Down;
        case Uphill::Down: return Uphill::Up;
        case Uphill::None: break;
    }
    return Uphill::None;
}

}  // namespace

QString uphillId(Uphill way) {
    switch (way) {
        case Uphill::Right: return QStringLiteral("right");
        case Uphill::Left: return QStringLiteral("left");
        case Uphill::Up: return QStringLiteral("up");
        case Uphill::Down: return QStringLiteral("down");
        case Uphill::None: break;
    }
    return QStringLiteral("none");
}

QString reliefId(Relief::Kind kind) {
    switch (kind) {
        case Relief::Kind::Raised: return QStringLiteral("raised");
        case Relief::Kind::Ramp: return QStringLiteral("ramp");
        case Relief::Kind::Level: break;
    }
    return QStringLiteral("level");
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
            double change = stepFor(double(m.ground[i]) - relief.baseLdu, darkenUp) - double(shadow[i]);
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

void drawArrows(QImage& picture, Uphill uphill) {
    if (uphill == Uphill::None) return;
    constexpr double kPx = 32.0;
    // Where the part is.
    QRect box;
    for (int y = 0; y < picture.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(picture.constScanLine(y));
        for (int x = 0; x < picture.width(); ++x)
            if (qAlpha(row[x]) >= 128) box |= QRect(x, y, 1, 1);
    }
    const bool alongX = uphill == Uphill::Right || uphill == Uphill::Left;
    const double length = (alongX ? box.width() : box.height()) / kPx, width = (alongX ? box.height() : box.width()) / kPx;

    // Three chevrons in a row, all pointing right around the origin.
    const double half = std::clamp(width * 0.24, 0.6, 1.4);
    const double depth = half * 0.7, apart = half * 1.15;
    QPainterPath arrow;
    for (int i = -1; i <= 1; ++i) {
        arrow.moveTo(i * apart - depth / 2, -half);
        arrow.lineTo(i * apart + depth / 2, 0);
        arrow.lineTo(i * apart - depth / 2, half);
    }
    const double angle = uphill == Uphill::Right ? 0 : uphill == Uphill::Down ? 90 : uphill == Uphill::Left ? 180 : 270;

    QPainter p(&picture);
    p.setRenderHint(QPainter::Antialiasing);
    const double white = half * 0.36;
    // A long part has more of them, a wide one a row on each side: the middle
    // of a road is where its line is.
    constexpr double kEvery = 14.0, kWide = 8.0;
    const int along = std::max(1, int(length / kEvery));
    const std::vector<double> rows = width >= kWide ? std::vector<double>{ -width / 5, width / 5 } : std::vector<double>{ 0.0 };
    for (int a = 0; a < along; ++a)
        for (const double r : rows) {
            const double u = ((a + 0.5) / along - 0.5) * length;
            const QPointF mid = QRectF(box).center() / kPx + (alongX ? QPointF(u, r) : QPointF(r, u));
            p.setTransform(QTransform().scale(kPx, kPx).translate(mid.x(), mid.y()).rotate(angle));
            p.setPen(QPen(QColor(20, 24, 28), white * 2.0, Qt::SolidLine, Qt::RoundCap, Qt::MiterJoin));
            p.drawPath(arrow);
            p.setPen(QPen(Qt::white, white, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
            p.drawPath(arrow);
        }
}

Uphill readArrows(const QImage& after, const QImage& before, double pxPerStud) {
    const QImage a = after.convertToFormat(QImage::Format_ARGB32), b = before.convertToFormat(QImage::Format_ARGB32);
    constexpr double kWhite = 82.0;
    constexpr double kLighter = 8.0;  // than before: a light gray part is nearly white itself
    const auto white = [&](int x, int y) {
        const auto lightness = [&](const QImage& image) {
            const QRgb c = reinterpret_cast<const QRgb*>(image.constScanLine(y))[x];
            return qAlpha(c) >= 128 ? toLab(c)[0] : 0.0;
        };
        const double now = lightness(a);
        return now >= kWhite && (b.isNull() || a.size() != b.size() || now - lightness(b) >= kLighter);
    };
    std::array<int, 5> votes{};
    int shapes = 0;
    // An arrow of 1 stud across drawn a quarter of a stud thick.
    const auto least = size_t(std::max(5.0, 0.12 * pxPerStud * pxPerStud));
    for (const Blob& blob : blobs(a.width(), a.height(), least, white)) {
        double cx = 0, cy = 0;
        for (const QPoint p : blob.px) {
            cx += p.x();
            cy += p.y();
        }
        const auto n = double(blob.px.size());
        cx /= n;
        cy /= n;
        // How the shape's place along one axis goes with how far it is from
        // the middle of the other: the point of a > is at its middle.
        const auto lean = [&](bool alongX) {
            double mu = 0, mv = 0, uv = 0, uu = 0, vv = 0;
            for (const QPoint p : blob.px) {
                mu += alongX ? p.x() - cx : p.y() - cy;
                mv += std::abs(alongX ? p.y() - cy : p.x() - cx);
            }
            mu /= n;
            mv /= n;
            for (const QPoint p : blob.px) {
                const double u = (alongX ? p.x() - cx : p.y() - cy) - mu, v = std::abs(alongX ? p.y() - cy : p.x() - cx) - mv;
                uv += u * v;
                uu += u * u;
                vv += v * v;
            }
            return uu > 0 && vv > 0 ? uv / std::sqrt(uu * vv) : 0.0;
        };
        ++shapes;
        const double x = lean(true), y = lean(false);
        constexpr double kClear = 0.6;
        if (std::max(std::abs(x), std::abs(y)) < kClear) continue;
        const Uphill way = std::abs(x) > std::abs(y) ? (x < 0 ? Uphill::Right : Uphill::Left) : (y < 0 ? Uphill::Down : Uphill::Up);
        ++votes[size_t(way)];
    }
    for (const Uphill way : { Uphill::Right, Uphill::Left, Uphill::Up, Uphill::Down })
        if (votes[size_t(way)] >= 3 && votes[size_t(way)] * 3 >= shapes * 2 && votes[size_t(opposite(way))] == 0) return way;
    // On a white part the arrows are white where it was white before.
    return b.isNull() ? Uphill::None : readArrows(after, QImage(), pxPerStud);
}

Uphill readOldArrows(const QImage& gif, bool alongX) {
    const QImage image = gif.convertToFormat(QImage::Format_ARGB32);
    const auto white = [&](int x, int y) {
        constexpr double kWhite = 88.0;
        const QRgb c = reinterpret_cast<const QRgb*>(image.constScanLine(y))[x];
        return qAlpha(c) >= 128 && toLab(c)[0] >= kWhite;
    };
    const double middle = (alongX ? image.height() : image.width()) / 2.0 - 0.5;
    int with = 0, against = 0;
    for (const Blob& blob : blobs(image.width(), image.height(), 5, white)) {
        double mu = 0, mv = 0, uv = 0, uu = 0, vv = 0;
        const auto n = double(blob.px.size());
        const auto place = [&](QPoint p) { return QPointF(alongX ? p.x() : p.y(), std::abs((alongX ? p.y() : p.x()) - middle)); };
        for (const QPoint p : blob.px) {
            mu += place(p).x() / n;
            mv += place(p).y() / n;
        }
        for (const QPoint p : blob.px) {
            const double u = place(p).x() - mu, v = place(p).y() - mv;
            uv += u * v;
            uu += u * u;
            vv += v * v;
        }
        constexpr double kClear = 0.6;
        const double lean = uu > 0 && vv > 0 ? uv / std::sqrt(uu * vv) : 0.0;
        if (lean < -kClear) ++with;
        if (lean > kClear) ++against;
    }
    if (with >= 4 && against == 0) return alongX ? Uphill::Right : Uphill::Down;
    if (against >= 4 && with == 0) return alongX ? Uphill::Left : Uphill::Up;
    return Uphill::None;
}

QStringList checkRelief(const QImage& plain, const QImage& shaded, const QImage& finished, const HeightMap& heights, const Relief& relief) {
    QStringList out;
    if (relief.kind == Relief::Kind::Level) return out;
    if (relief.kind == Relief::Kind::Ramp) {
        for (const double px : { 32.0, kMapPxPerStud }) {
            const QSize size = px < 32.0 ? plain.size() / 4 : plain.size();
            const Uphill seen = readArrows(shrunk(finished, size), shrunk(shaded, size), px);
            if (seen == relief.uphill) continue;
            out << (seen == Uphill::None ? QStringLiteral("ramp: no arrow can be read at %1 px/stud").arg(px)
                                         : QStringLiteral("ramp: the arrow points %1 at %2 px/stud, uphill is %3").arg(uphillId(seen)).arg(px).arg(uphillId(relief.uphill)));
        }
        return out;
    }

    // What the shading changed, so prints don't come into it.
    const bool darkenUp = isLight(plain.convertToFormat(QImage::Format_ARGB32));
    constexpr double kSeen = 2.5, kEdgeSeen = 5.0, kSlope = 0.5;
    for (const double px : { 32.0, kMapPxPerStud }) {
        const int step = qRound(32.0 / px);
        const QSize size = plain.size() / step;
        const QImage a = shrunk(plain, size), b = shrunk(shaded, size);
        const int w = size.width(), h = size.height();
        const auto place = [&](int x, int y) { return size_t(y * step + step / 2) * size_t(heights.width) + size_t(x * step + step / 2); };
        const auto change = [&](int x, int y) {
            return toLab(reinterpret_cast<const QRgb*>(b.constScanLine(y))[x])[0] - toLab(reinterpret_cast<const QRgb*>(a.constScanLine(y))[x])[0];
        };
        const auto rise = [&](size_t i) { return double(heights.ground[i]) - relief.baseLdu; };
        const auto level = [&](int x, int y) {
            const size_t i = place(x, y);
            return heights.has(i) && steepness(heights, i) < 0.08 && std::abs(rise(i)) >= kMinRiseLdu;
        };
        const auto slope = [&](int x, int y) {
            const size_t i = place(x, y);
            return heights.has(i) && steepness(heights, i) >= kSlope;
        };
        int levels = 0, slopes = 0;
        for (const Blob& blob : blobs(w, h, size_t(4 * px * px), level)) {
            double sum = 0, edge = 0;
            size_t edges = 0;
            for (const QPoint p : blob.px) {
                sum += change(p.x(), p.y());
                // Just outside: the shadow at its foot.
                for (const QPoint d : { QPoint(1, 0), QPoint(-1, 0), QPoint(0, 1), QPoint(0, -1) }) {
                    const QPoint q = p + d;
                    if (q.x() < 0 || q.y() < 0 || q.x() >= w || q.y() >= h || level(q.x(), q.y()) || !heights.has(place(q.x(), q.y()))) continue;
                    edge += change(q.x(), q.y());
                    ++edges;
                }
            }
            const bool seen = std::abs(sum / double(blob.px.size())) >= kSeen || (edges > 0 && std::abs(edge / double(edges)) >= kEdgeSeen);
            if (!seen) ++levels;
        }
        for (const Blob& blob : blobs(w, h, size_t(1 * px * px), slope)) {
            double sum = 0;
            for (const QPoint p : blob.px) sum += change(p.x(), p.y()) - stepFor(rise(place(p.x(), p.y())), darkenUp);
            if (std::abs(sum / double(blob.px.size())) < kSeen) ++slopes;
        }
        if (levels > 0) out << QStringLiteral("heights: %1 level(s) can't be told from the base at %2 px/stud").arg(levels).arg(px);
        if (slopes > 0) out << QStringLiteral("heights: %1 slope(s) can't be told from flat ground at %2 px/stud").arg(slopes).arg(px);
    }
    return out;
}

}  // namespace bld::hdrender
