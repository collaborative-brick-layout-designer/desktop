#include "ImportToPart.h"

#include "GifWriter.h"
#include "../parts/PartsLibrary.h"

#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QSaveFile>
#include <QXmlStreamWriter>

#include <algorithm>

namespace bld::import {

namespace {

// lupdate reads the context from Q_DECLARE_TR_FUNCTIONS; call Text::tr().
struct Text { Q_DECLARE_TR_FUNCTIONS(bld::import::ImportToPart) };

// Safe part-key from an arbitrary source path: filename stem with every
// non-alphanumeric / non-underscore / non-dash / non-dot char replaced
// by '_'. Collapses consecutive separators and trims trailing dots.
QString sanitizeKey(const QString& sourcePath) {
    // File name minus a model extension; other dots are kept so a typed
    // name like "Loop v1.5" isn't truncated.
    QString stem = QFileInfo(sourcePath).fileName();
    static const QRegularExpression modelExt(QStringLiteral("\\.(ldr|dat|mpd|io|lxf|lxfml)$"),
                                             QRegularExpression::CaseInsensitiveOption);
    stem.remove(modelExt);
    static const QRegularExpression bad(QStringLiteral("[^A-Za-z0-9_\\-.]"));
    stem.replace(bad, QStringLiteral("_"));
    static const QRegularExpression runs(QStringLiteral("_+"));
    stem.replace(runs, QStringLiteral("_"));
    while (stem.endsWith(QLatin1Char('.'))) stem.chop(1);
    if (stem.isEmpty()) stem = QStringLiteral("ImportedModel");
    return stem;
}

}  // namespace

QString importFormatOf(const QString& modelPath) {
    const QString ext = QFileInfo(modelPath).suffix().toLower();
    if (ext == QLatin1String("io")) return QStringLiteral("studio");
    if (ext == QLatin1String("lxf") || ext == QLatin1String("lxfml")) return QStringLiteral("ldd");
    return QStringLiteral("ldraw");
}

QString importedPartKey(const QString& sourceFilePathOrName) {
    return sanitizeKey(sourceFilePathOrName);
}

QString writeImportedModelAsLibraryPart(
    const QString& sourceFilePath,
    QImage         renderedSprite,
    int            widthStuds,
    int            heightStuds,
    const QString& destLibraryDir,
    const QString& authorName,
    QString*       error) {
    return writeImportedModelAsLibraryPart(
        sourceFilePath, std::move(renderedSprite),
        widthStuds, heightStuds,
        destLibraryDir, authorName,
        /*connections=*/{}, error);
}

QString writeImportedModelAsLibraryPart(
    const QString& sourceFilePath,
    QImage         renderedSprite,
    int            widthStuds,
    int            heightStuds,
    const QString& destLibraryDir,
    const QString& authorName,
    const QVector<ImportedConnection>& connections,
    QString*       error,
    bool           replaceExisting,
    const ImportSource* source,
    QMargins       snapMargin) {

    if (renderedSprite.isNull() || widthStuds <= 0 || heightStuds <= 0) {
        if (error) *error = QStringLiteral("Empty sprite or zero dimensions");
        return {};
    }
    QDir dir(destLibraryDir);
    if (!dir.exists() && !QDir().mkpath(destLibraryDir)) {
        if (error) *error = Text::tr("Couldn't write %1.").arg(QDir::toNativeSeparators(destLibraryDir));
        return {};
    }

    QString baseKey = sanitizeKey(sourceFilePath);
    QString key = baseKey;
    const QStringList exts{ QStringLiteral(".xml"), QStringLiteral(".png"), QStringLiteral(".gif") };
    if (replaceExisting) {
        // Drop every sibling first so a hi-res part replaced by an
        // 8 px/stud one doesn't keep a stale .png.
        for (const QString& ext : exts) QFile::remove(dir.filePath(key + ext));
    }
    // Otherwise avoid overwriting an existing part: suffix -2, -3, ...
    int     n = 1;
    while (QFile::exists(dir.filePath(key + QStringLiteral(".gif"))) ||
           QFile::exists(dir.filePath(key + QStringLiteral(".png"))) ||
           QFile::exists(dir.filePath(key + QStringLiteral(".xml")))) {
        ++n;
        key = baseKey + QStringLiteral("-") + QString::number(n);
    }

    // Sprites. A hi-res sprite goes to <key>.png (what this app draws,
    // scaled via <PixelsPerStud>) plus an 8 px/stud <key>.gif, the only
    // sprite vanilla BlueBrick loads, so the same part folder works in
    // both. An 8 px/stud sprite is written as the .gif alone.
    const QString xmlPath = dir.filePath(key + QStringLiteral(".xml"));
    const int pxPerStud = std::max(1, qRound(static_cast<double>(renderedSprite.width()) / widthStuds));
    const QString gifPath = dir.filePath(key + QStringLiteral(".gif"));
    if (pxPerStud != 8) {
        const QString pngPath = dir.filePath(key + QStringLiteral(".png"));
        if (!renderedSprite.save(pngPath, "PNG")) {
            if (error) *error = Text::tr("Couldn't write %1.").arg(QDir::toNativeSeparators(pngPath));
            return {};
        }
        const QImage vanilla = renderedSprite.scaled(widthStuds * 8, heightStuds * 8,
                                                     Qt::IgnoreAspectRatio,
                                                     Qt::SmoothTransformation);
        if (!writeGif(vanilla, gifPath, error)) return {};
    } else if (!writeGif(renderedSprite, gifPath, error)) {
        return {};
    }

    // <part> XML matching BlueBrickParts conventions: Author,
    // Description, and a ConnexionList when the model has free ends.
    QSaveFile xf(xmlPath);
    if (!xf.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error) *error = Text::tr("Couldn't write %1.").arg(QDir::toNativeSeparators(xmlPath));
        return {};
    }
    QXmlStreamWriter w(&xf);
    w.setAutoFormatting(true);
    w.setAutoFormattingIndent(2);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("part"));
    w.writeTextElement(QStringLiteral("Author"),
        authorName.isEmpty() ? QStringLiteral("Collaborative Brick Layout Designer import")
                              : authorName);
    // The name people see: exactly what was typed in the import dialog.
    QString shownName = source ? source->displayName.trimmed() : QString();
    if (shownName.isEmpty()) {
        shownName = QFileInfo(sourceFilePath).fileName();
        static const QRegularExpression modelExt(QStringLiteral("\\.(ldr|dat|mpd|io|lxf|lxfml)$"),
                                                 QRegularExpression::CaseInsensitiveOption);
        shownName.remove(modelExt);
    }
    w.writeStartElement(QStringLiteral("Description"));
    w.writeTextElement(QStringLiteral("en"), shownName);
    w.writeEndElement();

    // Resolution of the .png. The library scanner loads the .png when
    // this is present and the 8 px/stud .gif otherwise; vanilla ignores
    // the element. Only emitted for hi-res sprites.
    if (pxPerStud != 8) {
        w.writeTextElement(QStringLiteral("PixelsPerStud"),
                            QString::number(pxPerStud));
    }

    // Where it came from, without the local path: shown in Properties.
    // BlueBrick and the web skip elements they don't know.
    if (source && !source->path.isEmpty()) {
        w.writeEmptyElement(QStringLiteral("ImportedFrom"));
        w.writeAttribute(QStringLiteral("file"), QFileInfo(source->path).fileName());
        w.writeAttribute(QStringLiteral("format"),
                         source->format.isEmpty() ? importFormatOf(source->path) : source->format);
        w.writeAttribute(QStringLiteral("date"), QDate::currentDate().toString(Qt::ISODate));
    }

    // Credit for whoever built the model.
    if (source && !source->designer.isEmpty()) {
        w.writeStartElement(QStringLiteral("Designer"));
        if (!source->designerUrl.isEmpty()) w.writeAttribute(QStringLiteral("url"), source->designerUrl);
        w.writeCharacters(source->designer);
        w.writeEndElement();
    }

    // Provenance for Re-import from Source. Element names avoid the ones
    // BlueBrick reacts to while it skips unknown elements.
    if (source && !source->path.isEmpty()) {
        w.writeStartElement(QStringLiteral("ImportSource"));
        w.writeTextElement(QStringLiteral("SourcePath"), source->path);
        if (source->modified.isValid())
            w.writeTextElement(QStringLiteral("SourceModified"), source->modified.toUTC().toString(Qt::ISODateWithMs));
        if (source->quarterTurns % 4)
            w.writeTextElement(QStringLiteral("QuarterTurns"), QString::number(((source->quarterTurns % 4) + 4) % 4));
        if (!source->align.isEmpty()) w.writeTextElement(QStringLiteral("Align"), source->align);
        if (!source->nudgeStuds.isNull()) {
            w.writeEmptyElement(QStringLiteral("Nudge"));
            w.writeAttribute(QStringLiteral("x"), QString::number(source->nudgeStuds.x(), 'f', 4));
            w.writeAttribute(QStringLiteral("y"), QString::number(source->nudgeStuds.y(), 'f', 4));
        }
        if (source->look.studOutlines) w.writeEmptyElement(QStringLiteral("StudOutlines"));
        if (source->look.heightShading) w.writeEmptyElement(QStringLiteral("HeightShading"));
        for (const QPointF& p : source->droppedConnections) {
            w.writeEmptyElement(QStringLiteral("DroppedConnection"));
            w.writeAttribute(QStringLiteral("x"), QString::number(p.x(), 'f', 4));
            w.writeAttribute(QStringLiteral("y"), QString::number(p.y(), 'f', 4));
        }
        w.writeEndElement();
    }

    // <ConnexionList> so the composite part snaps like a real track
    // tile. Omitted when `connections` is empty (falls back to the
    // pure-visual tile shape).
    if (!connections.isEmpty()) {
        w.writeStartElement(QStringLiteral("ConnexionList"));
        for (const auto& c : connections) {
            w.writeStartElement(QStringLiteral("connexion"));
            w.writeTextElement(QStringLiteral("type"), c.type);
            w.writeStartElement(QStringLiteral("position"));
            w.writeTextElement(QStringLiteral("x"),
                QString::number(c.xStuds, 'f', 4));
            w.writeTextElement(QStringLiteral("y"),
                QString::number(c.yStuds, 'f', 4));
            w.writeEndElement();  // position
            w.writeTextElement(QStringLiteral("angle"),
                QString::number(c.angleDeg, 'f', 2));
            w.writeEndElement();  // connexion
        }
        w.writeEndElement();  // ConnexionList
    }

    // The model's real outline, for picking and the selection outline
    // (BlueBrick ignores it; a <hull> would change the part's footprint).
    const QList<QPolygonF> rings = parts::traceOutlineStuds(renderedSprite, pxPerStud);
    if (!rings.isEmpty()) {
        w.writeStartElement(QStringLiteral("PickShape"));
        for (const QPolygonF& ring : rings) {
            w.writeStartElement(QStringLiteral("ring"));
            for (const QPointF& p : ring) {
                w.writeStartElement(QStringLiteral("point"));
                w.writeTextElement(QStringLiteral("x"), QString::number(p.x(), 'g', 6));
                w.writeTextElement(QStringLiteral("y"), QString::number(p.y(), 'g', 6));
                w.writeEndElement();
            }
            w.writeEndElement();
        }
        w.writeEndElement();  // PickShape
    }

    // Whole studs between the sprite's edges and the model's bottom layer:
    // BlueBrick snaps the rest of the part (the base) onto the grid.
    w.writeStartElement(QStringLiteral("SnapMargin"));
    w.writeTextElement(QStringLiteral("left"), QString::number(snapMargin.left()));
    w.writeTextElement(QStringLiteral("right"), QString::number(snapMargin.right()));
    w.writeTextElement(QStringLiteral("top"), QString::number(snapMargin.top()));
    w.writeTextElement(QStringLiteral("bottom"), QString::number(snapMargin.bottom()));
    w.writeEndElement();  // SnapMargin

    w.writeEndElement();  // part
    w.writeEndDocument();
    if (!xf.commit()) {
        if (error) *error = Text::tr("Couldn't write %1.").arg(QDir::toNativeSeparators(xmlPath));
        return {};
    }
    return key;
}

}  // namespace bld::import
