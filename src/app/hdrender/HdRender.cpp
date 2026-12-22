#include "HdRender.h"

#include "HdStuds.h"
#include "import/ldraw/LDrawLibrary.h"
#include "import/ldraw/LDrawMeshLoader.h"
#include "import/ldraw/LDrawPalette.h"
#include "import/mesh/MeshRasterize.h"
#include "ui/ImportPipeline.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <vector>

namespace bld::hdrender {

namespace {

constexpr double kLduPerStud = 20.0;

QPointF turned(QPointF v, double degrees) {
    const double r = qDegreesToRadians(degrees);
    const double c = std::cos(r), s = std::sin(r);
    return { v.x() * c - v.y() * s, v.x() * s + v.y() * c };
}

bool fail(QString* error, const QString& why) {
    if (error) *error = why;
    return false;
}

QByteArray readFile(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeFile(const QString& path, const QByteArray& bytes) {
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
}

// The first position at or after `from` where `what` starts, comments left out.
qsizetype findOutsideComments(const QByteArray& xml, const QByteArray& what, qsizetype from = 0) {
    while (from < xml.size()) {
        const qsizetype at = xml.indexOf(what, from);
        const qsizetype comment = xml.indexOf("<!--", from);
        if (at < 0 || comment < 0 || at < comment) return at;
        const qsizetype end = xml.indexOf("-->", comment + 4);
        if (end < 0) return -1;
        from = end + 3;
    }
    return -1;
}

// The smallest lossless PNG: indexed when 256 colors are enough, without
// alpha when nothing is see-through.
QByteArray pngOf(const QImage& picture) {
    QImage image = picture.convertToFormat(QImage::Format_ARGB32);
    QHash<QRgb, int> index;
    QList<QRgb> colors;
    bool opaque = true;
    for (int y = 0; y < image.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(row[x]) == 0) row[x] = 0;
            opaque = opaque && qAlpha(row[x]) == 255;
            if (colors.size() <= 256 && !index.contains(row[x])) {
                index.insert(row[x], int(colors.size()));
                colors << row[x];
            }
        }
    }
    if (colors.size() <= 256) {
        QImage small(image.size(), QImage::Format_Indexed8);
        small.setColorTable(colors);
        for (int y = 0; y < image.height(); ++y) {
            const auto* from = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            uchar* to = small.scanLine(y);
            for (int x = 0; x < image.width(); ++x) to[x] = uchar(index.value(from[x]));
        }
        image = small;
    } else if (opaque) {
        image = image.convertToFormat(QImage::Format_RGB888);
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "png");
    writer.setQuality(0);  // Qt's PNG: the most compression, still lossless
    return writer.write(image) ? bytes : QByteArray();
}

// "0 Train Track  9V Curved" -> "Train Track 9V Curved", through one
// "~Moved to" stub.
QString titleOf(const import::LDrawLibrary& lib, const QString& file, int hops = 1) {
    QFile f(lib.resolve(file));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QString title = QString::fromUtf8(f.readLine()).mid(2).simplified();
    static const QString moved = QStringLiteral("~Moved to ");
    if (hops > 0 && title.startsWith(moved, Qt::CaseInsensitive)) {
        const QString to = title.mid(moved.size());
        return titleOf(lib, to + QStringLiteral(".dat"), hops - 1) + QStringLiteral(" (") + to + QLatin1Char(')');
    }
    return title;
}

// "LDConfig 2026-11-09, parts update 2026-11": the color file's own date and
// the newest official update any part is from.
QString versionOf(const QString& root) {
    static const QRegularExpression config(QStringLiteral("!LDRAW_ORG\\s+Configuration\\s+UPDATE\\s+(\\S+)"));
    static const QByteArray update("UPDATE ");
    const auto m = config.match(QString::fromUtf8(readFile(root + QStringLiteral("/LDConfig.ldr")).left(4096)));
    QByteArray newest;
    QDirIterator it(root + QStringLiteral("/parts"), { QStringLiteral("*.dat") }, QDir::Files);
    while (it.hasNext()) {
        QFile f(it.next());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray head = f.read(512);
        const qsizetype at = head.indexOf(update, std::max<qsizetype>(0, head.indexOf("!LDRAW_ORG")));
        if (at >= 0) newest = std::max(newest, head.mid(at + update.size(), 7));
    }
    return QStringLiteral("LDConfig %1, parts update %2")
        .arg(m.hasMatch() ? m.captured(1) : QStringLiteral("unknown"),
             newest.isEmpty() ? QStringLiteral("unknown") : QString::fromLatin1(newest));
}

double rounded(double v, int digits) {
    const double k = std::pow(10.0, digits);
    return std::round(std::min(v, 1e9) * k) / k;
}

QString statusId(Status s) {
    switch (s) {
        case Status::Rendered: return QStringLiteral("rendered");
        case Status::Skipped: return QStringLiteral("skipped");
        case Status::Failed: return QStringLiteral("failed");
    }
    return {};
}

// Two folders where writing to one could change the other.
bool overlap(const QString& a, const QString& b) {
    const auto real = [](const QString& path) {
        // Of a folder that isn't there yet, the part that is.
        QDir dir(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
        QString rest;
        while (!dir.exists() && !dir.isRoot()) {
            rest = QLatin1Char('/') + dir.dirName() + rest;
            dir.setPath(QFileInfo(dir.path()).path());
        }
        return QDir::cleanPath(dir.canonicalPath() + rest) + QLatin1Char('/');
    };
    const QString ra = real(a), rb = real(b);
    return ra.startsWith(rb, Qt::CaseInsensitive) || rb.startsWith(ra, Qt::CaseInsensitive);
}

// Draws parts, one after the other, from one LDraw library.
class Renderer {
public:
    Renderer(const Options& options, const Overrides& overrides)
        : options_(options), overrides_(overrides), ldraw_(options.ldraw), loader_(ldraw_, palette_) {
        palette_.loadFromLDConfig(options.ldraw + QStringLiteral("/LDConfig.ldr"));
        for (const auto& [retired, current] : kCurrentGrays) palette_.alias(retired, current);
        library_.addSearchPath(options.library);
        library_.scan();
    }

    PartResult draw(const QString& xmlPath);

private:
    // One LDraw part of the picture; false with the reason in `r`.
    bool add(const QString& file, int color, const Placement& at, geom::Mesh& mesh, PartResult& r);
    void check(const QImage& hd, const QImage& gif, const parts::PartMetadata& meta, PartResult& r) const;

    const Options& options_;
    const Overrides& overrides_;
    import::LDrawLibrary ldraw_;
    import::LDrawPalette palette_;
    import::LDrawMeshLoader loader_;
    parts::PartsLibrary library_;
};

bool Renderer::add(const QString& file, int color, const Placement& at, geom::Mesh& mesh, PartResult& r) {
    if (!palette_.contains(color)) {
        r.reasons << QStringLiteral("LDConfig.ldr has no color %1").arg(color);
        return false;
    }
    loader_.clearErrors();
    const auto part = loader_.loadPartShared(file, color);
    // A piece the library doesn't have would leave a hole in the picture.
    if (!loader_.errors().isEmpty()) {
        r.reasons << QStringLiteral("%1: %2").arg(file, loader_.errors().first());
        return false;
    }
    if (!part || part->empty()) {
        r.reasons << QStringLiteral("%1 has no surfaces").arg(file);
        return false;
    }
    const size_t first = mesh.edges.size();
    place(*part, at, mesh);
    // The loader draws outlines in black, which don't show on a black part.
    constexpr double kDark = 0.2;
    if (palette_.color(color).lightnessF() < kDark)
        for (size_t i = first; i < mesh.edges.size(); ++i) mesh.edges[i].color = QColor(128, 128, 128);
    return true;
}

void Renderer::check(const QImage& hd, const QImage& gif, const parts::PartMetadata& meta, PartResult& r) const {
    r.checked = true;
    r.mask = compareMasks(hd, gif);
    if (!r.mask.ok())
        r.reasons << QStringLiteral("shape: overlap %1, box off %2 px, center off %3 px")
                         .arg(r.mask.iou, 0, 'f', 3)
                         .arg(r.mask.boxOffPx, 0, 'f', 0)
                         .arg(r.mask.centroidOffPx, 0, 'f', 2);
    for (qsizetype i = 0; i < meta.connections.size(); ++i) {
        const auto& c = meta.connections[i];
        ConnectionResult out;
        out.position = c.position;
        out.angle = c.angleDegrees;
        out.offStuds = distanceToOpaque(hd, kHdPxPerStud, c.position);
        out.gifOffStuds = distanceToOpaque(gif, kGifPxPerStud, c.position);
        if (!out.ok())
            r.reasons << QStringLiteral("connection %1: %2 studs from the picture (old picture: %3)")
                             .arg(i)
                             .arg(rounded(out.offStuds, 2))
                             .arg(rounded(out.gifOffStuds, 2));
        r.connections << out;
    }
    r.deltaE = meanColorDifference(hd, gif);
    for (const QString& wrong : wrongColors(hd, gif)) r.reasons << QStringLiteral("color: ") + wrong;
    r.seeThrough = seeThroughPixels(hd, gif);
    if (r.seeThrough >= kMaxSeeThroughPx)
        r.reasons << QStringLiteral("hole: see-through where the old picture is solid (%1 px)").arg(r.seeThrough);
    r.orientation = compareOrientation(hd, gif);
    if (!r.orientation.ok())
        r.reasons << QStringLiteral("orientation: matches better %1 (%2 against %3)")
                         .arg(r.orientation.turnedHow)
                         .arg(r.orientation.turned, 0, 'f', 3)
                         .arg(r.orientation.asIs, 0, 'f', 3);
}

PartResult Renderer::draw(const QString& xmlPath) {
    const QFileInfo info(xmlPath);
    PartResult r;
    r.key = info.completeBaseName();
    r.folder = QDir(options_.library).relativeFilePath(info.path());
    const auto skip = [&r](const QString& why) {
        r.reasons << why;
        return r;
    };

    const QByteArray xml = readFile(xmlPath);
    // The library's copy of this very file, not another part of the same name.
    // The part library knows "158-1.set" as "158-1".
    QString libraryKey = r.key;
    static const QString set = QStringLiteral(".set");
    if (libraryKey.endsWith(set, Qt::CaseInsensitive)) libraryKey.chop(set.size());
    const auto meta = library_.metadata(libraryKey);
    if (!meta) return skip(QStringLiteral("not a part BlueBrick can read, or a set of other parts"));
    for (const auto& d : meta->descriptions)
        if (r.name.isEmpty() || d.language == QLatin1String("en")) r.name = d.text;
    if (meta->kind == parts::PartKind::Group)
        return skip(QStringLiteral("a set of other parts: it is drawn from their pictures"));
    if (QFileInfo(meta->xmlFilePath) != info) return skip(QStringLiteral("another part has the same name"));
    const QString gifPath = info.path() + QLatin1Char('/') + r.key + QStringLiteral(".gif");
    if (!QFileInfo::exists(gifPath)) return skip(QStringLiteral("no .gif: BlueBrick never shows this part"));
    const QImage gif(gifPath);
    r.gifSize = gif.size();
    if (gif.isNull()) return skip(QStringLiteral("the .gif can't be read"));

    const Override over = overrides_.value(r.key.toLower());
    r.why = over.why;
    r.look = over.look;
    if (!over.skip.isEmpty()) return skip(over.skip);

    // "6399-1.train": a LEGO set, or a model from one.
    static const QRegularExpression ofSet(QStringLiteral("^\\d+-\\d+\\."));
    if (over.ldraw.isEmpty() && ofSet.match(r.key).hasMatch())
        return skip(QStringLiteral("a built LEGO set or a model from one, not a single part: it needs a model of the set"));

    bool named = false;
    const int nameColor = meta->colorCode.toInt(&named);
    const int color = over.color.value_or(nameColor);
    if (!named && !over.color) return skip(QStringLiteral("not an LDraw part number and color"));
    const QString file = over.ldraw.isEmpty() ? meta->partNumber.toLower() + QStringLiteral(".dat") : over.ldraw;
    if (ldraw_.resolve(file).isEmpty()) return skip(QStringLiteral("LDraw has no %1").arg(file));
    r.ldrawFile = file;
    r.ldrawTitle = titleOf(ldraw_, file);

    QString error;
    const QByteArray newXml = withPixelsPerStud(xml, &error);
    if (newXml.isEmpty()) return skip(error);

    r.status = Status::Failed;
    geom::Mesh mesh;
    const Placement at = over.place.value_or(placementFor(*meta));
    if (!add(file, color, at, mesh, r)) return r;
    for (const Override::Piece& piece : over.add)
        if (!add(piece.ldraw, piece.color.value_or(color), at.of(piece.at), mesh, r)) return r;
    // Rails that lie on loose sleepers get one at every end, as BlueBrick's
    // LDraw export adds them; the .gif shows them too.
    const QString sleeper = over.sleeper.value_or(meta->ldrawSleeper);
    if (!sleeper.isEmpty()) {
        const parts::PartMetadata sleeperMeta = library_.metadata(sleeper).value_or(parts::PartMetadata{});
        const qsizetype dot = sleeper.lastIndexOf(QLatin1Char('.'));
        bool ok = false;
        const int sleeperColor = sleeper.mid(dot + 1).toInt(&ok);
        if (sleeperMeta.partNumber.isEmpty() || dot < 1 || !ok) {
            r.reasons << QStringLiteral("unknown sleeper %1").arg(sleeper);
            return r;
        }
        const QString sleeperFile = sleeper.left(dot).toLower() + QStringLiteral(".dat");
        for (const auto& c : meta->connections) {
            geom::Mesh half;
            if (!add(sleeperFile, sleeperColor, placementFor(sleeperMeta, c.angleDegrees, c.position), half, r)) return r;
            cutPast(half, c.position, c.angleDegrees);
            mesh.tris.insert(mesh.tris.end(), half.tris.begin(), half.tris.end());
            mesh.edges.insert(mesh.edges.end(), half.edges.begin(), half.edges.end());
        }
    }

    import::RasterizeOptions opt = ui::geometryRasterOptions(kHdPxPerStud);
    opt.canvasStuds = canvasFor(gif.size());
    QImage hd = import::rasterizeMeshTopDown(mesh, opt).image;
    if (hd.size() != gif.size() * kScale) {
        r.reasons << QStringLiteral("the picture could not be drawn");
        return r;
    }

    // `hd` is what the importer would draw; the picture gets clear studs and
    // the heights too.
    const QRectF canvas = canvasFor(gif.size());
    const HeightMap heights = heightsOf(mesh, canvas, kHdPxPerStud);
    // A track's few studs stay as LDraw has them.
    if (const auto studs = studsOf(mesh, canvas, heights); studs.size() >= kMinPlateStuds && r.folder != QLatin1String("Track"))
        hd = outlineStuds(hd, studs, canvas);
    r.relief = reliefOf(mesh, canvas);
    if (over.heights && *over.heights != r.relief.kind) {
        r.relief.kind = *over.heights;
        if (r.relief.kind != Relief::Kind::Ramp) r.relief.uphill = Uphill::None;
    }
    QImage finished = hd;
    QStringList unseen;
    if (r.relief.kind != Relief::Kind::Level) {
        const QImage shaded = shadeRelief(hd, heights, r.relief);
        finished = shaded;
        drawArrows(finished, r.relief.uphill);
        if (options_.check) unseen = checkRelief(hd, shaded, finished, heights, r.relief);
        if (r.relief.kind == Relief::Kind::Ramp) {
            r.gifArrows = readOldArrows(gif, r.relief.uphill == Uphill::Right || r.relief.uphill == Uphill::Left);
            if (r.gifArrows != Uphill::None && r.gifArrows != r.relief.uphill)
                unseen << QStringLiteral("ramp: uphill is %1, the old picture's arrows point %2").arg(uphillId(r.relief.uphill), uphillId(r.gifArrows));
        }
    }

    const QByteArray png = pngOf(finished);
    const QString stem = options_.out + QLatin1Char('/') + r.folder + QLatin1Char('/') + r.key;
    if (png.isEmpty() || !QDir().mkpath(QFileInfo(stem).path()) || !writeFile(stem + QStringLiteral(".png"), png)
        || !writeFile(stem + QStringLiteral(".xml"), newXml)) {
        r.reasons << QStringLiteral("could not write %1.png and .xml").arg(stem);
        return r;
    }
    r.pngBytes = png.size();
    r.status = Status::Rendered;
    if (options_.check) {
        check(hd, gif, *meta, r);
        r.reasons << unseen;
    }
    return r;
}

}  // namespace

Placement placementFor(const parts::PartMetadata& meta, double orientation, QPointF centerStuds) {
    Placement p;
    p.angle = orientation + meta.ldrawAngle;
    p.offset = QPointF(centerStuds.x(), -centerStuds.y()) * kLduPerStud + turned(meta.ldrawTranslation, -orientation);
    p.height = meta.ldrawPreferredHeight;
    return p;
}

Placement Placement::of(const Placement& piece) const {
    return { angle + piece.angle, offset + turned(piece.offset, -angle), height + piece.height };
}

void place(const geom::Mesh& part, const Placement& at, geom::Mesh& out) {
    const double r = qDegreesToRadians(at.angle);
    const double c = std::cos(r), s = std::sin(r);
    // BlueBrick writes the matrix c 0 s / 0 1 0 / -s 0 c; then LDraw's y and
    // z point the other way in the rasterizer's frame.
    const auto turn = [&](const geom::Vec3& v) { return geom::Vec3{ c * v.x + s * v.z, -v.y, s * v.x - c * v.z }; };
    const geom::Vec3 move{ at.offset.x(), -at.height, -at.offset.y() };
    out.tris.reserve(out.tris.size() + part.tris.size());
    for (geom::Triangle t : part.tris) {
        for (auto& v : t.v) v = turn(v) + move;
        for (auto& n : t.n) n = turn(n);
        out.tris.push_back(t);
    }
    out.edges.reserve(out.edges.size() + part.edges.size());
    for (geom::Edge e : part.edges) {
        for (auto& v : e.v) v = turn(v) + move;
        out.edges.push_back(e);
    }
}

void cutPast(geom::Mesh& mesh, QPointF point, double angle) {
    const double r = qDegreesToRadians(angle);
    const double dx = std::cos(r), dz = std::sin(r);
    const QPointF at = point * kLduPerStud;
    const auto past = [&](const geom::Vec3& v) { return (v.x - at.x()) * dx + (v.z - at.y()) * dz; };
    const auto between = [](const geom::Vec3& a, const geom::Vec3& b, double t) { return a + (b - a) * t; };
    std::vector<geom::Triangle> tris;
    tris.reserve(mesh.tris.size());
    for (const geom::Triangle& t : mesh.tris) {
        // The triangle's corners on this side, and where its sides cross.
        std::vector<geom::Vec3> keep;
        for (size_t i = 0; i < 3; ++i) {
            const geom::Vec3 &a = t.v[i], &b = t.v[(i + 1) % 3];
            const double pa = past(a), pb = past(b);
            if (pa <= 0) keep.push_back(a);
            if ((pa < 0 && pb > 0) || (pa > 0 && pb < 0)) keep.push_back(between(a, b, pa / (pa - pb)));
        }
        for (size_t i = 2; i < keep.size(); ++i) {
            geom::Triangle piece = t;
            piece.v[0] = keep[0];
            piece.v[1] = keep[i - 1];
            piece.v[2] = keep[i];
            tris.push_back(piece);
        }
    }
    mesh.tris = std::move(tris);
    std::vector<geom::Edge> edges;
    edges.reserve(mesh.edges.size());
    for (geom::Edge e : mesh.edges) {
        const double pa = past(e.v[0]), pb = past(e.v[1]);
        if (pa > 0 && pb > 0) continue;
        if (pa > 0) e.v[0] = between(e.v[0], e.v[1], pa / (pa - pb));
        else if (pb > 0) e.v[1] = between(e.v[0], e.v[1], pa / (pa - pb));
        edges.push_back(e);
    }
    mesh.edges = std::move(edges);
}

QRectF canvasFor(QSize gifSize) {
    const QSizeF studs = QSizeF(gifSize) / kGifPxPerStud;
    return { QPointF(-studs.width() / 2.0, -studs.height() / 2.0), studs };
}

QByteArray withPixelsPerStud(const QByteArray& xml, QString* error) {
    if (findOutsideComments(xml, "<PixelsPerStud") >= 0) {
        fail(error, QStringLiteral("the XML has <PixelsPerStud> already"));
        return {};
    }
    // After the description, where the importer writes it.
    static const QByteArray endTag("</Description>");
    const qsizetype found = findOutsideComments(xml, endTag);
    if (found < 0) {
        fail(error, QStringLiteral("the XML has no <Description>"));
        return {};
    }
    const qsizetype lineStart = xml.lastIndexOf('\n', found) + 1;
    qsizetype indentEnd = lineStart;
    while (indentEnd < found && (xml[indentEnd] == ' ' || xml[indentEnd] == '\t')) ++indentEnd;
    const QByteArray indent = xml.mid(lineStart, indentEnd - lineStart);

    const qsizetype after = found + endTag.size();
    const qsizetype newline = xml.indexOf('\n', after);
    const bool crlf = newline > 0 && xml[newline - 1] == '\r';
    const QByteArray eol = crlf ? "\r\n" : "\n";
    const QByteArray element = indent + "<PixelsPerStud>" + QByteArray::number(kHdPxPerStud) + "</PixelsPerStud>";
    QByteArray out = xml;
    if (newline >= 0 && xml.mid(after, newline - after).trimmed().isEmpty()) out.insert(newline + 1, element + eol);
    else out.insert(after, eol + element);
    return out;
}

std::optional<Overrides> readOverrides(const QByteArray& json, QString* error) {
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (!doc.isObject() || !doc.object().value(QStringLiteral("parts")).isObject()) {
        fail(error, parse.error != QJsonParseError::NoError ? parse.errorString() : QStringLiteral("no \"parts\" object"));
        return std::nullopt;
    }
    // A placement's own fields; false when `name` isn't one of them.
    const auto placeField = [](Placement& at, const QString& name, const QJsonValue& v) {
        if (!v.isDouble()) return false;
        if (name == QLatin1String("angle")) at.angle = v.toDouble();
        else if (name == QLatin1String("x")) at.offset.setX(v.toDouble());
        else if (name == QLatin1String("z")) at.offset.setY(v.toDouble());
        else if (name == QLatin1String("height")) at.height = v.toDouble();
        else return false;
        return true;
    };
    const auto readPieces = [&](const QJsonArray& list, QVector<Override::Piece>& to) {
        for (const auto& v : list) {
            Override::Piece piece;
            const QJsonObject fields = v.toObject();
            for (auto f = fields.begin(); f != fields.end(); ++f) {
                if (f.key() == QLatin1String("ldraw") && f.value().isString()) piece.ldraw = f.value().toString();
                else if (f.key() == QLatin1String("color") && f.value().isDouble()) piece.color = f.value().toInt();
                else if (!placeField(piece.at, f.key(), f.value())) return false;
            }
            if (piece.ldraw.isEmpty()) return false;
            to << piece;
        }
        return !list.isEmpty();
    };
    Overrides out;
    const QJsonObject all = doc.object().value(QStringLiteral("parts")).toObject();
    for (auto part = all.begin(); part != all.end(); ++part) {
        Override o;
        const QJsonObject fields = part.value().toObject();
        Placement at;
        bool placed = false;
        const auto read = [&](const QString& name, const QJsonValue& v) {
            if (placeField(at, name, v)) {
                placed = true;
                return true;
            }
            if (name == QLatin1String("add")) return v.isArray() && readPieces(v.toArray(), o.add);
            if (name == QLatin1String("color")) {
                o.color = v.toInt();
                return v.isDouble();
            }
            const QString text = v.toString();
            if (name == QLatin1String("ldraw")) o.ldraw = text;
            else if (name == QLatin1String("skip")) o.skip = text;
            else if (name == QLatin1String("why")) o.why = text;
            else if (name == QLatin1String("look")) o.look = text;
            else if (name == QLatin1String("sleeper")) o.sleeper = text;
            else if (name == QLatin1String("heights")) {
                for (const auto kind : { Relief::Kind::Level, Relief::Kind::Raised, Relief::Kind::Ramp })
                    if (text == reliefId(kind)) o.heights = kind;
                return o.heights.has_value();
            } else return false;
            return v.isString();
        };
        for (auto f = fields.begin(); f != fields.end(); ++f)
            if (!read(f.key(), f.value())) {
                fail(error, QStringLiteral("%1: \"%2\" is not a field, or its value is wrong").arg(part.key(), f.key()));
                return std::nullopt;
            }
        const bool changes = !o.ldraw.isEmpty() || !o.add.isEmpty() || o.heights.has_value();
        if (fields.isEmpty() || (!o.skip.isEmpty() && changes)) {
            fail(error, QStringLiteral("%1: nothing to do, or both drawn and skipped").arg(part.key()));
            return std::nullopt;
        }
        if (changes && o.why.isEmpty()) {
            fail(error, QStringLiteral("%1: no \"why\"").arg(part.key()));
            return std::nullopt;
        }
        if (placed) o.place = at;
        out.insert(part.key().toLower(), o);
    }
    return out;
}

int Report::count(Status status) const {
    return int(std::count_if(parts.cbegin(), parts.cend(), [&](const PartResult& p) { return p.status == status; }));
}

QJsonObject Report::toJson() const {
    struct Totals {
        int rendered = 0, passed = 0, failed = 0, skipped = 0;
        qint64 bytes = 0;
    };
    QMap<QString, Totals> folders;
    QJsonArray list;
    for (const PartResult& p : parts) {
        Totals& t = folders[p.folder];
        t.bytes += p.pngBytes;
        if (p.status == Status::Rendered) ++t.rendered;
        if (p.status == Status::Skipped) ++t.skipped;
        else if (p.reasons.isEmpty()) ++t.passed;
        else ++t.failed;

        QJsonObject o{ { QStringLiteral("part"), p.key },
                       { QStringLiteral("folder"), p.folder },
                       { QStringLiteral("name"), p.name },
                       { QStringLiteral("status"), statusId(p.status) },
                       { QStringLiteral("reasons"), QJsonArray::fromStringList(p.reasons) } };
        if (!p.ldrawFile.isEmpty()) {
            o[QStringLiteral("ldraw")] = p.ldrawFile;
            o[QStringLiteral("ldrawTitle")] = p.ldrawTitle;
        }
        if (!p.why.isEmpty()) o[QStringLiteral("why")] = p.why;
        if (!p.look.isEmpty()) o[QStringLiteral("look")] = p.look;
        if (p.gifSize.isValid()) o[QStringLiteral("gif")] = QJsonArray{ p.gifSize.width(), p.gifSize.height() };
        if (p.pngBytes > 0) o[QStringLiteral("pngBytes")] = p.pngBytes;
        if (p.relief.kind != Relief::Kind::Level) {
            QJsonObject heights{ { QStringLiteral("kind"), reliefId(p.relief.kind) },
                                 { QStringLiteral("riseLdu"), rounded(p.relief.riseLdu, 0) },
                                 { QStringLiteral("riseBricks"), rounded(p.relief.riseLdu / 24.0, 1) } };
            if (p.relief.kind == Relief::Kind::Ramp) {
                heights[QStringLiteral("uphill")] = uphillId(p.relief.uphill);
                heights[QStringLiteral("oldArrows")] = uphillId(p.gifArrows);
            }
            o[QStringLiteral("heights")] = heights;
        }
        if (p.checked) {
            QJsonArray connections;
            for (const auto& c : p.connections)
                connections << QJsonObject{ { QStringLiteral("x"), c.position.x() },
                                            { QStringLiteral("y"), c.position.y() },
                                            { QStringLiteral("angle"), c.angle },
                                            { QStringLiteral("off"), rounded(c.offStuds, 3) },
                                            { QStringLiteral("gifOff"), rounded(c.gifOffStuds, 3) },
                                            { QStringLiteral("ok"), c.ok() } };
            o[QStringLiteral("check")] = QJsonObject{
                { QStringLiteral("passed"), p.reasons.isEmpty() },
                { QStringLiteral("iou"), rounded(p.mask.iou, 4) },
                { QStringLiteral("boxOffPx"), p.mask.boxOffPx },
                { QStringLiteral("centroidOffPx"), rounded(p.mask.centroidOffPx, 3) },
                { QStringLiteral("seeThroughPx"), p.seeThrough },
                { QStringLiteral("deltaE"), rounded(p.deltaE, 2) },
                { QStringLiteral("match"), rounded(p.orientation.asIs, 4) },
                { QStringLiteral("matchTurned"), rounded(p.orientation.turned, 4) },
                { QStringLiteral("turnedHow"), p.orientation.turnedHow },
                { QStringLiteral("connections"), connections },
            };
        }
        list << o;
    }
    QJsonObject totals;
    for (auto it = folders.cbegin(); it != folders.cend(); ++it)
        totals[it.key()] = QJsonObject{ { QStringLiteral("rendered"), it->rendered },
                                        { QStringLiteral("passed"), it->passed },
                                        { QStringLiteral("failed"), it->failed },
                                        { QStringLiteral("skipped"), it->skipped },
                                        { QStringLiteral("pngBytes"), it->bytes } };
    return { { QStringLiteral("ldraw"), ldrawVersion },
             { QStringLiteral("credit"), QStringLiteral("Rendered from the LDraw Parts Library, ldraw.org, CC BY 2.0 and CC BY 4.0") },
             { QStringLiteral("folders"), totals },
             { QStringLiteral("parts"), list } };
}

Report run(const Options& given) {
    Report report;
    // The part library gives absolute paths, whatever it was given.
    Options options = given;
    if (!given.library.isEmpty()) options.library = QFileInfo(given.library).absoluteFilePath();
    if (!QFileInfo(options.library).isDir()) report.error = QStringLiteral("no library folder %1").arg(options.library);
    else if (!import::LDrawLibrary(options.ldraw).looksValid())
        report.error = QStringLiteral("%1 is not an LDraw library (LDConfig.ldr and parts/)").arg(options.ldraw);
    else if (options.out.isEmpty() || overlap(options.library, options.out) || overlap(options.ldraw, options.out))
        report.error = QStringLiteral("the output folder must be outside the libraries read");
    if (!report.error.isEmpty()) return report;

    Overrides overrides;
    if (!options.overrides.isEmpty()) {
        QString why;
        const auto read = readOverrides(readFile(options.overrides), &why);
        if (!read) {
            report.error = QStringLiteral("%1: %2").arg(options.overrides, why);
            return report;
        }
        overrides = *read;
    }

    QStringList files;
    const QStringList folders = options.folders.isEmpty() ? QStringList{ QString() } : options.folders;
    for (const QString& folder : folders) {
        const QString dir = QDir(options.library).filePath(folder);
        if (!QFileInfo(dir).isDir()) {
            report.error = QStringLiteral("no folder %1 in the library").arg(folder);
            return report;
        }
        QDirIterator it(dir, { QStringLiteral("*.xml") }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            // A package's config folder has no parts in it.
            if (QFileInfo(file).dir().dirName() != QLatin1String("config")) files << file;
        }
    }
    QSet<QString> wanted;
    for (const QString& p : options.parts) wanted.insert(p.toLower());
    if (!wanted.isEmpty())
        files.removeIf([&](const QString& f) { return !wanted.contains(QFileInfo(f).completeBaseName().toLower()); });
    files.removeDuplicates();
    files.sort(Qt::CaseInsensitive);

    report.ldrawVersion = versionOf(options.ldraw);
    Renderer renderer(options, overrides);
    for (const QString& f : files) report.parts << renderer.draw(f);

    const QDir out(options.out);
    if (!out.mkpath(QStringLiteral("review"))
        || !writeFile(out.filePath(QStringLiteral("report.json")), QJsonDocument(report.toJson()).toJson())
        || !writeFile(out.filePath(QStringLiteral("review/index.html")), contactSheet(report, options.library, options.out)))
        report.error = QStringLiteral("could not write the report to %1").arg(options.out);
    return report;
}

}  // namespace bld::hdrender
