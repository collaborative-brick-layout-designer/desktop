#include "OriginalFiles.h"

#include "PathPlace.h"
#include "Sidecar.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <vector>

namespace bld::core::originals {

namespace {

constexpr QLatin1Char kSep('\n');
constexpr const char* kPicture = "picture";

struct Entry {
    QString path;
    qint64 used = 0;  // seconds since 1970
};

struct Store {
    QMutex mutex;
    QString file;        // the one `entries` was read from
    QDateTime modified;  // as it was then
    QHash<QString, Entry> entries;
};

Store& store() {
    static Store s;
    return s;
}

QString storeFile() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/original-files.json");
}

bool isWebAddress(const QString& s) {
    return s.startsWith(QLatin1String("https://"), Qt::CaseInsensitive) || s.startsWith(QLatin1String("http://"), Qt::CaseInsensitive);
}

// Another window or copy of the app may have written it since.
void refresh(Store& s) {
    const QString file = storeFile();
    const QDateTime modified = QFileInfo(file).lastModified();
    if (s.file == file && s.modified == modified) return;
    s.file = file;
    s.modified = modified;
    s.entries.clear();
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonArray list = QJsonDocument::fromJson(f.readAll()).object().value(QLatin1String("files")).toArray();
    for (const auto& v : list) {
        const QJsonObject o = v.toObject();
        const QString key = o.value(QLatin1String("for")).toString(), path = o.value(QLatin1String("path")).toString();
        if (!key.isEmpty() && !path.isEmpty())
            s.entries.insert(key, { path, static_cast<qint64>(o.value(QLatin1String("used")).toDouble()) });
    }
}

bool isPicture(const QString& key) { return key.startsWith(QLatin1String(kPicture) + kSep); }

void write(Store& s) {
    // The ones used last.
    struct Row {
        QString key;
        Entry entry;
    };
    std::vector<Row> rows;
    rows.reserve(static_cast<size_t>(s.entries.size()));
    for (auto it = s.entries.cbegin(); it != s.entries.cend(); ++it) rows.push_back({ it.key(), it.value() });
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.entry.used != b.entry.used ? a.entry.used > b.entry.used : a.key < b.key;
    });
    QJsonArray list;
    int pictures = 0;
    s.entries.clear();
    for (const Row& r : rows) {
        if (list.size() >= kMaxKept) break;
        if (isPicture(r.key) && ++pictures > kMaxPictures) continue;
        s.entries.insert(r.key, r.entry);
        list.append(QJsonObject{ { QStringLiteral("for"), r.key }, { QStringLiteral("path"), r.entry.path },
                                 { QStringLiteral("used"), static_cast<double>(r.entry.used) } });
    }
    QDir().mkpath(QFileInfo(s.file).absolutePath());
    QSaveFile out(s.file);
    if (!out.open(QIODevice::WriteOnly)) return;
    out.write(QJsonDocument(QJsonObject{ { QStringLiteral("files"), list } }).toJson(QJsonDocument::Compact));
    if (out.commit()) s.modified = QFileInfo(s.file).lastModified();
}

QString cleaned(const QString& path) { return QDir::cleanPath(QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'))); }

bool inModuleLibrary(const QString& path) {
    const QString folder = QSettings().value(QStringLiteral("modules/libraryPath")).toString();
    return isPath(folder) && cleaned(path).startsWith(cleaned(folder) + QLatin1Char('/'), Qt::CaseInsensitive);
}

}  // namespace

QString nameOf(const QString& path) {
    if (isWebAddress(path)) return path;
    QString p = QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (p.endsWith(QLatin1Char('/'))) p.chop(1);
    p = p.mid(p.lastIndexOf(QLatin1Char('/')) + 1);
    // "C:yard.bbm"
    if (p.size() > 1 && p[1] == QLatin1Char(':') && p[0].isLetter()) p.remove(0, 2);
    return p;
}

bool isPath(const QString& file) { return !file.isEmpty() && nameOf(file) != file; }

QString moduleKey(const QString& moduleId, const QString& file) {
    return QStringLiteral("module") + kSep + moduleId + kSep + nameOf(file);
}

QString partKey(const QString& partNumber, const QString& file, const QDateTime& modified) {
    return QStringLiteral("part") + kSep + partNumber.toLower() + kSep + nameOf(file) + kSep
           + (modified.isValid() ? modified.toUTC().toString(Qt::ISODateWithMs) : QString());
}

QString pictureKey(const QString& scope, const QString& file) { return QLatin1String(kPicture) + kSep + scope + kSep + nameOf(file); }

QString pictureScopeOfMap(const QByteArray& sha256Hex) {
    return sha256Hex.isEmpty() ? QString() : QStringLiteral("map:") + QString::fromLatin1(sha256Hex);
}

QString pictureScopeOfLive(const QString& address) { return address.isEmpty() ? QString() : QStringLiteral("live:") + address; }

void remember(const QString& key, const QString& path) {
    if (key.isEmpty() || !isPath(path)) return;
    constexpr qint64 kDay = qint64{ 24 } * 60 * 60;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    Store& s = store();
    const QMutexLocker lock(&s.mutex);
    refresh(s);
    const auto had = s.entries.constFind(key);
    if (had != s.entries.cend() && had->path == path && now - had->used < kDay) return;
    QDir().mkpath(QFileInfo(s.file).absolutePath());
    QLockFile others(s.file + QStringLiteral(".lock"));
    others.setStaleLockTime(10000);
    if (!others.tryLock(2000)) return;
    refresh(s);
    s.entries.insert(key, { path, now });
    write(s);
}

QString find(const QString& key) {
    Store& s = store();
    const QMutexLocker lock(&s.mutex);
    refresh(s);
    return s.entries.value(key).path;
}

bool knows(const QString& path) {
    Store& s = store();
    const QMutexLocker lock(&s.mutex);
    refresh(s);
    return std::any_of(s.entries.cbegin(), s.entries.cend(), [&path](const Entry& e) { return e.path == path; });
}

bool partsAreIn() { return QSettings().value(QStringLiteral("files/partOriginalsIn")).toBool(); }
void setPartsAreIn() { QSettings().setValue(QStringLiteral("files/partOriginalsIn"), true); }

void takeIn(Sidecar& sidecar, const QString& pictureScope, const QStringList& also) {
    const auto place = [&](QString& file, const QString& read, const QString& key) {
        if (file.isEmpty() || isPath(file) || isWebAddress(file)) return;
        const bool ours = !read.isEmpty() && (also.contains(read) || knows(read));
        if (const QString path = ours ? read : find(key); !path.isEmpty()) file = path;
        if (ours) remember(key, read);
    };
    for (Module& m : sidecar.modules) {
        const QString read = sidecar.pathsRead.value(m.id);
        const QString key = moduleKey(m.id, m.sourceFile);
        if (!read.isEmpty() && inModuleLibrary(read)) remember(key, read);
        place(m.sourceFile, read, key);
    }
    if (!pictureScope.isEmpty() || !sidecar.pathsRead.isEmpty())
        place(sidecar.backgroundImagePath, sidecar.pathsRead.value(QString()),
              pictureScope.isEmpty() ? QString() : pictureKey(pictureScope, sidecar.backgroundImagePath));
    sidecar.pathsRead.clear();
}

void rememberFrom(const Sidecar& sidecar, const QString& pictureScope) {
    for (const Module& m : sidecar.modules) remember(moduleKey(m.id, m.sourceFile), m.sourceFile);
    if (!pictureScope.isEmpty()) remember(pictureKey(pictureScope, sidecar.backgroundImagePath), sidecar.backgroundImagePath);
}

}  // namespace bld::core::originals
