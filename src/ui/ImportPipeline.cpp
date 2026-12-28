#include "ImportPipeline.h"

#include "BackgroundTask.h"
#include "MapViewInternal.h"
#include "../core/OriginalFiles.h"
#include "../core/LayerBrick.h"
#include "../core/Map.h"
#include "../import/ImportConnections.h"
#include "../import/StockModel.h"
#include "../import/ldd/LDDAssets.h"
#include "../import/ldd/LDDLDrawMapping.h"
#include "../import/ldd/LDDMaterials.h"
#include "../import/ldd/LDDMeshBuilder.h"
#include "../import/ldd/LDDReader.h"
#include "../import/ldraw/LDrawLibrary.h"
#include "../import/ldraw/LDrawMeshBuilder.h"
#include "../import/ldraw/LDrawMeshLoader.h"
#include "../import/ldraw/LDrawPalette.h"
#include "../import/ldraw/LDrawRasterize.h"
#include "../import/ldraw/LDrawReader.h"
#include "../import/mesh/MeshRasterize.h"
#include "../import/studio/StudioReader.h"
#include "../parts/PartsLibrary.h"
#include "../rendering/SceneBuilder.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QHash>
#include <QLineF>
#include <QPainter>
#include <QRegularExpression>
#include <QSizeF>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <memory>

namespace bld::ui {

namespace {

// lupdate reads the context from Q_DECLARE_TR_FUNCTIONS; call Text::tr().
struct Text { Q_DECLARE_TR_FUNCTIONS(bld::ui::ImportPipeline) };

enum class Format { LDraw, Studio, LDD };

Format formatOf(const QString& path) {
    const QString lower = path.toLower();
    if (lower.endsWith(QStringLiteral(".io"))) return Format::Studio;
    if (lower.endsWith(QStringLiteral(".lxf")) || lower.endsWith(QStringLiteral(".lxfml"))) return Format::LDD;
    return Format::LDraw;
}

}  // namespace

import::RasterizeOptions geometryRasterOptions(int pxPerStud) {
    import::RasterizeOptions opt;
    // Rendered at pxPerStud (32 by default, 4x the map's 8) so studs and
    // prints stay sharp when zoomed; the part XML's <PixelsPerStud> tells
    // the map to scale it back to the right footprint. ssaa 4 = rendered
    // internally at 128 px/stud and smoothly downsampled.
    opt.pxPerStud = pxPerStud;
    opt.marginPx  = 0;
    opt.ssaa      = 4;
    opt.wireframe = true;
    return opt;
}

namespace {

void fillFromRaster(PreparedPart& out, const import::RasterizeResult& rast, geom::Mesh&& mesh) {
    out.lookSource = std::make_shared<LookSource>(LookSource{ std::move(mesh), rast.image, rast.spriteStuds });
    out.drawnSize = rast.image.size();
    out.sprite      = rast.image;
    out.widthStuds  = static_cast<int>(std::lround(rast.spriteStuds.width()));
    out.heightStuds = static_cast<int>(std::lround(rast.spriteStuds.height()));
    out.snapMargin  = rast.snapMargin;
    out.contentStuds = rast.meshBoundsXZ.translated(-rast.spriteStuds.topLeft());
    out.baseOnGrid  = rast.baseOnGrid;
}

// Model -> BlueBrick placement -> free connection ends, relative to the
// sprite centre `originStuds`.
void addConnections(PreparedPart& out, const import::LDrawReadResult& ldrawRead,
                    parts::PartsLibrary& parts, QPointF originStuds,
                    const import::LDrawLibrary* ldraw, import::LDrawMeshLoader* loader) {
    auto placed = import::toBlueBrickMap(ldrawRead, &parts, ldraw, loader);
    out.connections = import::externalConnections(*placed, parts, originStuds);
}

// Real LDraw geometry through the user's LDraw library.
PreparedPart fromLDrawGeometry(PreparedPart out, const import::LDrawReadResult& read,
                               const ImportSettings& settings, parts::PartsLibrary& parts,
                               const HeavyRunner& runHeavy) {
    import::LDrawLibrary lib(settings.ldrawLibrary);
    // Parts that came with the model (a Studio file's CustomParts).
    lib.setOverlayDirs(read.extraPartDirs);
    import::LDrawPalette palette;
    palette.loadFromLDConfig(QDir(settings.ldrawLibrary).absoluteFilePath(QStringLiteral("LDConfig.ldr")));
    import::LDrawMeshLoader loader(lib, palette);
    import::BakedModel baked;
    import::RasterizeResult rast;
    const bool finished = runHeavy(Text::tr("Importing %1…").arg(QFileInfo(out.source).fileName()),
        [&](CancelToken& cancel) {
            baked = import::bakeMeshFromLDraw(read, loader, palette);
            if (cancel.requested() || baked.mesh.tris.empty()) return;
            rast = import::rasterizeMeshTopDown(baked.mesh, geometryRasterOptions(settings.pxPerStud));
        });
    if (!finished) { out.cancelled = true; out.error = Text::tr("Import canceled."); return out; }
    out.warnings = friendlyImportWarnings(read.warnings + baked.errors, false);
    out.stats.ldrawResolved = baked.resolvedRefs;
    out.stats.unresolved    = baked.unresolvedRefs;
    // Parts there are, but no picture: numbers no model has (a damaged file).
    if (baked.tooBig || (!baked.mesh.tris.empty() && rast.image.isNull())) {
        out.error = Text::tr("This model is too big to draw, or its file is damaged.");
        return out;
    }
    if (baked.mesh.tris.empty() || rast.image.isNull()) {
        out.error = Text::tr("The LDraw library at %1 has no geometry for any part in this model.")
                        .arg(settings.ldrawLibrary);
        return out;
    }
    fillFromRaster(out, rast, std::move(baked.mesh));
    if (rast.coarser) out.warnings << Text::tr("There is so much in this model that its picture is less detailed.");
    out.stockGuess = import::stockGuessFor(read, rast.meshBoundsXZ, rast.spriteStuds);
    addConnections(out, read, parts, rast.spriteStuds.center(), &lib, &loader);
    return out;
}

// No LDraw library: composite the BlueBrickParts sprites of the parts the
// library knows, at the library's native 8 px/stud. GUI thread only.
PreparedPart fromBlueBrickParts(PreparedPart out, const import::LDrawReadResult& read,
                                parts::PartsLibrary& parts) {
    constexpr double kPx = rendering::SceneBuilder::kPixelsPerStud;
    auto model = import::toBlueBrickMap(read, &parts);
    const auto& bricks = static_cast<const core::LayerBrick&>(*model->layers().front()).bricks;
    for (const auto& b : bricks) {
        (parts.metadata(b.partNumber) ? out.stats.ldrawResolved : out.stats.unresolved)++;
    }

    const parts::PartsLibrary::WithoutHd ownPictures(parts);  // it becomes the part's picture
    QGraphicsScene scene;
    rendering::SceneBuilder renderer(scene, parts);
    if (out.stats.ldrawResolved > 0) renderer.build(*model);
    // Keep only the brick sprites: SceneBuilder also adds connection
    // dots, hulls and labels according to the user's View settings, and
    // hidden ones still count towards itemsBoundingRect().
    QRectF bounds;
    for (QGraphicsItem* it : scene.items()) {
        if (it->parentItem() || !detail::isBrickItem(it)) {
            it->setVisible(false);
            continue;
        }
        // The pixmap itself, not boundingRect(): smooth-transformed
        // pixmap items pad that by half a pixel on every side.
        if (auto* pm = qgraphicsitem_cast<QGraphicsPixmapItem*>(it)) {
            bounds |= pm->mapRectToScene(QRectF(pm->offset(), pm->pixmap().deviceIndependentSize()));
        } else {
            bounds |= it->sceneBoundingRect();
        }
    }
    if (bounds.isEmpty() && !read.primitives.empty()) {
        // Only inline geometry (e.g. a hand-written .ldr): draw that.
        const QImage prim = import::rasterizeTopDown(read);
        if (!prim.isNull()) {
            auto* item = scene.addPixmap(QPixmap::fromImage(prim));
            item->setOffset(-prim.width() / 2.0, -prim.height() / 2.0);
            bounds = item->sceneBoundingRect();
        }
    }
    if (bounds.isEmpty()) {
        out.error = out.stats.unresolved > 0
            ? Text::tr("None of the %1 parts in this model are in the parts library. "
                 "Set an LDraw library in Settings › Bringing in models to draw any part.").arg(out.stats.unresolved)
            : Text::tr("The model is empty.");
        return out;
    }

    // Pad to whole studs around the model's centre, rendered 1:1.
    const QPointF c = bounds.center();
    out.widthStuds  = std::max(1, static_cast<int>(std::ceil(bounds.width()  / kPx - 0.05)));
    out.heightStuds = std::max(1, static_cast<int>(std::ceil(bounds.height() / kPx - 0.05)));
    out.contentStuds = QRectF((out.widthStuds - bounds.width() / kPx) / 2.0, (out.heightStuds - bounds.height() / kPx) / 2.0,
                              bounds.width() / kPx, bounds.height() / kPx);
    const QRectF canvas(c.x() - out.widthStuds * kPx / 2.0, c.y() - out.heightStuds * kPx / 2.0,
                        out.widthStuds * kPx, out.heightStuds * kPx);
    out.sprite = QImage(static_cast<int>(canvas.width()), static_cast<int>(canvas.height()),
                        QImage::Format_ARGB32_Premultiplied);
    out.sprite.fill(Qt::transparent);
    {
        QPainter p(&out.sprite);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        scene.render(&p, QRectF(QPointF(0, 0), canvas.size()), canvas);
    }
    out.connections = import::externalConnections(*model, parts, c / kPx);
    // The parts' own places, in the frame the sprites were laid out in.
    out.stockGuess = import::stockGuessFor(read, QRectF(bounds.topLeft() / kPx, bounds.size() / kPx), QRectF(canvas.topLeft() / kPx, canvas.size() / kPx));
    return out;
}

// LDD's own geometry from its brick database.
PreparedPart fromLDDGeometry(PreparedPart out, const import::LDrawReadResult& read,
                             const import::LDDAssets& assets, const import::LDDLDrawMapping* mapping,
                             const ImportSettings& settings, parts::PartsLibrary& parts,
                             const HeavyRunner& runHeavy) {
    import::LDDMaterials materials;
    materials.loadFromBytes(assets.read(QStringLiteral("Materials.xml")));
    import::LDDLDrawBakedModel baked;
    import::RasterizeResult rast;
    const bool finished = runHeavy(Text::tr("Importing %1…").arg(QFileInfo(out.source).fileName()),
        [&](CancelToken& cancel) {
            import::LDDMeshBuilder builder;
            builder.setAssets(&assets);
            builder.setMaterials(&materials);
            baked = builder.bake(read);
            if (cancel.requested() || baked.mesh.tris.empty()) return;
            rast = import::rasterizeMeshTopDown(baked.mesh, geometryRasterOptions(settings.pxPerStud));
        });
    if (!finished) { out.cancelled = true; out.error = Text::tr("Import canceled."); return out; }
    out.warnings = friendlyImportWarnings(baked.errors, true);
    out.stats.lddRendered = baked.rendered;
    out.stats.unresolved  = baked.skipped;
    if (baked.tooBig || (!baked.mesh.tris.empty() && rast.image.isNull())) {
        out.error = Text::tr("This model is too big to draw, or its file is damaged.");
        return out;
    }
    if (baked.mesh.tris.empty() || rast.image.isNull()) {
        out.error = Text::tr("LDD's brick database (%1) has no geometry for this model.").arg(assets.source());
        return out;
    }
    fillFromRaster(out, rast, std::move(baked.mesh));
    if (rast.coarser) out.warnings << Text::tr("There is so much in this model that its picture is less detailed.");
    // Part numbers the truck guess knows: LDraw's, through ldraw.xml.
    out.stockGuess = import::stockGuessFor(mapping ? mapping->toLDraw(read) : read, rast.meshBoundsXZ, rast.spriteStuds);
    // Snap points need LDraw part numbers: go through ldraw.xml. The LDD
    // mesh frame (+Y up, image y = LDD z) and the converted LDraw model's
    // top-down frame (y = -LDraw z = LDD z) line up.
    if (mapping) {
        std::unique_ptr<import::LDrawLibrary> lib;
        std::unique_ptr<import::LDrawPalette> palette;
        std::unique_ptr<import::LDrawMeshLoader> loader;
        if (!settings.ldrawLibrary.isEmpty()) {
            lib = std::make_unique<import::LDrawLibrary>(settings.ldrawLibrary);
            if (lib->looksValid()) {
                palette = std::make_unique<import::LDrawPalette>();
                loader = std::make_unique<import::LDrawMeshLoader>(*lib, *palette);
            } else {
                lib.reset();
            }
        }
        addConnections(out, mapping->toLDraw(read), parts, rast.spriteStuds.center(),
                       lib.get(), loader.get());
    }
    return out;
}

}  // namespace

QStringList friendlyImportWarnings(const QStringList& raw, bool fromLdd) {
    static const QRegularExpression missing(QStringLiteral("^Unresolved (?:part|subfile) (.+)$"));
    static const QRegularExpression noGeometry(QStringLiteral("^(?:missing \\.g for designID|bad \\.g for) ([^:]+)(?::.*)?$"));
    static const QRegularExpression cantOpen(QStringLiteral("^Could not open (.+)$"));
    QStringList order; // missing parts, first seen first
    QHash<QString, int> times;
    QStringList noGeo;
    QHash<QString, int> noGeoTimes;
    QStringList other;
    QHash<QString, int> otherTimes;
    for (const QString& w : raw) {
        if (const auto m = missing.match(w); m.hasMatch()) {
            const QString part = m.captured(1).trimmed();
            const QString key = part.toLower();
            if (!times.contains(key)) order << part;
            ++times[key];
        } else if (const auto g = noGeometry.match(w); g.hasMatch()) {
            const QString id = g.captured(1).trimmed();
            if (!noGeoTimes.contains(id)) noGeo << id;
            ++noGeoTimes[id];
        } else {
            QString line = w;
            if (const auto c = cantOpen.match(w); c.hasMatch())
                line = Text::tr("Couldn’t open %1.").arg(c.captured(1));
            if (!otherTimes.contains(line)) other << line;
            ++otherTimes[line];
        }
    }
    const auto named = [](const QStringList& names, const QHash<QString, int>& count, bool fold) {
        constexpr int kShown = 8;
        QStringList shown;
        for (qsizetype i = 0; i < names.size() && i < kShown; ++i) {
            const int n = count.value(fold ? names[i].toLower() : names[i]);
            shown << (n > 1 ? Text::tr("%1 (%n times)", nullptr, n).arg(names[i]) : names[i]);
        }
        QString list = shown.join(QStringLiteral(", "));
        if (names.size() > kShown)
            list +=
                QLatin1Char(' ') + Text::tr("and %n more", nullptr, static_cast<int>(names.size() - kShown));
        return list;
    };
    QStringList out;
    if (!order.isEmpty()) {
        out << Text::tr("%n part(s) aren’t in your LDraw library, so they’re left out of the picture: %1.",
                        nullptr, static_cast<int>(order.size()))
                   .arg(named(order, times, true));
        out << (fromLdd
                    ? Text::tr(
                          "A newer LDD → LDraw mapping (ldraw.xml) in Settings › Bringing in models may know them.")
                    : Text::tr("A newer LDraw library, set in Settings › Bringing in models, may have them."));
    }
    if (!noGeo.isEmpty())
        out << Text::tr("LDD has no shape for %n brick(s), so they’re left out: %1.", nullptr,
                        static_cast<int>(noGeo.size()))
                   .arg(named(noGeo, noGeoTimes, false));
    for (const QString& line : std::as_const(other)) {
        const int n = otherTimes.value(line);
        out << (n > 1 ? Text::tr("%1 (%n times)", nullptr, n).arg(line) : line);
    }
    return out;
}

StudioInstall findStudioInstall(const QStringList& roots) {
    QStringList where = roots;
    if (where.isEmpty()) {
        const QString studio = QStringLiteral("Studio 2.0");
        for (const char* var : { "ProgramFiles", "ProgramW6432", "ProgramFiles(x86)" }) {
            const QString dir = qEnvironmentVariable(var);
            if (!dir.isEmpty()) where << QDir(dir).filePath(studio);
        }
        where << QStringLiteral("C:/Program Files/Studio 2.0") << QStringLiteral("/Applications/Studio 2.0")
              << QDir::home().filePath(QStringLiteral("Applications/Studio 2.0"));
        // Under Wine on Linux.
        const QString prefix =
            qEnvironmentVariable("WINEPREFIX", QDir::home().filePath(QStringLiteral(".wine")));
        where << QDir(prefix).filePath(QStringLiteral("drive_c/Program Files/Studio 2.0"))
              << QDir(prefix).filePath(QStringLiteral("drive_c/Program Files (x86)/Studio 2.0"));
    }
    StudioInstall found;
    for (const QString& root : std::as_const(where)) {
        const QDir dir(root);
        if (found.ldrawLibrary.isEmpty()
            && QFileInfo::exists(dir.filePath(QStringLiteral("ldraw/LDConfig.ldr"))))
            found.ldrawLibrary = QDir::cleanPath(dir.filePath(QStringLiteral("ldraw")));
        if (found.ldrawXml.isEmpty() && QFileInfo::exists(dir.filePath(QStringLiteral("data/ldraw.xml"))))
            found.ldrawXml = QDir::cleanPath(dir.filePath(QStringLiteral("data/ldraw.xml")));
        if (!found.ldrawLibrary.isEmpty() && !found.ldrawXml.isEmpty()) break;
    }
    return found;
}

namespace {

// The model's part with its plain picture.
PreparedPart preparePlain(const QString& path, const ImportSettings& settings,
                          parts::PartsLibrary& parts, const HeavyRunner& runHeavy) {
    PreparedPart out;
    out.source = path;
    const Format format = formatOf(path);
    out.kindLabel = format == Format::Studio ? Text::tr("Studio import")
                  : format == Format::LDD    ? Text::tr("LDD import")
                                             : Text::tr("LDraw import");

    if (!QFileInfo::exists(path)) {
        out.error = Text::tr("The file isn't there any more.");
        return out;
    }
    import::LDrawReadResult read = format == Format::Studio ? import::readStudioIo(path)
                                 : format == Format::LDD    ? import::readLDD(path)
                                                            : import::readLDraw(path);
    if (!read.ok) {
        out.error = Text::tr("Could not read %1: %2").arg(QFileInfo(path).fileName(), read.error);
        return out;
    }
    if (read.parts.empty() && read.primitives.empty()) {
        out.error = Text::tr("The model is empty.");
        return out;
    }
    out.title = read.title.trimmed();
    out.designer = read.author;

    if (format == Format::LDD) {
        import::LDDAssets assets;
        assets.open(settings.lddPath);
        import::LDDLDrawMapping mapping;
        const QString xml = !settings.lddLdrawXml.isEmpty() ? settings.lddLdrawXml
                                                             : assets.ldrawXmlPath();
        const bool haveMapping = !xml.isEmpty() && mapping.loadFromFile(xml);
        if (assets.isOpen()) {
            // Even without an ldraw.xml the built-in track table finds snap points.
            return fromLDDGeometry(out, read, assets, &mapping,
                                   settings, parts, runHeavy);
        }
        // No brick database: the LDraw model LDD itself would export, through
        // ldraw.xml. Without one, only the built-in track table maps parts,
        // so compose from the parts library (track then still snaps).
        read = mapping.toLDraw(read);
        if (!haveMapping) return fromBlueBrickParts(out, read, parts);
    }

    // Studio files use Studio's own LDraw library when one is set (it has
    // Studio-only parts), else the regular one.
    ImportSettings geometry = settings;
    if (format == Format::Studio && import::LDrawLibrary(settings.studioLibrary).looksValid()) {
        geometry.ldrawLibrary = settings.studioLibrary;
    }
    if (!read.lddAxes && import::LDrawLibrary(geometry.ldrawLibrary).looksValid()) {
        return fromLDrawGeometry(out, read, geometry, parts, runHeavy);
    }
    return fromBlueBrickParts(out, read, parts);
}

}  // namespace

PreparedPart prepareImport(const QString& path, const ImportSettings& settings,
                           parts::PartsLibrary& parts, const HeavyRunner& runHeavy) {
    PreparedPart out = preparePlain(path, settings, parts, runHeavy);
    if (out.ok() && settings.look.any() && !setImportLook(out, settings.look, runHeavy)) {
        out.cancelled = true;
        out.error = Text::tr("Import canceled.");
    }
    if (!settings.changeLook || !out.ok()) out.lookSource.reset();
    return out;
}

bool setImportLook(PreparedPart& part, import::ImportLook look, const HeavyRunner& runHeavy) {
    const std::shared_ptr<const LookSource> from = part.lookSource;
    if (!from) return true;
    look.heightShading = look.heightShading && import::canShadeHeights(from->plain.size());
    if (look == part.look) return true;
    QImage picture = from->plain;
    if (look.any()
        && !runHeavy(Text::tr("Drawing the picture…"), [&](CancelToken&) {
               picture = import::withLook(from->plain, from->mesh, from->canvas, look);
           }))
        return false;
    part.look = look;
    part.sprite = part.quarterTurns ? picture.transformed(QTransform().rotate(90.0 * part.quarterTurns)) : picture;
    return true;
}

import::ImportLook missingLook(const PreparedPart& part, import::ImportLook look) {
    return { look.studOutlines && !part.look.studOutlines, look.heightShading && !part.look.heightShading };
}

QString whyNoLook(const PreparedPart& part) {
    if (!part.drawnSize.isEmpty()) return {};
    return Text::tr("This model is put together from the pictures of its parts, which say nothing about studs or "
                    "heights. With an LDraw library, set in Settings › Bringing in models, it can have both.");
}

QString whyNoShading(const PreparedPart& part) {
    if (part.drawnSize.isEmpty()) return whyNoLook(part);
    if (import::canShadeHeights(part.drawnSize)) return {};
    return Text::tr("No shading for this model: it’s bigger than 200 × 200 studs, and shading it would need too much memory.");
}

PreparedPart alignPart(const PreparedPart& part, ImportAlign align, QPointF nudgeStuds) {
    PreparedPart out = part;
    out.align = align;
    out.nudgeStuds = nudgeStuds;
    if (part.sprite.isNull() || part.widthStuds <= 0 || part.heightStuds <= 0 || part.contentStuds.isEmpty()) return out;
    // Where the model's bounds start, before the nudge.
    QPointF shift;
    constexpr double kSlack = 0.05;
    if (align == ImportAlign::BoundingBox || (align == ImportAlign::BottomLayer && !part.baseOnGrid)) {
        const QSizeF c = part.contentStuds.size();
        const QPointF centred((std::max(1.0, std::ceil(c.width() - kSlack)) - c.width()) / 2.0,
                              (std::max(1.0, std::ceil(c.height() - kSlack)) - c.height()) / 2.0);
        shift = centred - part.contentStuds.topLeft();
    }
    shift += nudgeStuds;
    if (shift.isNull()) return out;

    // The old sprite, moved by `shift`, re-cut to whole studs around what it
    // shows. Whole-stud moves change nothing: the grid is the same.
    const QRectF content = part.contentStuds.translated(shift);
    const QPointF origin(std::floor(content.left() + kSlack), std::floor(content.top() + kSlack));  // new top-left
    out.widthStuds = std::max(1, static_cast<int>(std::ceil(content.right() - kSlack) - origin.x()));
    out.heightStuds = std::max(1, static_cast<int>(std::ceil(content.bottom() - kSlack) - origin.y()));
    const double px = static_cast<double>(part.sprite.width()) / part.widthStuds;
    QImage img(qRound(out.widthStuds * px), qRound(out.heightStuds * px), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QPointF((shift.x() - origin.x()) * px, (shift.y() - origin.y()) * px), part.sprite);
    }
    out.sprite = img;
    out.contentStuds = content.translated(-origin);
    // Connections are relative to the sprite centre.
    const QPointF oldCentre(part.widthStuds / 2.0, part.heightStuds / 2.0);
    const QPointF newCentre = origin + QPointF(out.widthStuds / 2.0, out.heightStuds / 2.0);
    const QPointF d = oldCentre + shift - newCentre;
    for (auto& c : out.connections) {
        c.xStuds += d.x();
        c.yStuds += d.y();
    }
    for (auto& p : out.droppedConnections) p += d;
    out.alignShift = part.alignShift + d;
    // The base (inside the old margin) moves too; the margin stays whole studs.
    if (!part.snapMargin.isNull()) {
        const QRectF base = QRectF(part.snapMargin.left(), part.snapMargin.top(),
                                   part.widthStuds - part.snapMargin.left() - part.snapMargin.right(),
                                   part.heightStuds - part.snapMargin.top() - part.snapMargin.bottom())
                                .translated(shift - origin);
        out.snapMargin = QMargins(std::max(0, static_cast<int>(std::floor(base.left() + kSlack))),
                                  std::max(0, static_cast<int>(std::floor(base.top() + kSlack))),
                                  std::max(0, static_cast<int>(std::floor(out.widthStuds - base.right() + kSlack))),
                                  std::max(0, static_cast<int>(std::floor(out.heightStuds - base.bottom() + kSlack))));
    }
    return out;
}

void rotatePart(PreparedPart& part, int quarterTurns) {
    const int turns = ((quarterTurns % 4) + 4) % 4;
    if (turns == 0 || part.sprite.isNull()) return;
    part.sprite = part.sprite.transformed(QTransform().rotate(90.0 * turns));
    for (int i = 0; i < turns; ++i) {
        // Clockwise in y-down stud coords: (x, y) -> (H - y, x).
        const QRectF c = part.contentStuds;
        const double h = (i % 2 == 0) ? part.heightStuds : part.widthStuds;
        part.contentStuds = QRectF(h - c.bottom(), c.left(), c.height(), c.width());
    }
    if (turns % 2) std::swap(part.widthStuds, part.heightStuds);
    for (int i = 0; i < turns; ++i) {
        // Clockwise: the bottom edge becomes the left one, the left the top.
        const QMargins m = part.snapMargin;
        part.snapMargin = QMargins(m.bottom(), m.left(), m.top(), m.right());
    }
    for (auto& c : part.connections) {
        for (int i = 0; i < turns; ++i) {
            // Clockwise quarter turn in y-down coordinates.
            const double x = c.xStuds;
            c.xStuds = -c.yStuds;
            c.yStuds = x;
        }
        c.angleDeg = std::remainder(c.angleDeg + 90.0 * turns, 360.0);
    }
    for (auto& p : part.droppedConnections)
        for (int i = 0; i < turns; ++i) p = QPointF(-p.y(), p.x());
    part.quarterTurns = (part.quarterTurns + turns) % 4;
}

void applyImportEdits(PreparedPart& part, int quarterTurns, const QVector<QPointF>& dropped) {
    rotatePart(part, quarterTurns);
    for (const QPointF& d : dropped) {
        for (int i = 0; i < part.connections.size(); ++i) {
            const auto& c = part.connections[i];
            if (QLineF(QPointF(c.xStuds, c.yStuds), d).length() <= 0.5) {
                part.droppedConnections << QPointF(c.xStuds, c.yStuds);
                part.connections.removeAt(i);
                break;
            }
        }
    }
}

QString suggestedImportName(const PreparedPart& part) {
    QString suggested = part.title;
    if (suggested.isEmpty() || suggested.compare(QStringLiteral("Untitled Model"), Qt::CaseInsensitive) == 0
        || suggested.size() > 80)
        suggested = QFileInfo(part.source).completeBaseName();
    return suggested;
}

PreparedPart finishPreview(const PreparedPart& shown, const QVector<bool>& keep,
                           const QString& designer, const QString& designerUrl) {
    PreparedPart out = shown;
    out.designer = designer.trimmed();
    QString url = designerUrl.trimmed();
    // Only web links: anything else isn't something to click.
    if (!url.isEmpty() && !url.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)
        && !url.startsWith(QLatin1String("https://"), Qt::CaseInsensitive))
        url = QStringLiteral("https://") + url;
    out.designerUrl = out.designer.isEmpty() ? QString() : url;
    out.connections.clear();
    for (int i = 0; i < shown.connections.size(); ++i) {
        const auto& c = shown.connections[i];
        if (i >= keep.size() || keep[i]) out.connections.append(c);
        else out.droppedConnections.append(QPointF(c.xStuds, c.yStuds));
    }
    return out;
}

QString writeImportedPart(const PreparedPart& part, const QString& name,
                          const QString& destDir, const QString& author,
                          bool replaceExisting, QString* error, const QString& keyName) {
    import::ImportSource source;
    source.displayName = name.trimmed();
    static const QRegularExpression modelExt(QStringLiteral("\\.(ldr|dat|mpd|io|lxf|lxfml)$"),
                                             QRegularExpression::CaseInsensitiveOption);
    source.displayName.remove(modelExt);
    source.format = import::importFormatOf(part.source);
    source.path = QFileInfo(part.source).fileName();  // (where it is: core/OriginalFiles.h)
    source.modified = QFileInfo(part.source).lastModified();
    source.quarterTurns = part.quarterTurns;
    // Kept as they were before the stud alignment moved them: a re-import
    // drops them first, then lines the model up again.
    source.droppedConnections.clear();
    for (const QPointF& p : part.droppedConnections) source.droppedConnections << p - part.alignShift;
    source.align = part.align == ImportAlign::BottomLayer   ? QStringLiteral("bottom")
                   : part.align == ImportAlign::BoundingBox ? QStringLiteral("box")
                                                            : QString();
    source.nudgeStuds = part.nudgeStuds;
    source.look = part.look;
    source.designer = part.designer.trimmed();
    source.designerUrl = part.designerUrl.trimmed();
    return import::writeImportedModelAsLibraryPart(
        keyName.isEmpty() ? name : keyName, part.sprite, part.widthStuds, part.heightStuds, destDir, author,
        part.connections, error, replaceExisting, part.source.isEmpty() ? nullptr : &source,
        part.snapMargin);
}

}  // namespace bld::ui
