#include "HdStl.h"

#include <QDir>
#include <QFileInfo>
#include <QtEndian>
#include <QtMath>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace bld::hdrender {

namespace {

constexpr qint64 kHead = 84, kEach = 50;

double dot(const geom::Vec3& a, const geom::Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
geom::Vec3 cross(const geom::Vec3& a, const geom::Vec3& b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

// Corners of different triangles that are the same point get the same number.
class Corners {
public:
    quint32 number(const geom::Vec3& v) {
        constexpr double kPerMm = 100.0;
        const auto cell = [](double d) { return quint64(std::llround(d * kPerMm)) & 0x1FFFFF; };
        const quint64 key = cell(v.x) << 42 | cell(v.y) << 21 | cell(v.z);
        return numbers_.try_emplace(key, quint32(numbers_.size())).first->second;
    }

private:
    std::unordered_map<quint64, quint32> numbers_;
};

struct Side {
    geom::Vec3 a, b;
    std::array<size_t, 2> on{};  // the first two triangles on it
    int triangles = 0;
    bool sharp = false;
};

// Triangles that lie flat against each other are one face.
class Faces {
public:
    explicit Faces(size_t triangles) : of_(triangles) { std::iota(of_.begin(), of_.end(), size_t{ 0 }); }
    size_t face(size_t triangle) {
        while (of_[triangle] != triangle) triangle = of_[triangle] = of_[of_[triangle]];
        return triangle;
    }
    void join(size_t a, size_t b) { of_[face(a)] = face(b); }

private:
    std::vector<size_t> of_;
};

}  // namespace

std::optional<geom::Mesh> meshFromStl(const QByteArray& bytes, const StlLook& look, QString* error) {
    const auto fail = [error](const QString& why) {
        if (error) *error = why;
        return std::nullopt;
    };
    if (bytes.size() < kHead) return fail(QStringLiteral("not a binary STL"));
    const qint64 count = qFromLittleEndian<quint32>(bytes.constData() + 80);
    if (count > kMaxStlTriangles) return fail(QStringLiteral("too many triangles"));
    if (count == 0 || bytes.size() != kHead + count * kEach) return fail(QStringLiteral("not a binary STL"));

    std::vector<std::array<geom::Vec3, 3>> faces;
    faces.reserve(size_t(count));
    const double tilt = qDegreesToRadians(look.tilt), c = std::cos(tilt), s = std::sin(tilt);
    const double roll = qDegreesToRadians(look.roll), rc = std::cos(roll), rs = std::sin(roll);
    constexpr double kInf = std::numeric_limits<double>::infinity();
    geom::Vec3 lo{ kInf, kInf, kInf }, hi{ -kInf, -kInf, -kInf };
    for (qint64 i = 0; i < count; ++i) {
        // The normal (12 bytes) is worked out from the corners instead.
        const char* at = bytes.constData() + kHead + i * kEach + 12;
        std::array<geom::Vec3, 3> face;
        for (geom::Vec3& v : face) {
            const auto number = [&at] {
                const float f = std::bit_cast<float>(qFromLittleEndian<quint32>(at));
                at += 4;
                return double(f);
            };
            const double x = number(), fileY = number(), fileZ = number();
            const double y = fileY * rc - fileZ * rs, z = fileY * rs + fileZ * rc;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return fail(QStringLiteral("a corner that is no number"));
            v = { x * c - z * s, y, x * s + z * c };
            lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) };
            hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) };
        }
        faces.push_back(face);
    }
    const geom::Vec3 size = hi - lo;
    if (!(std::max({ size.x, size.y, size.z }) <= kMaxStlMm)) return fail(QStringLiteral("bigger than 2 m"));

    const geom::Vec3 origin{ (lo.x + hi.x) / 2, (lo.y + hi.y) / 2, lo.z };
    const auto toLdraw = [](const geom::Vec3& v) { return geom::Vec3{ v.x * kLduPerMm, -v.z * kLduPerMm, v.y * kLduPerMm }; };
    // Round things are many-sided: their sides meet at less than this.
    static const double kSharp = std::cos(qDegreesToRadians(40.0)), kFlat = std::cos(qDegreesToRadians(1.0));
    constexpr double kOnTop = 1.0;  // mm
    geom::Mesh out;
    out.tris.reserve(faces.size());
    std::vector<geom::Vec3> normals;
    std::vector<std::array<geom::Vec3, 3>> kept;  // without the triangles that have no area
    Corners corners;
    std::unordered_map<quint64, Side> sides;
    for (auto& face : faces) {
        for (geom::Vec3& v : face) v = v - origin;
        geom::Vec3 n = cross(face[1] - face[0], face[2] - face[0]);
        const double length = std::sqrt(dot(n, n));
        if (length < 1e-9) continue;
        n = n * (1.0 / length);
        geom::Triangle t;
        for (size_t k = 0; k < 3; ++k) {
            t.v[k] = toLdraw(face[k]);
            t.n[k] = geom::Vec3{ n.x, -n.z, n.y };
        }
        const bool top = n.z > 0.98 && std::min({ face[0].z, face[1].z, face[2].z }) > size.z - kOnTop;
        t.color = top && look.rails.isValid() ? look.rails : look.color;
        out.tris.push_back(t);

        const std::array<quint32, 3> id{ corners.number(face[0]), corners.number(face[1]), corners.number(face[2]) };
        for (size_t k = 0; k < 3; ++k) {
            const quint32 a = id[k], b = id[(k + 1) % 3];
            if (a == b) continue;
            Side& side = sides[quint64(std::min(a, b)) << 32 | std::max(a, b)];
            if (side.triangles == 0) {
                side.a = face[k];
                side.b = face[(k + 1) % 3];
            } else if (dot(normals[side.on[0]], n) < kSharp) {
                side.sharp = true;
            }
            if (side.triangles < 2) side.on[size_t(side.triangles)] = normals.size();
            ++side.triangles;
        }
        normals.push_back(n);
        kept.push_back(face);
    }

    Faces flat(kept.size());
    for (const auto& [id, side] : sides)
        if (side.triangles == 2 && dot(normals[side.on[0]], normals[side.on[1]]) > kFlat) flat.join(side.on[0], side.on[1]);
    std::vector<std::vector<size_t>> members(kept.size());
    for (size_t i = 0; i < kept.size(); ++i) members[flat.face(i)].push_back(i);
    // How far the face goes from this side of it: next to nothing for the wall
    // of a shallow step.
    const auto isStep = [&](const Side& side, size_t triangle) {
        constexpr double kLow = 0.45;  // mm; the part numbers are 0.4 deep
        const geom::Vec3 along = side.b - side.a;
        const double length2 = dot(along, along);
        for (const size_t i : members[flat.face(triangle)])
            for (const geom::Vec3& v : kept[i]) {
                const geom::Vec3 off = cross(along, v - side.a);
                if (dot(off, off) > kLow * kLow * length2) return false;
            }
        return true;
    };
    // None of such a wall's sides get a line, its short ones included.
    std::vector<char> low(kept.size(), 0);
    const auto isLine = [](const Side& side) { return side.sharp || side.triangles == 1; };
    const auto onBoth = [&flat](const Side& side) { return std::array{ flat.face(side.on[0]), flat.face(side.on[side.triangles > 1 ? 1 : 0]) }; };
    for (const auto& [id, side] : sides)
        if (isLine(side))
            for (const size_t face : onBoth(side))
                if (!low[face] && isStep(side, face)) low[face] = 1;
    for (const auto& [id, side] : sides) {
        const auto on = onBoth(side);
        if (!isLine(side) || low[on[0]] || low[on[1]]) continue;
        out.edges.push_back({ { toLdraw(side.a), toLdraw(side.b) }, look.lines });
    }
    // The same picture every time, whatever order the map has.
    std::sort(out.edges.begin(), out.edges.end(), [](const geom::Edge& p, const geom::Edge& q) {
        const auto key = [](const geom::Edge& e) { return std::array{ e.v[0].x, e.v[0].y, e.v[0].z, e.v[1].x, e.v[1].y, e.v[1].z }; };
        return key(p) < key(q);
    });
    return out;
}

QString stlFile(const QString& folder, const QString& name) {
    const QString root = QFileInfo(folder).canonicalFilePath();
    const QString file = QFileInfo(folder + QLatin1Char('/') + name).canonicalFilePath();
    return !root.isEmpty() && file.startsWith(root + QLatin1Char('/')) && QFileInfo(file).isFile() ? file : QString();
}

}  // namespace bld::hdrender
