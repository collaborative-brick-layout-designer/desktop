#include "HdPackStore.h"

#include "../import/zip/SafeZip.h"
#include "../parts/PartsLibrary.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace bld::ui {

namespace {
// The newest release of the project's hd-packs repository. GitHub answers
// with redirects to another host, which the downloads here follow.
constexpr const char* kListAddress =
    "https://github.com/collaborative-brick-layout-designer/hd-packs/releases/latest/download/";
constexpr const char* kOffKey = "hdPacks/off";
constexpr qint64 kMaxUnpacked = qint64(128) * 1024 * 1024;
constexpr qint64 kMaxPackJson = qint64(4) * 1024 * 1024;

bool matches(const char* pattern, const QString& text) {
    return QRegularExpression(QRegularExpression::anchoredPattern(QString::fromLatin1(pattern))).match(text).hasMatch();
}
}  // namespace

HdPackStore::HdPackStore(QString root) : root_(std::move(root)) {
    if (root_.isEmpty())
        root_ = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("hd-packs"));
}

QUrl HdPackStore::listAddress() {
    QString address = qEnvironmentVariable("BLD_HD_PACKS_URL", QString::fromLatin1(kListAddress)).trimmed();
    if (address.isEmpty()) return {};
    if (!address.endsWith(QLatin1Char('/'))) address += QLatin1Char('/');
    const QUrl url(address);
    return url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http") ? url : QUrl();
}

std::optional<QList<HdPackOffer>> HdPackStore::parseList(const QByteArray& json, const QUrl& base) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.value(QLatin1String("format")).toInt() != 1 || !o.value(QLatin1String("packs")).isArray()) return std::nullopt;
    QList<HdPackOffer> out;
    QSet<QString> seen;
    for (const auto& v : o.value(QLatin1String("packs")).toArray()) {
        const QJsonObject p = v.toObject();
        HdPackOffer offer;
        offer.id = p.value(QLatin1String("id")).toString();
        offer.name = p.value(QLatin1String("name")).toString().left(100);
        offer.parent = p.value(QLatin1String("parent")).toString();
        offer.version = p.value(QLatin1String("version")).toString();
        offer.minDesktop =
            p.value(QLatin1String("minAppVersion")).toObject().value(QLatin1String("desktop")).toString();
        offer.pictures = p.value(QLatin1String("pictures")).toInt();
        offer.size = p.value(QLatin1String("size")).toInteger();
        offer.sha256 = p.value(QLatin1String("sha256")).toString();
        const QString file = p.value(QLatin1String("file")).toString();
        if (!parts::hd::isPackId(offer.id) || offer.name.isEmpty() || !parts::hd::isPictureName(offer.parent)
            || !parts::hd::isVersion(offer.version) || !matches("[0-9a-f]{64}", offer.sha256)
            || !matches("[A-Za-z0-9][A-Za-z0-9._-]{0,150}[.]zip", file) || offer.size <= 0
            || (!offer.minDesktop.isEmpty() && !parts::hd::isVersion(offer.minDesktop)) || seen.contains(offer.id))
            continue;
        seen.insert(offer.id);
        offer.url = base.resolved(QUrl(file));
        out << offer;
    }
    return out;
}

bool HdPackStore::appCanUse(const QString& minDesktop) {
    const QString mine = QCoreApplication::applicationVersion();
    return minDesktop.isEmpty() || mine.isEmpty() || parts::PartsLibrary::comparePackageVersions(mine, minDesktop) >= 0;
}

bool HdPackStore::isOn(const QString& id) {
    return !QSettings().value(QLatin1String(kOffKey)).toStringList().contains(id);
}

void HdPackStore::setOn(const QString& id, bool on) {
    QSettings s;
    QStringList off = s.value(QLatin1String(kOffKey)).toStringList();
    off.removeAll(id);
    if (!on) off << id;
    s.setValue(QLatin1String(kOffKey), off);
}

QList<parts::HdPack> HdPackStore::shown() const {
    QList<parts::HdPack> out;
    for (const parts::HdPack& p : installed())
        if (isOn(p.id) && appCanUse(p.minDesktop)) out << p;
    return out;
}

bool HdPackStore::install(const QByteArray& zipBytes, const HdPackOffer& offer, QString* error) {
    const auto refuse = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    const QString damaged = tr("The download is damaged, so nothing was installed. Please try again.");
    const QString unusable = tr("It isn't an HD pack this app can use, so nothing was installed.");
    if (QString::fromLatin1(QCryptographicHash::hash(zipBytes, QCryptographicHash::Sha256).toHex()) != offer.sha256)
        return refuse(damaged);
    const import::SafeZip zip(zipBytes);
    if (!zip.isValid()) return refuse(damaged);
    const import::SafeZip::Entry* json = zip.find(QStringLiteral("pack.json"));
    if (!json || json->isSymLink || json->isDir) return refuse(unusable);
    const auto jsonBytes = zip.read(*json, kMaxPackJson);
    if (!jsonBytes) return refuse(damaged);
    const auto pack = parts::hd::parse(*jsonBytes);
    if (!pack || pack->id != offer.id || pack->version != offer.version || pack->parent != offer.parent)
        return refuse(unusable);
    if (!appCanUse(pack->minDesktop)) return refuse(tr("It needs a newer version of this app."));
    // Its own files are pack.json and exactly the pictures that names: no
    // folders, links or anything else.
    if (zip.entries().size() != pack->pictures.size() + 1) return refuse(unusable);

    const QString noRoom = tr("There's no room for it in %1.").arg(QDir::toNativeSeparators(root_));
    if (!QDir().mkpath(root_)) return refuse(noRoom);
    QTemporaryDir staging(QDir(root_).filePath(QStringLiteral(".new-XXXXXX")));
    if (!staging.isValid()) return refuse(noRoom);
    const QString fresh = staging.filePath(QStringLiteral("pack"));
    if (!QDir().mkpath(fresh)) return refuse(noRoom);
    const auto write = [&fresh](const QString& name, const QByteArray& bytes) {
        QFile f(fresh + QLatin1Char('/') + name);
        return f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(bytes) == bytes.size();
    };
    if (!write(QStringLiteral("pack.json"), *jsonBytes)) return refuse(noRoom);
    qint64 total = 0;
    for (const auto& entry : zip.entries()) {
        if (&entry == json) continue;
        QString stem = entry.name;
        if (entry.isDir || entry.isSymLink || !stem.endsWith(QLatin1String(".png"))) return refuse(unusable);
        stem.chop(4);
        const auto picture = pack->pictures.constFind(stem.toLower());
        if (picture == pack->pictures.constEnd() || picture->name != stem) return refuse(unusable);
        total += entry.size;
        if (total > kMaxUnpacked) return refuse(unusable);
        const auto bytes = zip.read(entry, parts::hd::kMaxPictureBytes);
        if (!bytes) return refuse(damaged);
        if (!parts::hd::sizeAllowed(parts::hd::pngSize(*bytes))) return refuse(unusable);
        if (!write(entry.name, *bytes)) return refuse(noRoom);
    }
    // The old one stays until the new one is in place.
    const QString target = QDir(root_).filePath(pack->id), old = staging.filePath(QStringLiteral("old"));
    const bool had = QFileInfo::exists(target);
    if (had && !QFile::rename(target, old))
        return refuse(tr("%1 is in use, so it couldn't be replaced.").arg(QDir::toNativeSeparators(target)));
    if (!QFile::rename(fresh, target)) {
        if (had) QFile::rename(old, target);
        return refuse(tr("Couldn't put it in %1.").arg(QDir::toNativeSeparators(root_)));
    }
    if (!had) setOn(pack->id, true);
    return true;
}

bool HdPackStore::remove(const QString& id) {
    if (!parts::hd::isPackId(id)) return false;
    return QDir(QDir(root_).filePath(id)).removeRecursively();
}

}  // namespace bld::ui
