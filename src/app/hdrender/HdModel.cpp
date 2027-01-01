#include "HdModel.h"

#include "import/ldraw/LDrawMeshBuilder.h"
#include "import/ldraw/LDrawReader.h"

#include <QFile>
#include <QHash>
#include <QList>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <utility>

namespace bld::hdrender {

namespace {

// "0 FILE name" -> "name"; empty for any other line.
QString fileLine(const QByteArray& line) {
    const QString text = QString::fromUtf8(line).simplified();
    return text.startsWith(QLatin1String("0 FILE ")) ? text.mid(7).toLower() : QString();
}

// The file a type 1 line places; empty for any other line.
QString placedBy(const QByteArray& line) {
    if (!line.trimmed().startsWith("1 ")) return {};
    const QStringList fields = QString::fromUtf8(line).simplified().split(QLatin1Char(' '));
    return fields.size() < 15 ? QString() : fields.mid(14).join(QLatin1Char(' ')).toLower();
}

}  // namespace

ModelCredit creditOf(const QByteArray& model) {
    ModelCredit credit;
    const auto after = [](const QByteArray& line, const char* key) {
        const QString text = QString::fromUtf8(line).simplified();
        const QString start = QLatin1String(key);
        return text.startsWith(start, Qt::CaseInsensitive) ? text.mid(start.size()).trimmed().left(200) : QString();
    };
    const QList<QByteArray> lines = model.split('\n');
    for (const QByteArray& line : lines) {
        if (credit.author.isEmpty()) credit.author = after(line, "0 Author:");
        if (credit.license.isEmpty()) credit.license = after(line, "0 !LICENSE");
        if (!credit.author.isEmpty() && !credit.license.isEmpty()) break;
    }
    return credit;
}

std::optional<QByteArray> pickSubmodels(const QByteArray& model, const QString& submodel, const QStringList& without, QString* error,
                                        const QStringList& only) {
    const QString wanted = submodel.simplified().toLower();
    const auto setOf = [](const QStringList& names) {
        QSet<QString> set;
        for (const QString& name : names) set.insert(name.simplified().toLower());
        return set;
    };
    const QSet<QString> leave = setOf(without), keep = setOf(only);
    QSet<QString> unseen = leave + keep;

    struct Line {
        const QByteArray* text;
        QString block, placed;
        bool isFile = false, left = false, kept = false;
    };
    const QList<QByteArray> texts = model.split('\n');
    QList<Line> lines;
    lines.reserve(texts.size());
    QHash<QString, int> times;
    QString block;
    for (const QByteArray& text : texts) {
        Line line{ &text, {}, placedBy(text) };
        if (const QString name = fileLine(text); !name.isEmpty()) {
            block = name;
            line.isFile = true;
        }
        line.block = block;
        if (!line.placed.isEmpty()) {
            // By its name, or as "name#2", the second line that places it.
            const QString numbered = line.placed + QLatin1Char('#') + QString::number(++times[line.placed]);
            line.left = leave.contains(line.placed) || leave.contains(numbered);
            line.kept = keep.contains(line.placed) || keep.contains(numbered);
            unseen.remove(line.placed);
            unseen.remove(numbered);
        }
        lines << line;
    }

    // With `only`: the blocks drawn whole, and those on the way to one of its names.
    QSet<QString> whole, onTheWay;
    if (!only.isEmpty()) {
        for (bool more = true; more;) {
            const auto before = whole.size() + onTheWay.size();
            for (const Line& line : lines) {
                if (line.placed.isEmpty()) continue;
                if (line.kept || whole.contains(line.block)) whole.insert(line.placed);
                if (line.kept || onTheWay.contains(line.placed)) onTheWay.insert(line.block);
            }
            more = whole.size() + onTheWay.size() != before;
        }
    }

    // The block drawn comes first; the others only count where it places them.
    QByteArray first, rest;
    QByteArray* to = wanted.isEmpty() ? &first : &rest;
    bool found = wanted.isEmpty();
    for (const Line& line : lines) {
        if (line.isFile && !wanted.isEmpty()) {
            const bool here = line.block == wanted && !found;
            found = found || here;
            to = here ? &first : &rest;
        }
        if (line.left) continue;
        if (!only.isEmpty() && !line.kept && !whole.contains(line.block)) {
            const QByteArray start = line.text->trimmed().left(2);
            const bool draws = start.size() == 2 && start[0] >= '1' && start[0] <= '5' && std::isspace(static_cast<unsigned char>(start[1]));
            if (draws && !onTheWay.contains(line.placed)) continue;
        }
        *to += *line.text;
        *to += '\n';
    }
    if (!found || !unseen.isEmpty()) {
        if (error) *error = QStringLiteral("no \"%1\" in it").arg(found ? *unseen.cbegin() : wanted);
        return std::nullopt;
    }
    return first + rest;
}

std::optional<geom::Mesh> meshFromModel(const QByteArray& model, const import::LDrawLibrary& library, import::LDrawMeshLoader& loader,
                                        const import::LDrawPalette& palette, std::optional<int> color, QString* error) {
    const auto fail = [error](const QString& why) {
        if (error) *error = why;
        return std::nullopt;
    };
    // The importer's own reader, which reads files.
    const QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("model.mpd"));
    {
        QFile f(path);
        if (!dir.isValid() || !f.open(QIODevice::WriteOnly) || f.write(model) != model.size()) return fail(QStringLiteral("no temporary file"));
    }
    import::LDrawReadResult read = import::readLDraw(path);
    if (!read.ok) return fail(read.error);

    constexpr int kInherited = 16;
    if (color) {
        for (import::LDrawPartRef& ref : read.parts)
            if (ref.colorCode == kInherited) ref.colorCode = *color;
        for (import::LDrawPrimitive& prim : read.primitives)
            if (prim.colorCode == kInherited) prim.colorCode = *color;
    }

    // Black outlines don't show on black parts.
    constexpr double kDark = 0.2;
    import::LDrawReadResult dark;
    const auto split = std::stable_partition(read.parts.begin(), read.parts.end(), [&palette](const import::LDrawPartRef& ref) {
        return palette.color(ref.colorCode).lightnessF() >= kDark;
    });
    std::move(split, read.parts.end(), std::back_inserter(dark.parts));
    read.parts.erase(split, read.parts.end());

    geom::Mesh out;
    for (const import::LDrawReadResult* half : { &read, &dark }) {
        loader.clearErrors();
        const import::BakedModel baked = import::bakeMeshFromLDraw(*half, loader, palette);
        if (baked.tooBig) return fail(QStringLiteral("too big to draw"));
        if (!baked.errors.isEmpty()) return fail(baked.errors.join(QStringLiteral(", ")));
        // Lines alone, from a part written out in the model, are no missing part:
        // the bake leaves them out, so they are placed here.
        const QColor lines = half == &dark ? QColor(128, 128, 128) : QColor(Qt::black);
        QStringList bare;
        for (const import::LDrawPartRef& ref : half->parts) {
            const auto part = loader.loadPartShared(ref.filename, ref.colorCode);
            if (part && !part->tris.empty()) continue;
            if (!part || part->edges.empty()) {
                // An empty primitive is meant to be: a missing file is one of the errors above.
                if (!library.resolve(ref.filename).contains(QLatin1String("/p/"))) bare << ref.filename;
                continue;
            }
            const auto at = geom::Mat4::fromTranslationAndRotation({ ref.x, ref.y, ref.z }, ref.m[0], ref.m[1], ref.m[2], ref.m[3], ref.m[4],
                                                                   ref.m[5], ref.m[6], ref.m[7], ref.m[8]);
            for (const geom::Edge& e : part->edges) out.edges.push_back({ { at.transform(e.v[0]), at.transform(e.v[1]) }, lines });
        }
        bare.removeDuplicates();
        if (!bare.isEmpty()) return fail(QStringLiteral("no surfaces: %1").arg(bare.join(QStringLiteral(", "))));
        // Back from the rasterizer's frame to LDraw's.
        const auto raw = [](geom::Vec3 v) { return geom::Vec3{ v.x, -v.y, -v.z }; };
        for (geom::Triangle t : baked.mesh.tris) {
            for (geom::Vec3& v : t.v) v = raw(v);
            // No light by the way a face is wound: many are wound the wrong way,
            // and would come out darker than their color. HdRelief shades slopes.
            for (geom::Vec3& n : t.n) n = {};
            out.tris.push_back(t);
        }
        for (geom::Edge e : baked.mesh.edges) {
            for (geom::Vec3& v : e.v) v = raw(v);
            if (half == &dark) e.color = lines;
            out.edges.push_back(e);
        }
    }
    if (out.empty()) return fail(QStringLiteral("it has no parts"));
    return out;
}

}  // namespace bld::hdrender
