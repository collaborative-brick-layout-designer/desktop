#include "HdStuds.h"

#include "HdLab.h"

#include <QPainter>
#include <QPen>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace bld::hdrender {

namespace {

constexpr double kLduPerStud = 20.0;
// A stud is 6 LDU from its center to its rim, a Duplo stud about 12.
constexpr double kMinRadius = 5.0, kMaxRadius = 14.0;
constexpr size_t kMinCorners = 12;  // LDraw's circles have 16 or 48

using Key = std::array<long, 3>;
Key keyOf(const geom::Vec3& v) {
    constexpr double kPerLdu = 20.0;
    return { std::lround(v.x * kPerLdu), std::lround(v.y * kPerLdu), std::lround(v.z * kPerLdu) };
}

}  // namespace

QList<Stud> studsOf(const geom::Mesh& mesh, const QRectF& canvasStuds, const HeightMap& heights) {
    // Level lines that meet end to end, as groups of corners.
    std::map<Key, size_t> index;
    std::vector<geom::Vec3> corners;
    std::vector<size_t> parent;
    const auto root = [&parent](size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    const auto corner = [&](const geom::Vec3& v) {
        const auto [it, added] = index.try_emplace(keyOf(v), corners.size());
        if (added) {
            corners.push_back(v);
            parent.push_back(it->second);
        }
        return it->second;
    };
    for (const geom::Edge& e : mesh.edges) {
        const double length = std::hypot(e.v[1].x - e.v[0].x, e.v[1].z - e.v[0].z);
        if (std::abs(e.v[0].y - e.v[1].y) > 0.05 || length > kMaxRadius) continue;
        const size_t a = root(corner(e.v[0])), b = root(corner(e.v[1]));
        parent[a] = b;
    }
    std::map<size_t, std::vector<size_t>> groups;
    for (size_t i = 0; i < corners.size(); ++i) groups[root(i)].push_back(i);

    // The round ones; of a stud's rims, the outer one at the top.
    std::map<std::pair<long, long>, Stud> found;
    for (const auto& [id, group] : groups) {
        if (group.size() < kMinCorners) continue;
        geom::Vec3 sum;
        for (const size_t i : group) sum = sum + corners[i];
        const geom::Vec3 middle = sum * (1.0 / double(group.size()));
        double least = 1e9, most = 0.0;
        for (const size_t i : group) {
            const double r = std::hypot(corners[i].x - middle.x, corners[i].z - middle.z);
            least = std::min(least, r);
            most = std::max(most, r);
        }
        if (least < kMinRadius || most > kMaxRadius || most - least > 0.1) continue;
        const Stud s{ QPointF(middle.x, middle.z), most, middle.y };
        const auto [it, added] = found.try_emplace({ std::lround(middle.x), std::lround(middle.z) }, s);
        if (!added && std::pair(s.top, s.radius) > std::pair(it->second.top + 0.05, it->second.radius)) it->second = s;
    }

    QList<Stud> out;
    for (const auto& [at, s] : found) {
        const QPointF px = (s.center / kLduPerStud - canvasStuds.topLeft()) * heights.pxPerStud;
        const int x = int(std::floor(px.x())), y = int(std::floor(px.y()));
        if (x < 0 || y < 0 || x >= heights.width || y >= heights.height) continue;
        // Nothing over it; a hollow stud is up to a plate deep.
        const double seen = double(heights.top[size_t(y) * size_t(heights.width) + size_t(x)]);
        if (seen <= s.top + 1.0 && seen >= s.top - 8.0) out << s;
    }
    return out;
}

QImage outlineStuds(const QImage& plain, const QList<Stud>& studs, const QRectF& canvasStuds) {
    QImage out = plain.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const double pxPerStud = double(plain.width()) / canvasStuds.width();
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(Qt::NoBrush);
    for (const Stud& s : studs) {
        const QPointF at = (s.center / kLduPerStud - canvasStuds.topLeft()) * pxPerStud;
        const QPoint middle(int(std::floor(at.x())), int(std::floor(at.y())));
        if (!plain.rect().contains(middle)) continue;
        // Its own color, a clear step darker; lighter where that can't show.
        constexpr double kDark = 30.0, kStep = 38.0;
        Lab lab = toLab(plain.pixel(middle));
        lab[0] = std::clamp(lab[0] + (lab[0] < kDark ? kStep : -kStep), 0.0, 100.0);
        // 2.75 px wide at 32 px a stud; a Duplo stud's is wider.
        const double width = 2.75 / 32.0 * std::sqrt(s.radius / 6.0);
        p.setPen(QPen(QColor::fromRgb(fromLab(lab, 255)), width * pxPerStud));
        const double r = s.radius / kLduPerStud * pxPerStud;
        p.drawEllipse(at, r, r);
    }
    p.end();
    return out.convertToFormat(plain.format());
}

}  // namespace bld::hdrender
