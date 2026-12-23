#include "MeshRasterize.h"

#include <QColor>
#include <QMargins>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <vector>

namespace bld::import {

namespace {

// Per-pixel z-buffering replaces painter's-algorithm sort. With
// thousands of overlapping bricks, no sort key (min-Y, max-Y, centroid)
// is correct everywhere — the same triangle can be both above one face
// and below another. Z-buffer is exact at the pixel level. lxfml-viewer's
// clean output is what proper depth testing looks like.
//
// We rasterise each triangle in the XZ plane with barycentric edge
// functions, interpolate the world-Y at each fragment, and keep the
// fragment with the maximum Y (closest to the top-down camera; LDD is
// Y-up). Anti-aliasing is supersampled — render at (final px/stud × ssaa)
// resolution, then bilinear-downscale.

struct Frag {
    float    yWorld;   // depth (interpolated world Y; bigger = closer to camera)
    quint32  argb;     // packed ARGB premultiplied
};

// Pack QColor into premultiplied ARGB32. Zero alpha collapses to 0
// so the empty-cell sentinel stays transparent.
inline quint32 packPremul(QColor c) {
    const int a = c.alpha();
    if (a == 0) return 0u;
    const int r = (c.red()   * a + 127) / 255;
    const int g = (c.green() * a + 127) / 255;
    const int b = (c.blue()  * a + 127) / 255;
    return (static_cast<quint32>(a) << 24) |
           (static_cast<quint32>(r) << 16) |
           (static_cast<quint32>(g) <<  8) |
            static_cast<quint32>(b);
}

// Premultiplied "over": `top` plus what is below, dimmed by how much `top`
// covers (`keep` = 255 - top's alpha).
inline quint32 over(quint32 below, quint32 top, quint32 keep) {
    quint32 out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const quint32 b = (below >> shift) & 0xFFu;
        const quint32 t = (top >> shift) & 0xFFu;
        out |= std::min(255u, t + (b * keep + 127u) / 255u) << shift;
    }
    return out;
}

// How far from the origin a model may reach, in studs (about 800 m): far
// bigger than any layout, small enough for every size to stay a whole number.
constexpr double kMaxModelStuds = 100000.0;

}  // namespace

std::optional<QRectF> baseLattice(const geom::Mesh& mesh, double studsPerLdu) {
    // The bottom layer: the lowest level of flat (horizontal) faces that
    // covers a real share of the model, with the sizeable ones up to a few
    // LDU above it (a plate is 8 LDU; its underside, tubes and walls'
    // bottom edges sit there). A part hanging below the base (a chain, a
    // lamp) covers too little to count, at its height or in the band.
    constexpr double kBandLdu = 4.0;
    constexpr double kMinShare = 0.05;
    // LDD shapes are 0.1 mm short of the stud on every side (0.025 stud).
    constexpr double kWholeSlackStuds = 0.06;
    struct Level {
        double area = 0;
        QRectF box;  // studs
    };
    std::map<long long, Level> levels;  // by height, whole LDU
    double bx0 = std::numeric_limits<double>::infinity(), bx1 = -bx0, bz0 = bx0, bz1 = -bx0;
    for (const auto& t : mesh.tris) {
        for (const auto& v : t.v) {
            bx0 = std::min(bx0, v.x); bx1 = std::max(bx1, v.x);
            bz0 = std::min(bz0, v.z); bz1 = std::max(bz1, v.z);
        }
        const double y = t.v[0].y;
        if (std::abs(t.v[1].y - y) > 0.01 || std::abs(t.v[2].y - y) > 0.01) continue;
        const double area = std::abs((t.v[1].x - t.v[0].x) * (t.v[2].z - t.v[0].z)
                                     - (t.v[2].x - t.v[0].x) * (t.v[1].z - t.v[0].z)) / 2.0;
        if (area <= 0) continue;
        double x0 = t.v[0].x, x1 = x0, z0 = t.v[0].z, z1 = z0;
        for (const auto& v : t.v) {
            x0 = std::min(x0, v.x); x1 = std::max(x1, v.x);
            z0 = std::min(z0, v.z); z1 = std::max(z1, v.z);
        }
        Level& l = levels[std::llround(std::floor(y))];
        l.area += area;
        l.box |= QRectF(QPointF(x0 * studsPerLdu, z0 * studsPerLdu), QPointF(x1 * studsPerLdu, z1 * studsPerLdu));
    }
    const double total = (bx1 - bx0) * (bz1 - bz0);
    if (!(total > 0)) return std::nullopt;
    for (auto it = levels.cbegin(); it != levels.cend(); ++it) {
        if (it->second.area < kMinShare * total) continue;
        // With the faces just above it that are more than specks.
        QRectF box;
        for (auto band = it; band != levels.cend() && band->first <= it->first + kBandLdu; ++band)
            if (band->second.area >= kMinShare / 5 * total) box |= band->second.box;
        const double w = box.width(), h = box.height();
        const double wr = std::round(w), hr = std::round(h);
        // Not whole studs (a curve, a base turned at an angle): no lattice.
        if (wr < 1 || hr < 1 || std::abs(w - wr) > kWholeSlackStuds || std::abs(h - hr) > kWholeSlackStuds)
            return std::nullopt;
        // Centred on the bottom layer, so LDD's shortfall splits evenly.
        const QPointF c = box.center();
        return QRectF(c.x() - wr / 2.0, c.y() - hr / 2.0, wr, hr);
    }
    return std::nullopt;
}

RasterizeResult rasterizeMeshTopDown(const geom::Mesh& mesh,
                                      const RasterizeOptions& opt) {
    RasterizeResult out;
    if (mesh.tris.empty()) return out;

    // Compute bounding box in stud space. Mesh is in LDU; convert
    // when projecting.
    double xmin =  std::numeric_limits<double>::infinity();
    double xmax = -std::numeric_limits<double>::infinity();
    double zmin =  std::numeric_limits<double>::infinity();
    double zmax = -std::numeric_limits<double>::infinity();
    double ymax = 0;  // the farthest any vertex is from y = 0, in studs
    bool finite = true;
    for (const auto& t : mesh.tris) {
        for (const auto& v : t.v) {
            const double xs = v.x * opt.studsPerLdu;
            const double zs = v.z * opt.studsPerLdu;
            finite = finite && std::isfinite(xs) && std::isfinite(zs) && std::isfinite(v.y);
            xmin = std::min(xmin, xs); xmax = std::max(xmax, xs);
            zmin = std::min(zmin, zs); zmax = std::max(zmax, zs);
            ymax = std::max(ymax, std::abs(v.y * opt.studsPerLdu));
        }
    }
    out.meshBoundsXZ = QRectF(QPointF(xmin, zmin), QPointF(xmax, zmax));
    // A model far beyond any layout (a part scaled or moved by a damaged
    // file, NaN or infinite numbers): no picture. Checked before anything is
    // made a whole number or a float, which such sizes overflow.
    if (!finite || !(std::max({ std::abs(xmin), std::abs(xmax), std::abs(zmin), std::abs(zmax), ymax }) <= kMaxModelStuds)) {
        out.meshBoundsXZ = QRectF();
        return out;
    }

    // Canvas = the mesh bounds padded out to whole studs, centred on the
    // mesh. Placement derives the part's footprint as pixels / pxPerStud,
    // so whole studs keep grid snapping clean; padding (rather than
    // scaling the mesh to fit) keeps every feature at its true stud
    // position, which is what imported connection points are measured
    // against. Overhangs under kSnapSlackStuds are trimmed instead of
    // adding a whole stud of padding.
    constexpr double kSnapSlackStuds = 0.05;
    if (opt.canvasStuds) {
        out.spriteStuds = *opt.canvasStuds;
    } else if (const auto base = baseLattice(mesh, opt.studsPerLdu)) {
        // The bottom layer is flat and whole studs: its studs go on the
        // grid. Overhangs above it add whole studs around it.
        const auto extra = [](double overhang) {
            return std::max(0, static_cast<int>(std::ceil(overhang - kSnapSlackStuds)));
        };
        const int left = extra(base->left() - xmin), right = extra(xmax - base->right());
        const int top = extra(base->top() - zmin), bottom = extra(zmax - base->bottom());
        out.snapMargin = QMargins(left, top, right, bottom);
        out.baseOnGrid = true;
        out.spriteStuds = QRectF(base->left() - left, base->top() - top,
                                 qRound(base->width()) + left + right, qRound(base->height()) + top + bottom);
    } else {
        const int w = std::max(1, static_cast<int>(std::ceil((xmax - xmin) - kSnapSlackStuds)));
        const int h = std::max(1, static_cast<int>(std::ceil((zmax - zmin) - kSnapSlackStuds)));
        const QPointF centre = out.meshBoundsXZ.center();
        out.spriteStuds = QRectF(centre.x() - w / 2.0, centre.y() - h / 2.0, w, h);
    }
    // A model bigger than any layout (a stray part far away, or a damaged
    // file): no picture, rather than gigabytes of buffer or an int that
    // overflows. 128 megapixels is about 350 x 350 studs at 32 px a stud.
    constexpr double kMaxPixels = 128'000'000;
    const double wPx = out.spriteStuds.width() * opt.pxPerStud + 2.0 * opt.marginPx;
    const double hPx = out.spriteStuds.height() * opt.pxPerStud + 2.0 * opt.marginPx;
    if (!(wPx > 0 && hPx > 0) || wPx * hPx > kMaxPixels) {
        out.image = QImage();
        return out;
    }
    const int finalW = qRound(out.spriteStuds.width() * opt.pxPerStud) + 2 * opt.marginPx;
    const int finalH = qRound(out.spriteStuds.height() * opt.pxPerStud) + 2 * opt.marginPx;
    const double canvasX0 = out.spriteStuds.left();
    const double canvasZ0 = out.spriteStuds.top();

    // Render at supersampled px/stud, then downscale by exactly `ssaa`.
    // Big models supersample less: at 4x a 50 x 50 stud set needed a
    // 40-megapixel buffer (over 300 MB) for no visible gain.
    constexpr qint64 kMaxSuperPixels = 16'000'000;
    const auto superSize = [&](int s) {
        return qint64(finalW) * s * finalH * s;
    };
    int ssaa = std::max(1, opt.ssaa);
    while (ssaa > 1 && superSize(ssaa) > kMaxSuperPixels) --ssaa;
    // How many samples there are to paint, each face over the others: a
    // damaged file can pile a million bricks on one spot. The biggest sets
    // stay far below the limit; above it, coarser, then no picture.
    constexpr double kMaxPainted = 15e9;
    double painted = 0;  // at one sample a pixel
    for (const auto& t : mesh.tris) {
        const auto x = std::minmax({ t.v[0].x, t.v[1].x, t.v[2].x });
        const auto z = std::minmax({ t.v[0].z, t.v[1].z, t.v[2].z });
        const double px = opt.studsPerLdu * opt.pxPerStud;
        painted += std::min<double>((x.second - x.first) * px + 1, finalW) * std::min<double>((z.second - z.first) * px + 1, finalH);
    }
    while (ssaa > 1 && painted * ssaa * ssaa > kMaxPainted) {
        --ssaa;
        out.coarser = true;
    }
    if (painted > kMaxPainted) return out;
    const int superPxPerStud = opt.pxPerStud * ssaa;
    const int superMarginPx  = opt.marginPx  * ssaa;

    const int W = finalW * ssaa;
    const int H = finalH * ssaa;

    out.imageOriginInStuds = QPointF(canvasX0 - opt.marginPx / static_cast<double>(opt.pxPerStud),
                                      canvasZ0 - opt.marginPx / static_cast<double>(opt.pxPerStud));

    // Z-buffer + color buffer. Initial depth is -inf so any valid
    // fragment beats it; initial color is transparent.
    std::vector<Frag> buf(static_cast<size_t>(W) * static_cast<size_t>(H));
    for (auto& f : buf) {
        f.yWorld = -std::numeric_limits<float>::infinity();
        f.argb   = 0u;
    }

    // Directional light from straight up — top-down sprite, so the
    // light shares the camera direction. Heavy ambient so flat tile
    // tops (e.g. hazard-stripe tiles laid flat) read as solid color
    // blocks instead of getting broken up by stud-cylinder shading
    // from neighbouring bricks.
    constexpr double kLx = 0.0, kLy = 1.0, kLz = 0.0;
    constexpr double kAmbient = 0.85;
    constexpr double kDiffuse = 0.15;

    // Rasterise each triangle. Project each vertex into (px, py) screen
    // space, interpolate world Y for depth and the world-space normal
    // for lighting.
    // Opaque triangles first, through the depth buffer; then see-through
    // ones (Trans-Clear windows, water) from the lowest up, blended over
    // what is below them so it shows through, outlines included. They don't
    // take the depth buffer, so they never hide a part.
    std::vector<const geom::Triangle*> seeThrough;
    const auto rasterize = [&](const geom::Triangle& tri, bool blend) {
        double px[3], py[3], wy[3];
        for (int k = 0; k < 3; ++k) {
            const double xs = tri.v[k].x * opt.studsPerLdu;
            const double zs = tri.v[k].z * opt.studsPerLdu;
            px[k] = (xs - canvasX0) * superPxPerStud + superMarginPx;
            py[k] = (zs - canvasZ0) * superPxPerStud + superMarginPx;
            wy[k] = tri.v[k].y;
        }

        double bxMin = std::min({px[0], px[1], px[2]});
        double bxMax = std::max({px[0], px[1], px[2]});
        double byMin = std::min({py[0], py[1], py[2]});
        double byMax = std::max({py[0], py[1], py[2]});
        const int xLo = std::max(0, static_cast<int>(std::floor(bxMin)));
        const int xHi = std::min(W - 1, static_cast<int>(std::ceil(bxMax)));
        const int yLo = std::max(0, static_cast<int>(std::floor(byMin)));
        const int yHi = std::min(H - 1, static_cast<int>(std::ceil(byMax)));
        if (xLo > xHi || yLo > yHi) return;

        const double dx10 = px[1] - px[0], dy10 = py[1] - py[0];
        const double dx20 = px[2] - px[0], dy20 = py[2] - py[0];
        const double denom = dx10 * dy20 - dy10 * dx20;
        if (std::abs(denom) < 1e-9) return;
        const double invDenom = 1.0 / denom;

        // Per-triangle pre-shade. We use the average of the three
        // vertex normals (flat shade, sufficient at sprite resolution
        // and avoids per-pixel barycentric interpolation of normals).
        double nx = tri.n[0].x + tri.n[1].x + tri.n[2].x;
        double ny = tri.n[0].y + tri.n[1].y + tri.n[2].y;
        double nz = tri.n[0].z + tri.n[1].z + tri.n[2].z;
        const double nLen = std::sqrt(nx*nx + ny*ny + nz*nz);
        double shade = 1.0;
        if (nLen > 1e-6) {
            nx /= nLen; ny /= nLen; nz /= nLen;
            const double NdotL = nx * kLx + ny * kLy + nz * kLz;
            shade = kAmbient + kDiffuse * std::max(0.0, NdotL);
            if (shade > 1.0) shade = 1.0;
        }

        // Apply shading to the triangle's base color.
        const QColor base = tri.color;
        const int alpha = base.alpha();
        if (alpha == 0) return;
        const int rr = static_cast<int>(std::lround(base.red()   * shade));
        const int gg = static_cast<int>(std::lround(base.green() * shade));
        const int bb = static_cast<int>(std::lround(base.blue()  * shade));
        const int rrC = std::clamp(rr, 0, 255);
        const int ggC = std::clamp(gg, 0, 255);
        const int bbC = std::clamp(bb, 0, 255);
        const quint32 argb = packPremul(QColor::fromRgb(rrC, ggC, bbC, alpha));
        if (argb == 0u) return;
        const quint32 keep = 255u - static_cast<quint32>(alpha);

        for (int yy = yLo; yy <= yHi; ++yy) {
            const double sampY = yy + 0.5;
            for (int xx = xLo; xx <= xHi; ++xx) {
                const double sampX = xx + 0.5;
                const double dx = sampX - px[0], dy = sampY - py[0];
                const double b1 = (dx * dy20 - dy * dx20) * invDenom;
                const double b2 = (dy * dx10 - dx * dy10) * invDenom;
                const double b0 = 1.0 - b1 - b2;
                if (b0 < -1e-7 || b1 < -1e-7 || b2 < -1e-7) continue;
                const float depth = static_cast<float>(b0 * wy[0] + b1 * wy[1] + b2 * wy[2]);
                Frag& f = buf[static_cast<size_t>(yy) * W + static_cast<size_t>(xx)];
                if (depth <= f.yWorld) continue;
                if (!blend) {
                    f.yWorld = depth;
                    f.argb   = argb;
                    continue;
                }
                f.argb = over(f.argb, argb, keep);
            }
        }
    };
    for (const auto& tri : mesh.tris) {
        if (tri.color.alpha() < 255) seeThrough.push_back(&tri);
        else rasterize(tri, false);
    }

    // Outlines: stud rims (LDD-synthesised) and brick-top silhouettes
    // (LDraw type-2 edges) trace the visible top of the model with thin
    // dark lines. Drawn into the supersampled buffer, each sample depth
    // tested on its own, so a line shows only where it lies on (or above)
    // the visible surface: a line under a brick is hidden right across it,
    // even where its ends peek out. Drawn before the see-through parts, so
    // a Trans-Clear window dims the lines under it as it dims the bricks.
    if (opt.wireframe) {
        // ~1 px wide at 32 px/stud, never thinner than one sample.
        const double halfWidth = std::max(0.5, std::max(0.5, opt.pxPerStud / 32.0) * ssaa / 2.0);
        const double r2 = halfWidth * halfWidth;
        // A line on a surface passes, give or take the depth across its
        // width on a slope; a plate (8 LDU) above it hides it.
        const double tolerance = 1.0 + halfWidth / (superPxPerStud * opt.studsPerLdu);
        const auto toSuper = [&](const geom::Vec3& v) {
            return QPointF((v.x * opt.studsPerLdu - canvasX0) * superPxPerStud + superMarginPx,
                           (v.z * opt.studsPerLdu - canvasZ0) * superPxPerStud + superMarginPx);
        };
        for (const auto& e : mesh.edges) {
            // An outline far beyond the model (a damaged file) isn't drawn.
            bool sane = true;
            for (const auto& v : e.v)
                if (!(std::max({ std::abs(v.x), std::abs(v.y), std::abs(v.z) }) * opt.studsPerLdu <= kMaxModelStuds)) sane = false;
            if (!sane) continue;
            QColor c = e.color;
            if (!c.isValid()) c = QColor(40, 40, 40);
            else c.setAlpha(160);
            const quint32 argb = packPremul(c);
            const quint32 keep = 255u - static_cast<quint32>(c.alpha());
            const QPointF a = toSuper(e.v[0]), b = toSuper(e.v[1]);
            const double dx = b.x() - a.x(), dy = b.y() - a.y();
            const double len2 = dx * dx + dy * dy;
            // A vertical edge seen from above is a point; the lines around
            // it already draw that corner.
            if (len2 < 1e-9) continue;
            const double ya = e.v[0].y, yb = e.v[1].y;
            // One sample of the line's width: inside it, and seen?
            const auto plot = [&](int xx, int yy) {
                if (xx < 0 || xx >= W || yy < 0 || yy >= H) return;
                const double sx = xx + 0.5 - a.x(), sy = yy + 0.5 - a.y();
                const double t = std::clamp((sx * dx + sy * dy) / len2, 0.0, 1.0);
                const double ox = sx - t * dx, oy = sy - t * dy;
                if (ox * ox + oy * oy > r2) return;
                Frag& f = buf[static_cast<size_t>(yy) * W + static_cast<size_t>(xx)];
                if (f.yWorld - (ya + t * (yb - ya)) > tolerance) return;
                f.argb = over(f.argb, argb, keep);
            };
            // Walk the long axis; across it, the samples within the line's
            // width, so each sample is visited once.
            const bool alongX = std::abs(dx) >= std::abs(dy);
            const double lo = alongX ? std::min(a.x(), b.x()) : std::min(a.y(), b.y());
            const double hi = alongX ? std::max(a.x(), b.x()) : std::max(a.y(), b.y());
            const double slope = alongX ? dy / dx : dx / dy;
            const double across = halfWidth * std::sqrt(1.0 + slope * slope);
            const int limit = alongX ? W : H;
            const int first = std::max(0, static_cast<int>(std::floor(lo - halfWidth)));
            const int last = std::min(limit - 1, static_cast<int>(std::ceil(hi + halfWidth)));
            for (int i = first; i <= last; ++i) {
                const double along = std::clamp(i + 0.5, lo, hi);
                const double centre =
                    alongX ? a.y() + (along - a.x()) * slope : a.x() + (along - a.y()) * slope;
                const int j0 = static_cast<int>(std::floor(centre - across - 0.5));
                const int j1 = static_cast<int>(std::ceil(centre + across - 0.5));
                for (int j = j0; j <= j1; ++j) {
                    if (alongX) plot(i, j);
                    else plot(j, i);
                }
            }
        }
    }
    const auto highest = [](const geom::Triangle* t) { return std::max({ t->v[0].y, t->v[1].y, t->v[2].y }); };
    std::stable_sort(seeThrough.begin(), seeThrough.end(),
                     [&](const geom::Triangle* a, const geom::Triangle* b) { return highest(a) < highest(b); });
    for (const geom::Triangle* tri : seeThrough) rasterize(*tri, true);

    // Materialise the supersampled image from the color buffer.
    QImage img(W, H, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    for (int yy = 0; yy < H; ++yy) {
        auto* row = reinterpret_cast<quint32*>(img.scanLine(yy));
        const Frag* src = buf.data() + static_cast<size_t>(yy) * W;
        for (int xx = 0; xx < W; ++xx) row[xx] = src[xx].argb;
    }

    // Downscale by exactly `ssaa`, so the final image is whole studs at
    // pxPerStud (plus margin) with no distortion.
    out.image = (ssaa > 1)
        ? img.scaled(finalW, finalH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        : std::move(img);

    return out;
}

}  // namespace bld::import
