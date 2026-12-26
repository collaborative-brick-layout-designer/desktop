#include "ImportLook.h"

#include "Relief.h"
#include "StudOutlines.h"

namespace bld::import {

namespace {

constexpr qint64 kMaxShadedPixels = qint64(200) * 32 * 200 * 32;
constexpr double kMapPxPerStud = 8.0;

// A ring around a stud at the very edge, or over a window, must not make the
// picture less see-through: each pixel gets the alpha it had.
void keepAlpha(QImage& picture, const QImage& plain) {
    for (int y = 0; y < picture.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(picture.scanLine(y));
        const auto* was = reinterpret_cast<const QRgb*>(plain.constScanLine(y));
        for (int x = 0; x < picture.width(); ++x) {
            const int now = qAlpha(row[x]), before = qAlpha(was[x]);
            if (now == before) continue;
            // Premultiplied: the color goes with the alpha.
            const auto part = [&](int c) { return now > 0 ? (c * before + now / 2) / now : 0; };
            row[x] = qRgba(part(qRed(row[x])), part(qGreen(row[x])), part(qBlue(row[x])), before);
        }
    }
}

}  // namespace

bool canShadeHeights(QSize picture) { return qint64(picture.width()) * picture.height() <= kMaxShadedPixels; }

QImage withLook(const QImage& plain, const geom::Mesh& mesh, const QRectF& canvas, const ImportLook& look) {
    if (plain.isNull() || !look.any() || canvas.isEmpty()) return plain;
    const bool shade = look.heightShading && canShadeHeights(plain.size());
    if (!shade && !look.studOutlines) return plain;
    const double pxPerStud = double(plain.width()) / canvas.width();
    // A very big picture's studs are found on a coarser map of the heights.
    const bool fine = canShadeHeights(plain.size());
    const look::HeightMap heights = look::heightsOf(mesh, canvas, fine ? pxPerStud : kMapPxPerStud);

    const QImage base = plain.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QImage out = base;
    if (look.studOutlines) out = look::outlineStuds(out, look::studsOf(mesh, canvas, heights), canvas, fine ? &heights : nullptr);
    if (shade) {
        // Asked for, so any difference in height counts, not only a big one's.
        look::Relief relief = look::reliefOf(mesh, canvas);
        if (relief.kind == look::Relief::Kind::Level) relief.kind = look::Relief::Kind::Raised;
        out = look::shadeRelief(out, heights, relief).convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    keepAlpha(out, base);
    return out.convertToFormat(plain.format());
}

}  // namespace bld::import
