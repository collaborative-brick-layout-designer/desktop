#include "PathPlace.h"

#include <QBuffer>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>
#include <QUrl>

#include <algorithm>

namespace bld::core::paths {

namespace {

constexpr const char* kChosenKey = "files/chosenShares";

QString slashed(const QString& path) { return QString(path).replace(QLatin1Char('\\'), QLatin1Char('/')); }

void asking(const QString& path) {
    if (openProbe()) openProbe()(path);
}

}  // namespace

std::optional<Elsewhere> elsewhere(const QString& path) {
    QString p = slashed(path.trimmed());
    // A URL. (One letter before the colon is a drive.)
    static const QRegularExpression url(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]+:"));
    if (url.match(p).hasMatch()) {
        const QString host = QUrl(p).host();
        return Elsewhere{ host.isEmpty() ? path : host, {} };
    }
    if (p.startsWith(QLatin1String("/?" "?/"))) return Elsewhere{ path, {} };
    if (!p.startsWith(QLatin1String("//"))) p = QDir::cleanPath(p);
    if (!p.startsWith(QLatin1String("//"))) return std::nullopt;
    QStringList steps = p.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    // "\\?\UNC\nas\pictures" is "\\nas\pictures"; the others name a device.
    if (const QString first = steps.value(0); first == QLatin1String("?") || first == QLatin1String(".")) {
        if (steps.value(1).compare(QLatin1String("UNC"), Qt::CaseInsensitive) != 0) return Elsewhere{ path, {} };
        steps.remove(0, 2);
    }
    if (steps.isEmpty()) return Elsewhere{ path, {} };
    const QString host = steps.at(0), share = steps.value(1);
    const auto isName = [](const QString& s) {
        return std::any_of(s.cbegin(), s.cend(), [](QChar c) { return c != QLatin1Char('.') && c != QLatin1Char(' '); });
    };
    if (!isName(host) || !isName(share)) return Elsewhere{ host, {} };
    return Elsewhere{ host, (host + QLatin1Char('/') + share).toLower() };
}

bool mayOpen(const QString& path) {
    const auto there = elsewhere(path);
    return !there
           || (!there->share.isEmpty() && QSettings().value(QLatin1String(kChosenKey)).toStringList().contains(there->share));
}

void rememberChosen(const QString& path) {
    const auto there = elsewhere(path);
    if (!there || there->share.isEmpty()) return;
    QSettings settings;
    QStringList shares = settings.value(QLatin1String(kChosenKey)).toStringList();
    if (shares.contains(there->share)) return;
    shares << there->share;
    settings.setValue(QLatin1String(kChosenKey), shares);
}

bool exists(const QString& path) {
    if (isNameOnly(path) || !mayOpen(path)) return false;
    asking(path);
    return QFileInfo::exists(path);
}

bool isNameOnly(const QString& path) { return fileNameOf(path) == path; }

QString fileNameOf(const QString& path) { return slashed(path).section(QLatin1Char('/'), -1); }

QString folderOf(const QString& path) {
    const QString p = slashed(path);
    return QDir::toNativeSeparators(p.left(p.lastIndexOf(QLatin1Char('/')) + 1));
}

std::optional<QImage> readPicture(const QString& path, QByteArray* bytes) {
    if (isNameOnly(path) || !mayOpen(path)) return std::nullopt;
    asking(path);
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > kMaxPictureBytes) return std::nullopt;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    // What is decoded is what is handed on, should the file change meanwhile.
    QByteArray data = file.read(kMaxPictureBytes + 1);
    if (data.size() > kMaxPictureBytes) return std::nullopt;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::ReadOnly)) return std::nullopt;
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    if (reader.format().toLower().startsWith("svg")) return std::nullopt;
    if (const QSize size = reader.size(); size.width() > kMaxPictureSide || size.height() > kMaxPictureSide) return std::nullopt;
    QImage image = reader.read();
    if (image.isNull()) return std::nullopt;
    buffer.close();
    if (bytes) *bytes = std::move(data);
    return image;
}

std::function<void(const QString&)>& openProbe() {
    static std::function<void(const QString&)> probe;
    return probe;
}

}  // namespace bld::core::paths
