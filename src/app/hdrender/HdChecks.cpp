#include "HdRender.h"

#include <QColor>
#include <QRgb>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace bld::hdrender {

namespace {

constexpr int kOpaque = 128;

QImage argb(const QImage& image) { return image.convertToFormat(QImage::Format_ARGB32); }

// `hd` at the .gif's size: each pixel the mean of the pixels it covers.
QImage atGifSize(const QImage& hd, QSize size) {
    const QImage in = argb(hd);
    QImage out(size, QImage::Format_ARGB32);
    out.fill(Qt::transparent);
    const int sx = in.width() / size.width(), sy = in.height() / size.height();
    if (sx < 1 || sy < 1) return out;
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            int a = 0, r = 0, g = 0, b = 0;
            for (int j = 0; j < sy; ++j) {
                const auto* from = reinterpret_cast<const QRgb*>(in.constScanLine(y * sy + j)) + qsizetype(x) * sx;
                for (int i = 0; i < sx; ++i) {
                    const int pa = qAlpha(from[i]);
                    a += pa;
                    r += qRed(from[i]) * pa;
                    g += qGreen(from[i]) * pa;
                    b += qBlue(from[i]) * pa;
                }
            }
            if (a > 0) row[x] = qRgba(r / a, g / a, b / a, a / (sx * sy));
        }
    }
    return out;
}

struct Shape {
    double area = 0, cx = 0, cy = 0;
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
};

Shape shapeOf(const QImage& image) {
    Shape s;
    s.x0 = image.width();
    s.y0 = image.height();
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(row[x]) < kOpaque) continue;
            s.area += 1;
            s.cx += x;
            s.cy += y;
            s.x0 = std::min(s.x0, x);
            s.x1 = std::max(s.x1, x);
            s.y0 = std::min(s.y0, y);
            s.y1 = std::max(s.y1, y);
        }
    }
    if (s.area > 0) {
        s.cx /= s.area;
        s.cy /= s.area;
    }
    return s;
}

using Lab = std::array<double, 3>;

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

// The picture as numbers: how sharply the lightness changes, and Lab's a and
// b, over the opaque pixels, and the shape itself, each around its mean.
std::vector<double> signalOf(const QImage& image) {
    constexpr int kChannels = 4;
    const size_t n = size_t(image.width()) * size_t(image.height());
    std::vector<double> v(n * kChannels, 0.0);
    std::array<double, kChannels> mean{};
    std::vector<Lab> labs;
    labs.reserve(n);
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) labs.push_back(toLab(qRed(row[x]), qGreen(row[x]), qBlue(row[x])));
    }
    const auto w = size_t(image.width());
    size_t opaque = 0, i = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x, ++i) {
            if (qAlpha(row[x]) < kOpaque) continue;
            Lab lab = labs[i];
            const bool inside = x > 0 && y > 0 && x + 1 < image.width() && y + 1 < image.height();
            lab[0] = inside ? std::hypot(labs[i + 1][0] - labs[i - 1][0], labs[i + w][0] - labs[i - w][0]) : 0.0;
            for (size_t c = 0; c < 3; ++c) {
                v[i * kChannels + c] = lab[c];
                mean[c] += lab[c];
            }
            v[i * kChannels + 3] = 100.0;
            mean[3] += 100.0;
            ++opaque;
        }
    }
    if (opaque == 0) return v;
    for (size_t c = 0; c < 3; ++c) mean[c] /= double(opaque);
    mean[3] /= double(n);
    for (size_t p = 0; p < n; ++p) {
        const bool solid = v[p * kChannels + 3] > 0;
        for (size_t c = 0; c < 3; ++c)
            if (solid) v[p * kChannels + c] -= mean[c];
        v[p * kChannels + 3] -= mean[3];
    }
    return v;
}

double correlation(const std::vector<double>& a, const std::vector<double>& b) {
    double ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        ab += a[i] * b[i];
        aa += a[i] * a[i];
        bb += b[i] * b[i];
    }
    // A plain picture has no signal, only rounding noise: nothing to compare.
    constexpr double kNoise = 1e-6;
    return aa > kNoise && bb > kNoise ? ab / std::sqrt(aa * bb) : 0.0;
}

}  // namespace

MaskCheck compareMasks(const QImage& hd, const QImage& gif) {
    MaskCheck out;
    const QImage a = atGifSize(hd, gif.size()), b = argb(gif);
    const Shape sa = shapeOf(a), sb = shapeOf(b);
    if (sa.area == 0 || sb.area == 0) {
        out.boxOffPx = out.centroidOffPx = std::max(gif.width(), gif.height());
        return out;
    }
    double both = 0;
    for (int y = 0; y < b.height(); ++y) {
        const auto* ra = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* rb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < b.width(); ++x)
            if (qAlpha(ra[x]) >= kOpaque && qAlpha(rb[x]) >= kOpaque) both += 1;
    }
    out.iou = both / (sa.area + sb.area - both);
    out.boxOffPx = std::max({ std::abs(sa.x0 - sb.x0), std::abs(sa.x1 - sb.x1), std::abs(sa.y0 - sb.y0),
                              std::abs(sa.y1 - sb.y1) });
    out.centroidOffPx = std::hypot(sa.cx - sb.cx, sa.cy - sb.cy);
    return out;
}

double distanceToOpaque(const QImage& picture, double pxPerStud, QPointF studs) {
    const QImage image = argb(picture);
    const double px = studs.x() * pxPerStud + image.width() / 2.0;
    const double py = studs.y() * pxPerStud + image.height() / 2.0;
    double best = std::numeric_limits<double>::max();
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        // To the nearest edge of the pixel, not its middle.
        const double dy = std::max({ 0.0, y - py, py - (y + 1) });
        if (dy >= best) continue;
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(row[x]) < kOpaque) continue;
            best = std::min(best, std::hypot(std::max({ 0.0, x - px, px - (x + 1) }), dy));
        }
    }
    return best < std::numeric_limits<double>::max() ? best / pxPerStud : best;
}

double meanColorDifference(const QImage& hd, const QImage& gif) {
    const QImage a = atGifSize(hd, gif.size()), b = argb(gif);
    std::array<double, 3> ca{}, cb{};
    double n = 0;
    for (int y = 0; y < b.height(); ++y) {
        const auto* ra = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* rb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < b.width(); ++x) {
            if (qAlpha(ra[x]) < kOpaque || qAlpha(rb[x]) < kOpaque) continue;
            ca[0] += qRed(ra[x]);
            ca[1] += qGreen(ra[x]);
            ca[2] += qBlue(ra[x]);
            cb[0] += qRed(rb[x]);
            cb[1] += qGreen(rb[x]);
            cb[2] += qBlue(rb[x]);
            n += 1;
        }
    }
    if (n == 0) return 100.0;
    const Lab la = toLab(ca[0] / n, ca[1] / n, ca[2] / n), lb = toLab(cb[0] / n, cb[1] / n, cb[2] / n);
    return std::hypot(la[0] - lb[0], la[1] - lb[1], la[2] - lb[2]);
}

OrientationCheck compareOrientation(const QImage& hd, const QImage& gif) {
    struct Way {
        const char* how;
        QTransform turn;
        bool square;  // swaps width and height
    };
    const QTransform mirror(-1, 0, 0, 1, 0, 0);
    const Way ways[] = {
        { "turned 180 degrees", QTransform().rotate(180), false },
        { "mirrored left to right", mirror, false },
        { "mirrored top to bottom", QTransform(1, 0, 0, -1, 0, 0), false },
        { "turned 90 degrees", QTransform().rotate(90), true },
        { "turned 270 degrees", QTransform().rotate(270), true },
        { "mirrored and turned 90 degrees", mirror * QTransform().rotate(90), true },
        { "mirrored and turned 270 degrees", mirror * QTransform().rotate(270), true },
    };
    const QImage small = atGifSize(hd, gif.size());
    const std::vector<double> want = signalOf(argb(gif));
    OrientationCheck out;
    out.asIs = correlation(signalOf(small), want);
    out.turned = -1.0;
    for (const Way& w : ways) {
        if (w.square && small.width() != small.height()) continue;
        const double c = correlation(signalOf(argb(small.transformed(w.turn))), want);
        if (c > out.turned) {
            out.turned = c;
            out.turnedHow = QLatin1String(w.how);
        }
    }
    return out;
}

}  // namespace bld::hdrender
