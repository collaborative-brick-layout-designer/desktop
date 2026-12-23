#include "VenueIO.h"
#include "VenueJson.h"

#include <QCoreApplication>
#include <QFile>
#include <QSaveFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace bld::saveload {

namespace {
// lupdate reads the context from Q_DECLARE_TR_FUNCTIONS; call Text::tr().
struct Text { Q_DECLARE_TR_FUNCTIONS(bld::saveload::VenueIO) };

bool writeRoot(const QString& path, const QJsonObject& root, QString* errOut) {
    // All or nothing: a failed save leaves the file that was there.
    QSaveFile f(path);
    const QByteArray bytes = QJsonDocument(root).toJson();
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text) || f.write(bytes) != bytes.size() || !f.commit()) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    return true;
}
} // namespace

bool writeVenueFile(const QString& path, const core::Venue& v, QString* errOut) {
    QJsonObject root = venueToJson(v);
    root[QStringLiteral("schema")] = QStringLiteral("bld-venue/1");
    return writeRoot(path, root, errOut);
}

bool renameVenueFile(const QString& path, const QString& name, QString* errOut) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    QJsonParseError jerr;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &jerr);
    f.close();
    if (!doc.isObject()) {
        if (errOut) *errOut = jerr.errorString();
        return false;
    }
    QJsonObject root = doc.object();
    root[QStringLiteral("name")] = name;
    return writeRoot(path, root, errOut);
}

std::optional<core::Venue> readVenueFile(const QString& path, QString* errOut) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errOut) *errOut = f.errorString();
        return std::nullopt;
    }
    QJsonParseError jerr;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &jerr);
    if (jerr.error != QJsonParseError::NoError) {
        if (errOut) *errOut = jerr.errorString();
        return std::nullopt;
    }
    // Any other JSON would read as an empty venue.
    const QJsonObject root = doc.object();
    if (!root.value(QLatin1String("schema")).toString().startsWith(QLatin1String("bld-venue"))
        && !root.value(QLatin1String("edges")).isArray() && !root.value(QLatin1String("bounds")).isObject()) {
        if (errOut) *errOut = Text::tr("This isn't a venue file.");
        return std::nullopt;
    }
    return venueFromJson(root);
}

}
