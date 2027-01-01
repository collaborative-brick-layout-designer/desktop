#include "HdRelief.h"

#include "HdLab.h"

#include <QPainter>
#include <QPainterPath>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>

namespace bld::hdrender {

namespace {

constexpr double kMapPxPerStud = 8.0;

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
    if (relief.kind == Relief::Kind::Level || !relief.steps) return out;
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
