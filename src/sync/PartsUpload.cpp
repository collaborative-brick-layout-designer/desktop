#include "PartsUpload.h"
#include "ServerRefusal.h"

#include "ServerApi.h"

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "saveload/PartListing.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QXmlStreamReader>

#include <array>

namespace bld::sync {

namespace {

QByteArray readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// <Description><en>…</en></Description>, as BlueBrick parts describe themselves.
QString englishDescription(const QByteArray& xml) {
    QXmlStreamReader r(xml);
    bool inDescription = false;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement() && r.name() == QLatin1String("Description")) inDescription = true;
        else if (r.isEndElement() && r.name() == QLatin1String("Description")) inDescription = false;
        else if (inDescription && r.isStartElement() && r.name() == QLatin1String("en"))
            return r.readElementText().trimmed();
    }
    return {};
}

// The resolution the XML declares for its sprite (<PixelsPerStud> under the
// root element), read as PartsLibrary does: 8 when absent or out of range.
int declaredPxPerStud(const QByteArray& xml) {
    QXmlStreamReader r(xml);
    int depth = 0;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            ++depth;
            if (depth == 2 && r.name() == QLatin1String("PixelsPerStud")) {
                bool ok = false;
                const int v = r.readElementText().trimmed().toInt(&ok);
                return ok && v >= 4 && v <= 256 ? v : 8;
            }
        } else if (r.isEndElement()) {
            --depth;
        }
    }
    return 8;
}

// `text` without its <PixelsPerStud> element, the blanks in front of it and
// the blanks and one line break after it. Tag first, then the blanks around
// it, so a long run of blanks costs only its length.
QString withoutPxPerStudElement(const QString& text) {
    const QLatin1String open("<PixelsPerStud>");
    const QLatin1String close("</PixelsPerStud>");
    const auto blank = [](QChar c) { return c == QLatin1Char(' ') || c == QLatin1Char('\t'); };
    QString out;
    qsizetype kept = 0;
    qsizetype from = 0;
    for (;;) {
        const qsizetype at = text.indexOf(open, from);
        if (at < 0) break;
        const qsizetype lt = text.indexOf(QLatin1Char('<'), at + 1);
        if (lt < 0 || text.mid(lt, close.size()) != close) {
            from = at + 1;
            continue;
        }
        qsizetype start = at;
        while (start > kept && blank(text.at(start - 1))) --start;
        qsizetype end = lt + close.size();
        while (end < text.size() && blank(text.at(end))) ++end;
        if (end < text.size() && text.at(end) == QLatin1Char('\r')) ++end;
        if (end < text.size() && text.at(end) == QLatin1Char('\n')) ++end;
        out.append(QStringView(text).mid(kept, start - kept));
        kept = end;
        from = end;
    }
    if (kept == 0) return text;
    out.append(QStringView(text).mid(kept));
    return out;
}

// `xml` declaring `px` pixels a stud: the <PixelsPerStud> element set, or
// removed for 8 (vanilla's implicit resolution). Everything else is kept
// byte for byte.
QByteArray withPxPerStud(const QByteArray& xml, int px) {
    QString text = QString::fromUtf8(xml);
    if (px == 8) {
        text = withoutPxPerStudElement(text);
    } else {
        static const QRegularExpression value(QStringLiteral("<PixelsPerStud>[^<]*</PixelsPerStud>"));
        text.replace(value, QStringLiteral("<PixelsPerStud>%1</PixelsPerStud>").arg(px));
    }
    return text.toUtf8();
}

QByteArray encodePng(const QImage& image) {
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return out;
}

// A path in one comparable spelling: '/' separators (Windows paths may
// arrive with '\\'), cleaned, absolute, and, for the part that exists on
// disk, the real (canonical) spelling, so a symlinked or 8.3-style root and
// the files found under it agree. Both sides of a comparison go through
// this same function: mixing QDir::absolutePath (which leaves a drive-less
// "/opt/..." alone on Windows) with QFileInfo::absoluteFilePath (which
// gives it the current drive, "C:/opt/...") is what hid bundled parts there.
QString comparablePath(const QString& path) {
    if (path.isEmpty()) return {};
    const QString slashed = QDir::fromNativeSeparators(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    QString abs = QDir::cleanPath(QFileInfo(slashed).absoluteFilePath());
    // Canonicalise the deepest part that exists and keep the rest as written.
    QString head = abs, tail;
    for (;;) {
        QString real = QFileInfo(head).canonicalFilePath();
        if (!real.isEmpty()) {
            if (tail.isEmpty()) return real;
            return real.endsWith(QLatin1Char('/')) ? real + tail : real + QLatin1Char('/') + tail;
        }
        const qsizetype slash = head.lastIndexOf(QLatin1Char('/'));
        if (slash < 0) break;
        // Stop at the root, "/" or "C:/".
        const bool atRoot = slash == 0 || (slash == 2 && head.at(1) == QLatin1Char(':'));
        const QString parent = atRoot ? head.left(slash + 1) : head.left(slash);
        if (parent == head) break;
        const QString name = head.mid(slash + 1);
        tail = tail.isEmpty() ? name : name + QLatin1Char('/') + tail;
        head = parent;
    }
    return abs;
}

// Whether `path` lies below the folder `root`. Case-insensitive: Windows and
// macOS file systems are, and the drive letter's case varies on Windows.
bool isPathUnder(const QString& path, const QString& root) {
    const QString r = comparablePath(root), p = comparablePath(path);
    if (r.isEmpty() || p.isEmpty()) return false;
    const QString prefix = r.endsWith(QLatin1Char('/')) ? r : r + QLatin1Char('/');
    return p.startsWith(prefix, Qt::CaseInsensitive);
}

// A <group> root with at least one <SubPart>: what the server takes as a set.
bool isSetXml(const QByteArray& xml) {
    QXmlStreamReader r(xml);
    bool group = false;
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement()) continue;
        if (!group) {
            if (r.name() != QLatin1String("group")) return false;
            group = true;
        } else if (r.name() == QLatin1String("SubPart")) {
            return true;
        }
    }
    return false;
}

} // namespace

PartsUpload::PartsUpload(QUrl server, QString token, QObject* parent)
    : QObject(parent), server_(std::move(server)), token_(std::move(token)) {
    // A server that takes the connection and never answers: "took too
    // long", not Save to Server waiting for good.
    net_.setTransferTimeout(kServerStallTimeoutMs);
}

QList<LocalPart> PartsUpload::scanFolder(const QString& dir) {
    QList<LocalPart> out, sets;
    QDirIterator it(dir, { QStringLiteral("*.xml") }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo xml(it.next());
        const QString base = xml.absolutePath() + QLatin1Char('/') + xml.completeBaseName();
        const QByteArray xmlBytes = readAll(xml.absoluteFilePath());
        // A set: its parts draw it, so it has no sprite of its own.
        if (xml.fileName().endsWith(QLatin1String(".set.xml"), Qt::CaseInsensitive) && isSetXml(xmlBytes)) {
            QString key = xml.fileName();
            key.chop(8);
            const QString description = englishDescription(xmlBytes);
            LocalPart set{ key, description.isEmpty() ? key : description, xml.absoluteFilePath(),
                           QString() };
            set.isSet = true;
            sets << set;
            continue;
        }
        // The sprite PartsLibrary::scanFile draws: an import keeps its hi-res
        // .png (declared by <PixelsPerStud>) beside an 8 px a stud .gif for
        // vanilla BlueBrick. Sending the .gif with an XML that says 32 made
        // the part four times too small on the web.
        static constexpr std::array<const char*, 2> kHiRes{ ".png", ".gif" }, kVanilla{ ".gif", ".png" };
        const auto& exts = declaredPxPerStud(xmlBytes) != 8 ? kHiRes : kVanilla;
        QString sprite;
        for (const char* ext : exts)
            if (QFile::exists(base + QLatin1String(ext))) {
                sprite = base + QLatin1String(ext);
                break;
            }
        if (sprite.isEmpty()) continue;
        const QString description = englishDescription(xmlBytes);
        out << LocalPart{ xml.completeBaseName(),
                          description.isEmpty() ? xml.completeBaseName() : description,
                          xml.absoluteFilePath(), sprite };
    }
    const auto byKey = [](const LocalPart& a, const LocalPart& b) { return a.key < b.key; };
    std::sort(out.begin(), out.end(), byKey);
    std::sort(sets.begin(), sets.end(), byKey);
    return out + sets;
}

PartPayload PartsUpload::payloadFor(const LocalPart& part, qint64 maxBytes) {
    PartPayload out;
    out.xml = readAll(part.xmlPath);
    // <ImportSource> holds the model's path on this computer (for Re-import
    // from Source): it stays here. <ImportedFrom> (the file's name) goes.
    out.xml = saveload::withoutImportSource(QString::fromUtf8(out.xml)).toUtf8();
    if (part.isSet) return out; // its XML only
    out.sprite = readAll(part.spritePath);
    const int declared = declaredPxPerStud(out.xml);
    if (!part.spritePath.endsWith(QLatin1String(".png"), Qt::CaseInsensitive)) {
        // A .gif is 8 px a stud (PartsLibrary::scanFile), so its XML must say so.
        out.mime = QStringLiteral("image/gif");
        if (declared != 8) out.xml = withPxPerStud(out.xml, 8);
        return out;
    }
    out.mime = QStringLiteral("image/png");
    out.pxPerStud = declared;
    // Too big for the server: halve the resolution until it fits. Not for a
    // part with a <hull>, whose points are in the sprite's pixels.
    if (out.xml.size() + out.sprite.size() <= maxBytes || declared <= 8 || out.xml.contains("<hull"))
        return out;
    QImage image;
    if (!image.loadFromData(out.sprite)) return out;
    int px = declared;
    while (px > 8 && out.xml.size() + out.sprite.size() > maxBytes) {
        px = std::max(8, px / 2);
        const double scale = static_cast<double>(px) / declared;
        const QImage smaller = image.scaled(std::max(1, qRound(image.width() * scale)),
                                            std::max(1, qRound(image.height() * scale)), Qt::IgnoreAspectRatio,
                                            Qt::SmoothTransformation);
        out.sprite = encodePng(smaller);
        out.xml = withPxPerStud(readAll(part.xmlPath), px);
        out.pxPerStud = px;
    }
    return out;
}

void PartsUpload::getCatalog(std::function<void(const QSet<QString>&)> done) {
    QUrl url = server_;
    url.setPath(QStringLiteral("/api/parts/catalog"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    QNetworkReply* r = net_.get(req);
    connect(r, &QNetworkReply::finished, this, [this, r, done = std::move(done)] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 200) {
            const ServerRefusal refusal = readRefusal(status, r->readAll(), networkFailureText(r));
            emit failed(failureText(refusal), needsSignIn(refusal));
            return;
        }
        QSet<QString> known;
        for (const auto& v :
             QJsonDocument::fromJson(r->readAll()).object().value(QLatin1String("parts")).toArray()) {
            const QJsonObject p = v.toObject();
            known.insert(p.value(QLatin1String("key")).toString().toUpper());
            known.insert(p.value(QLatin1String("partNumber")).toString().toUpper());
        }
        done(known);
    });
}

void PartsUpload::findMissing(const QList<LocalPart>& local) {
    getCatalog([this, local](const QSet<QString>& known) {
        QList<LocalPart> missing;
        for (const auto& p : local)
            if (!known.contains(p.key.toUpper()) && (takesSets_ || !p.isSet)) missing << p;
        emit missingReady(missing);
    });
}

void PartsUpload::fetchCatalog() {
    getCatalog([this](const QSet<QString>& known) { emit catalogReady(known); });
}

void PartsUpload::upload(const QList<LocalPart>& parts, const QString& orgSlug) {
    queue_.clear();
    // Parts before the sets made of them; no sets to a server that doesn't take them.
    for (const bool sets : { false, true })
        for (const LocalPart& p : parts)
            if (p.isSet == sets && (takesSets_ || !p.isSet)) queue_ << p;
    orgSlug_ = orgSlug;
    done_ = 0;
    failures_.clear();
    refusals_.clear();
    uploadNext();
}

QJsonObject PartsUpload::uploadBody(const LocalPart& p) {
    const PartPayload payload = payloadFor(p);
    // A set goes in "My sets", as the website files the sets made there.
    if (p.isSet)
        return { { QStringLiteral("partNumber"), p.key },
                 { QStringLiteral("displayName"), p.displayName },
                 { QStringLiteral("xmlBase64"), QString::fromLatin1(payload.xml.toBase64()) },
                 { QStringLiteral("category"), QStringLiteral("My sets") } };
    return { { QStringLiteral("partNumber"), p.key },
             { QStringLiteral("displayName"), p.displayName },
             { QStringLiteral("xmlBase64"), QString::fromLatin1(payload.xml.toBase64()) },
             { QStringLiteral("spriteBase64"), QString::fromLatin1(payload.sprite.toBase64()) },
             { QStringLiteral("spriteMime"), payload.mime } };
}

void PartsUpload::uploadNext() {
    if (queue_.isEmpty()) {
        emit uploaded(done_, failures_);
        return;
    }
    const LocalPart p = queue_.takeFirst();
    QJsonObject body = uploadBody(p);
    if (!orgSlug_.isEmpty()) body.insert(QStringLiteral("orgSlug"), orgSlug_);
    QUrl url = server_;
    url.setPath(QStringLiteral("/api/custom-parts"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    QNetworkReply* r = net_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(r, &QNetworkReply::finished, this, [this, r, key = p.key] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 201 || status == 200) ++done_;
        else {
            const ServerRefusal refusal = readRefusal(status, r->readAll(), networkFailureText(r));
            refusals_.insert(key, refusal.code);
            const QString err = refusal.code.isEmpty() && !isLimitRefusal(refusal) && !isFirewallBlock(refusal) && status != 0
                                    ? tr("the server answered %1").arg(status)
                                    : describe(refusal);
            failures_ << tr("%1: %2").arg(key, err);
            // A limit on the number of parts or on space, a read-only account,
            // a rate limit or a refused sign-in: every other upload would be
            // refused the same way. (A file too big on its own, 413, is just
            // that file.)
            const bool stopAll = status == 401 || status == 403 || refusal.code == QLatin1String("rate_limited");
            if (stopAll) {
                queue_.clear();
                emit failed(refusal.code.isEmpty() && !isFirewallBlock(refusal) ? tr("The server refused the upload")
                                                                                 : describe(refusal),
                            needsSignIn(refusal));
            } else if (status == 0) {
                // No answer at all (it took too long, or the connection is
                // gone): the rest would each wait as long for the same.
                queue_.clear();
                emit failed(networkFailureText(r), false);
            }
        }
        uploadNext();
    });
}

QSet<QString> partNumbersIn(const core::Map& map) {
    QSet<QString> used;
    for (const auto& layer : map.layers()) {
        if (layer->kind() != core::LayerKind::Brick) continue;
        const auto& bricks = static_cast<const core::LayerBrick&>(*layer);
        for (const auto& b : bricks.bricks)
            if (!b.partNumber.isEmpty()) used.insert(b.partNumber.toUpper());
        for (const auto& g : bricks.groups)
            if (!g.partNumber.isEmpty()) used.insert(g.partNumber.toUpper());
    }
    // Engines and cars drawn with a part (an imported model's, or a train part's).
    for (const auto& s : map.sidecar.rollingStock)
        if (s.lookMode != QLatin1String("simple") && !s.partKey.isEmpty()) used.insert(s.partKey.toUpper());
    return used;
}

QList<LocalPart> partsToOffer(const core::Map& map, const QSet<QString>& serverKnown,
                              const QList<LocalPart>& local, const QSet<QString>& alreadyAsked,
                              const QString& bundledRoot) {
    const QSet<QString> used = partNumbersIn(map);
    QList<LocalPart> out;
    QSet<QString> offered;
    for (const auto& p : local) {
        const QString key = p.key.toUpper();
        if (!used.contains(key) || serverKnown.contains(key) || alreadyAsked.contains(key)
            || offered.contains(key))
            continue;
        if (!bundledRoot.isEmpty() && isPathUnder(p.xmlPath, bundledRoot)) continue;
        offered.insert(key);
        out << p;
    }
    return out;
}

} // namespace bld::sync
